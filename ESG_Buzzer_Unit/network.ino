// Wi-Fi for the Buzzer. It keeps trying the saved network for as long as it
// takes. When the router is down it opens a private network that only linked
// units, and a phone that stored the details earlier, can join.

static bool verifyingNewWifi = false;
static uint32_t verifyStartedAt = 0;
static Esg14Policy::Loss routerLoss;
static uint32_t directApAt = 0, leaseAt = 0;
static bool leaseSeen = false;
static Esg14Policy::Search routerSearch;

void attemptConnect() {
  Serial.print(F("[WIFI] Connecting to ")); Serial.println(cfg.extra.wifiSSID);
  WiFi.persistent(false);
  WiFi.mode(EsgDirect::active() || recovery ? WIFI_AP_STA : WIFI_STA);
  WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0)); // DHCP
  WiFi.setSleepMode(WIFI_NONE_SLEEP); // modem sleep causes short false disconnects
  EsgConnectivity::prepare(cfg.extra.wifiSSID);
  WiFi.setAutoReconnect(!EsgDirect::active());
  WiFi.begin(cfg.extra.wifiSSID, cfg.wifiPassword);
}
bool startHotspot(bool keepStation) {
  WiFi.persistent(false);
  WiFi.mode(keepStation ? WIFI_AP_STA : WIFI_AP);
  // The private link may have used another address.
  const IPAddress ip(192, 168, 4, 1), mask(255, 255, 255, 0);
  WiFi.softAPConfig(ip, ip, mask);
  const String name = String(F(AP_SSID "-")) + String(ESP.getChipId(), HEX);
  if (WiFi.softAP(name.c_str(), AP_PASSWORD)) { Serial.print(F("[WIFI] Setup hotspot: ")); Serial.println(name); return true; }
  Serial.println(F("[WIFI] Setup hotspot could not start"));
  return false;
}
void enterSetupMode() {
  EsgDirect::active() = false;
  recovery = verifyingNewWifi = false;
  setupMode = startHotspot(false);
  EsgSetup::begin(true);
}
// Opens pairing for a few minutes. The router connection, and with
// it the alarm link, stays up.
void openRecovery() {
  if (setupMode || recovery || !EsgRuntime::ready()) return;
  if (EsgDirect::active()) { WiFi.softAPdisconnect(true); EsgDirect::active() = false; }
  if (!startHotspot(true)) { WiFi.mode(WIFI_STA); return; }
  recovery = true;
  EsgSetup::begin(false);
}
bool pairingOpen() { return (setupMode || recovery) && EsgSetup::withinWindow(); }
void beginWifi() {
  if (!cfg.extra.wifiSSID[0]) { enterSetupMode(); return; }
  verifyingNewWifi = Esg18::flagExists("/esg-wifi-pending");
  verifyStartedAt = millis();
  attemptConnect();
}

void servicePrivateLink() {
  if (recovery || verifyingNewWifi || !EsgPeer::keyCount()) return;
  const uint32_t now = millis();
  const bool lease = EsgConnectivity::hasLease() && WiFi.SSID() == cfg.extra.wifiSSID;
  if (!EsgDirect::active()) {
    if (!routerLoss.due(now, lease) || EsgConnectivity::state().scanning || !Esg14Policy::elapsed(now, directApAt, Esg14Policy::outageMs)) return;
    directApAt = now;
    if (EsgDirect::startAP(EsgPeer::keyAt(0))) { EsgDirect::active() = true; leaseSeen = false; routerSearch.restart(now); WiFi.disconnect(false); Serial.println(F("[HANDOVER] Router unavailable; private network open")); }
    return;
  }
  if (!lease) { leaseSeen = false; return; }
  routerSearch.joined();
  if (!leaseSeen) { leaseSeen = true; leaseAt = now; }
  if (!Esg14Policy::canDropAP(Esg14Policy::elapsed(now, leaseAt, Esg14Policy::stableMs), siren.active, WiFi.softAPgetStationNum())) return;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  EsgDirect::active() = false;
  routerLoss = Esg14Policy::Loss();
  Serial.println(F("[HANDOVER] Router is back; private network closed"));
}
// New Wi-Fi details are kept only after they have worked.
void rollbackNewWifi() {
  Esg18::WifiBackup previous{};
  const bool havePrevious = Esg18::readWifiBackup(previous);
  if (!havePrevious) previous = Esg18::WifiBackup{};
  Esg17::LiveConfigGuard<BuzzerConfig> guard(cfg);
  if (!guard.ready()) return;
  memcpy(cfg.extra.wifiSSID, previous.ssid, sizeof(previous.ssid));
  memcpy(cfg.wifiPassword, previous.password, sizeof(previous.password));
  if (!saveConfig()) { verifyStartedAt = millis(); return; }
  guard.commit();
  verifyingNewWifi = false;
  Esg18::clearWifiBackup();
  Esg18::flagClear("/esg-wifi-pending");
  Serial.println(havePrevious ? F("[WIFI] New Wi-Fi did not work; using the previous one") : F("[WIFI] New Wi-Fi did not work; returning to setup"));
  if (havePrevious) attemptConnect(); else enterSetupMode();
}

// Looks for the router without leaving the private link: one channel at a time,
// about a tenth of a second each. Only when the router answers does the Buzzer
// join it. The Sensor stays connected, or comes back on the router's channel.
void searchRouter() {
  static bool scanning = false;
  const uint32_t now = millis();
  if (scanning) {
    const int found = WiFi.scanComplete();
    if (found == WIFI_SCAN_RUNNING && !Esg14Policy::elapsed(now, routerSearch.lookedAt, 4000UL)) return;
    scanning = false;
    bool seen = false;
    for (int i = 0; i < found; ++i) seen = seen || WiFi.SSID(i) == cfg.extra.wifiSSID;
    WiFi.scanDelete();
    if (seen && routerSearch.mayJoin(now)) { routerSearch.join(now); attemptConnect(); }
    return;
  }
  if (routerSearch.joining) {
    if (!routerSearch.joinFailed(now)) return;
    WiFi.disconnect(false); // a station that keeps trying disturbs the private link
  }
  if (siren.active || !routerSearch.mayLook(now)) return;
  static char ssid[33]; // the scan reads it later
  strlcpy(ssid, cfg.extra.wifiSSID, sizeof(ssid));
  const int8_t result = WiFi.scanNetworks(true, true, routerSearch.look(now), reinterpret_cast<uint8_t *>(ssid));
  scanning = result == WIFI_SCAN_RUNNING || result >= 0;
}

void serviceWifi() {
  if (recovery && !EsgSetup::withinWindow()) {
    recovery = false;
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    Serial.println(F("[WIFI] Setup hotspot closed"));
  }
  const bool hotspot = setupMode || recovery;
  EsgPairing::rebindOnChange(server, EsgConnectivity::hasLease() ? static_cast<uint32_t>(WiFi.localIP()) : 0,
      hotspot || EsgDirect::active() ? static_cast<uint32_t>(WiFi.softAPIP()) : 0);
  EsgConnectivity::poll(hotspot || EsgDirect::active());
  if (EsgConnectivity::hasLease()) Esg06::announceOnLan();
  if (setupMode || !cfg.extra.wifiSSID[0]) return;

  servicePrivateLink();
  static bool wasConnected = false;
  const bool connected = EsgConnectivity::hasLease();
  if (connected != wasConnected) { wasConnected = connected; Serial.println(connected ? F("[WIFI] Connected") : F("[WIFI] Connection lost; retrying")); }
  if (connected) {
    if (!EsgDirect::active()) routerSearch.channel = uint8_t(WiFi.channel());
    if (verifyingNewWifi) {
      verifyingNewWifi = false;
      Esg18::flagClear("/esg-wifi-pending");
      Esg18::clearWifiBackup();
      Serial.println(F("[WIFI] New Wi-Fi confirmed"));
    }
    return;
  }
  if (verifyingNewWifi && uint32_t(millis() - verifyStartedAt) >= 45000UL) { if (!siren.active) rollbackNewWifi(); return; }
  if (EsgDirect::active()) { searchRouter(); return; }
  // Searching all channels would drop a phone from the setup hotspot.
  if (recovery && WiFi.softAPgetStationNum() > 0) return;
  if (EsgConnectivity::shouldRetryStation()) attemptConnect();
}

// A linked Sensor asks "where are you?" with a proof made with the pair key.
// Only a correct question is answered, again with a proof.
void answerPeerDiscovery() {
  static WiFiUDP discovery;
  static bool open = false;
  static uint32_t openedAt = 0, repliedAt = 0;
  static IPAddress boundTo;
  if (setupMode || !EsgConnectivity::hasLease()) { if (open) discovery.stop(); open = false; return; }
  const IPAddress own = WiFi.localIP();
  const uint32_t now = millis();
  if (open && own != boundTo) { discovery.stop(); open = false; openedAt = 0; }
  if (!open) {
    if (openedAt && Esg07::elapsed(now, openedAt) < 3000UL) return;
    openedAt = now | 1U; boundTo = own; open = discovery.begin(42172) != 0;
    if (!open) return;
  }
  const int size = discovery.parsePacket();
  if (size <= 0) return;
  char buffer[160];
  if (size >= int(sizeof(buffer))) { while (discovery.available()) discovery.read(); return; }
  const int count = discovery.read(reinterpret_cast<uint8_t *>(buffer), size);
  const IPAddress source = discovery.remoteIP();
  if (count != size || discovery.remotePort() != 42173 ||
      !Esg07::onLink(static_cast<uint32_t>(source), static_cast<uint32_t>(own), static_cast<uint32_t>(WiFi.subnetMask())) ||
      (repliedAt && Esg07::elapsed(now, repliedAt) < 200UL) || ESP.getFreeHeap() < 10000UL) return;
  buffer[count] = 0;
  const String packet(buffer), prefix = F("esg-peer-find-v2:");
  const String nonce = packet.substring(prefix.length(), prefix.length() + 32), query = prefix + nonce + ":" + source.toString();
  if (!EsgPeer::isHex(nonce, 32) || packet.length() != query.length() + 65 || !packet.startsWith(query + "|")) return;
  const int key = EsgPeer::matchingKey(query, packet.substring(query.length() + 1));
  if (key < 0) return;
  const String message = String(F("esg-peer-found-v2:")) + nonce + ":" + source.toString() + ":" + own.toString();
  const String response = message + "|" + EsgPeer::macFor(key, message);
  repliedAt = now | 1U;
  if (discovery.beginPacket(source, 42173)) {
    discovery.write(reinterpret_cast<const uint8_t *>(response.c_str()), response.length());
    discovery.endPacket();
  }
}
