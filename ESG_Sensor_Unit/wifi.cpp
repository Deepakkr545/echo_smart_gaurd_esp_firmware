#include "wifi.h"
#include "config.h"
#include "state.h"
#include "esg_peer_protocol.h"
#include "live_config_guard.h"
#include "network_recovery.h"
#include "setup_code.h"
#include "storage_atomic.h"
#include <ESP8266WiFi.h>

namespace WiFiManager {

static Mode currentMode = MODE_CONNECTING;
static bool recovery = false;
static bool verifyingNewWifi = false;
static uint32_t verifyStartedAt = 0;
static Esg14Policy::Loss routerLoss;
static uint32_t directAttemptAt = 0, routerProbeAt = 0;
static bool probeFromLinked = false;
static Esg14Policy::PeerRouter peerRouter = Esg14Policy::PeerRouter::Unknown;
static uint8_t probeFailures = 0;
static const uint8_t *directKey = nullptr;

bool inSetupMode() { return currentMode == MODE_ACCESS_POINT; }
bool recoveryOpen() { return recovery; }
bool pairingOpen() { return (inSetupMode() || recovery) && EsgSetup::withinWindow(); }

static void attemptConnect(const Settings &settings) {
  Serial.print(F("[WIFI] Connecting to ")); Serial.println(settings.extra.wifiSSID);
  WiFi.persistent(false);
  WiFi.mode(recovery ? WIFI_AP_STA : WIFI_STA);
  WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0)); // DHCP
  WiFi.setSleepMode(WIFI_NONE_SLEEP); // modem sleep causes short false disconnects
  EsgConnectivity::prepare(settings.extra.wifiSSID);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.extra.wifiSSID, settings.wifiPassword);
  currentMode = MODE_CONNECTING;
}

static bool startHotspot(WiFiMode_t mode) {
  WiFi.persistent(false);
  WiFi.mode(mode);
  const String name = String(F(WIFI_AP_SSID "-")) + String(ESP.getChipId(), HEX);
  if (WiFi.softAP(name.c_str(), WIFI_AP_PASSWORD)) {
    Serial.print(F("[WIFI] Setup hotspot: ")); Serial.println(name);
    return true;
  }
  Serial.println(F("[WIFI] Setup hotspot could not start"));
  return false;
}

static void enterSetupMode() {
  EsgDirect::active() = EsgDirect::probing() = false;
  recovery = verifyingNewWifi = false;
  currentMode = startHotspot(WIFI_AP) ? MODE_ACCESS_POINT : MODE_CONNECTING;
  EsgSetup::begin(true);
}

void openRecovery() {
  if (inSetupMode() || recovery) return;
  if (EsgDirect::active()) WiFi.disconnect(false);
  if (!startHotspot(WIFI_AP_STA)) { WiFi.mode(WIFI_STA); return; }
  recovery = true;
  EsgSetup::begin(false);
}
static void serviceRecovery() {
  if (!recovery || EsgSetup::withinWindow()) return;
  recovery = false;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  Serial.println(F("[WIFI] Setup hotspot closed"));
}

void begin(Settings &settings) {
  if (!settings.extra.wifiSSID[0]) { enterSetupMode(); return; }
  verifyingNewWifi = Esg18::flagExists("/esg-wifi-pending");
  verifyStartedAt = millis();
  attemptConnect(settings);
}

bool markWifiPending(const char *previousSsid, const char *previousPassword) {
  return Esg18::stageWifi(previousSsid, previousPassword);
}

// ---- Private link to a Buzzer while the router is down ----------------------
static const uint8_t *keyForLabel(const char *label) {
  const auto *p = EsgRuntime::peerByLabel(String(label));
  return p ? p->key : nullptr;
}
static const uint8_t *firstTarget(const Settings &settings) {
  for (const auto &label : settings.buzzerIps) {
    const uint8_t *key = label[0] ? keyForLabel(label) : nullptr;
    if (key && EsgDirect::eligible(key)) return key;
  }
  return nullptr;
}
static void joinPeer() {
  directAttemptAt = millis();
  peerRouter = Esg14Policy::PeerRouter::Unknown;
  currentMode = MODE_CONNECTING;
  EsgDirect::station(directKey, recovery);
}
bool selectDirectPeer(const String &label) {
  if (!EsgDirect::active() || EsgDirect::probing()) return false;
  const uint8_t *key = keyForLabel(label.c_str());
  if (!key || !EsgDirect::eligible(key)) return false;
  if (directKey != key) { directKey = key; joinPeer(); return false; }
  return EsgDirect::linked(key);
}
bool onDirectLinkTo(const String &label) {
  return EsgDirect::active() && !EsgDirect::probing() && directKey && keyForLabel(label.c_str()) == directKey && EsgDirect::linked(directKey);
}
void notePeerRouter(bool back) { peerRouter = back ? Esg14Policy::PeerRouter::Back : Esg14Policy::PeerRouter::Away; }
// Returns true when the private link is in charge of the radio.
static bool serviceDirectLink(const Settings &settings, bool idle, bool deliveryPending) {
  const uint32_t now = millis();
  const uint8_t *first = firstTarget(settings);
  if (!first || verifyingNewWifi) {
    if (!EsgDirect::active()) return false;
    EsgDirect::active() = EsgDirect::probing() = false;
    attemptConnect(settings);
    return true;
  }
  if (!EsgDirect::active()) {
    directKey = first;
    const bool lease = EsgConnectivity::hasLease() && WiFi.SSID() == settings.extra.wifiSSID;
    if (!routerLoss.due(now, lease) || EsgConnectivity::state().scanning) return false;
    EsgDirect::active() = true; EsgDirect::probing() = false;
    routerProbeAt = now; probeFailures = 0;
    joinPeer();
    Serial.println(F("[HANDOVER] Router unavailable; joining the linked Buzzer"));
    return true;
  }
  if (EsgDirect::probing()) {
    if (EsgConnectivity::hasLease() && WiFi.SSID() == settings.extra.wifiSSID) {
      EsgDirect::active() = EsgDirect::probing() = false;
      routerLoss = Esg14Policy::Loss();
      currentMode = MODE_STATION;
      Serial.println(F("[HANDOVER] Router is back"));
    } else if (((deliveryPending || (probeFromLinked && !idle)) && Esg14Policy::elapsed(now, routerProbeAt, 3000UL)) || (WiFi.status() == WL_NO_SSID_AVAIL && Esg14Policy::elapsed(now, routerProbeAt, 2500UL)) || Esg14Policy::elapsed(now, routerProbeAt, Esg14Policy::probeWindowMs)) {
      EsgDirect::probing() = false;
      if (probeFromLinked && probeFailures < 255) ++probeFailures;
      joinPeer();
    }
    return true;
  }
  const bool linked = EsgDirect::linked(directKey);
  currentMode = linked ? MODE_STATION : MODE_CONNECTING;
  if (!deliveryPending && Esg14Policy::probeAllowed(linked, idle && !device.movementWaiting(), peerRouter, probeFailures, uint32_t(now - routerProbeAt))) {
    routerProbeAt = now; probeFromLinked = linked;
    EsgDirect::probing() = true;
    attemptConnect(settings);
  } else if (!linked && Esg14Policy::elapsed(now, directAttemptAt, Esg14Policy::directRetryMs)) {
    joinPeer();
  }
  return true;
}

// ---- New Wi-Fi details are kept only after they have worked ------------------
static void rollbackNewWifi(Settings &settings) {
  verifyingNewWifi = false;
  Esg18::WifiBackup previous{};
  const bool havePrevious = Esg18::readWifiBackup(previous);
  if (!havePrevious) previous = Esg18::WifiBackup{};
  Esg17::LiveConfigGuard<Settings> guard(settings);
  if (!guard.ready()) { verifyingNewWifi = true; return; }
  memcpy(settings.extra.wifiSSID, previous.ssid, sizeof(previous.ssid));
  memcpy(settings.wifiPassword, previous.password, sizeof(previous.password));
  if (!Storage::save(settings)) { verifyingNewWifi = true; verifyStartedAt = millis(); return; }
  guard.commit();
  Esg18::clearWifiBackup();
  Esg18::flagClear("/esg-wifi-pending");
  if (havePrevious) {
    Serial.println(F("[WIFI] New Wi-Fi did not work; using the previous one"));
    attemptConnect(settings);
  } else {
    Serial.println(F("[WIFI] New Wi-Fi did not work; returning to setup"));
    enterSetupMode();
  }
}

void retry(Settings &settings, bool idle, bool deliveryPending) {
  serviceRecovery();
  if (inSetupMode() || !settings.extra.wifiSSID[0]) return;
  // Searching for a network would drop the phone from the hotspot.
  if (recovery && !EsgConnectivity::hasLease() && WiFi.softAPgetStationNum() > 0 && !deliveryPending) return;
  if (serviceDirectLink(settings, idle, deliveryPending)) return;

  if (EsgConnectivity::hasLease()) {
    currentMode = MODE_STATION;
    if (verifyingNewWifi) {
      verifyingNewWifi = false;
      Esg18::flagClear("/esg-wifi-pending");
      Esg18::clearWifiBackup();
      Serial.println(F("[WIFI] New Wi-Fi confirmed"));
    }
    return;
  }
  if (currentMode == MODE_STATION) {
    currentMode = MODE_CONNECTING;
    Serial.println(F("[WIFI] Connection lost; retrying"));
  }
  if (verifyingNewWifi && uint32_t(millis() - verifyStartedAt) >= 45000UL) {
    if (idle && !deliveryPending) rollbackNewWifi(settings);
    return;
  }
  if (EsgConnectivity::shouldRetryStation()) attemptConnect(settings);
}

// ---- Status -----------------------------------------------------------------
bool isConnected() {
  if (EsgDirect::active()) return !EsgDirect::probing() && EsgDirect::linked(directKey);
  return currentMode == MODE_STATION && EsgConnectivity::hasLease();
}
Mode getMode() { return currentMode; }
String getIPAddress() {
  if (currentMode == MODE_STATION) return WiFi.localIP().toString();
  return inSetupMode() ? WiFi.softAPIP().toString() : String();
}
int getRSSI() { return currentMode == MODE_STATION ? WiFi.RSSI() : 0; }

} // namespace WiFiManager
