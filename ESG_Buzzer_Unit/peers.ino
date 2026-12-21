// Commands from linked Sensors.
//
// They arrive as one small encrypted packet (esg_oscore.h) and are answered the
// same way. Sensors up to firmware 1.4.0 use HTTPS with a one-time challenge. That
// part is inside ESG_LEGACY_PEER_HTTPS (esg_version.h).

struct PeerCommand {
  int key = -1;          // which Sensor sent it
  IPAddress from;
  bool packet = false;   // false: HTTPS from an older Sensor
  String query;          // arguments of a packet
  uint8_t code = 0;      // answer to a packet
  const char *text = "";
};
static PeerCommand command;
void applyPeerMode(const char *mode); // routes.ino

String peerArg(const char *name) {
#if ESG_LEGACY_PEER_HTTPS
  if (!command.packet) return server.arg(name);
#endif
  return EsgPeer::queryValue(command.query, name);
}

#if ESG_LEGACY_PEER_HTTPS
// ---- Older Sensors: HTTPS ----------------------------------------------------------
struct ChallengeSlot { String nonce; uint32_t issued = 0; int key = -1; };
static ChallengeSlot challenges[MAX_SENSORS];
static String commandAck;

void peerChallenge() {
  const String client = server.arg("client");
  const int key = server.args() == 2 && EsgPeer::isHex(client, 32) ? EsgPeer::matchingKey("challenge:" + client, server.arg("proof")) : -1;
  if (key < 0 || key >= MAX_SENSORS) { server.send(403, F("text/plain"), F("Peer authentication required")); return; }
  ChallengeSlot &slot = challenges[key]; // a retry replaces the Sensor's own unused challenge
  slot.nonce = EsgPeer::nonce(); slot.issued = millis(); slot.key = key;
  server.send(200, F("text/plain"), slot.nonce + "|" + EsgPeer::macFor(key, "server:" + client + ":" + slot.nonce));
}

bool peerCommandAllowed() {
  commandAck = "";
  command = PeerCommand();
  const String nonce = server.header("X-ESG-Nonce");
  ChallengeSlot *slot = nullptr;
  for (auto &c : challenges) if (c.nonce.length() == 32 && uint32_t(millis() - c.issued) <= 8000UL && EsgPeer::equal(nonce, c.nonce, 32)) slot = &c;
  if (server.args() > 12 || !slot) { server.send(403, F("text/plain"), F("Peer challenge expired or missing")); return false; }
  String request = EsgPeer::field(server.uri());
  for (int i = 0; i < server.args(); ++i) request += EsgPeer::field(server.argName(i)) + EsgPeer::field(server.arg(i));
  if (request.length() > 768 || !EsgPeer::equal(server.header("X-ESG-Mac"), EsgPeer::macFor(slot->key, "request:" + nonce + ":" + request), 64)) {
    server.send(403, F("text/plain"), F("Peer command authentication failed")); return false;
  }
  slot->nonce = ""; // used up before anything happens
  command.key = slot->key;
  command.from = server.client().remoteIP();
  commandAck = EsgPeer::macFor(command.key, "ack:" + nonce + ":" + request + ":200");
  return true;
}
#endif

// ---- Answers ---------------------------------------------------------------------------
// The state lets the Sensor tell "paused" from "switched off".
void peerOk() {
  if (command.packet) {
    command.code = EsgOscore::Changed;
    // On the private link "+r" adds that this Buzzer is on the router again, "+n"
    // that it is not. The Sensor leaves the private link only after "+r".
    static char state[28];
    strcpy(state, siren.estop ? "stopped" : cfg.buzzerPaused ? "paused" : "online");
    if (EsgDirect::active()) strcat(state, EsgConnectivity::hasLease() ? "+r" : "+n");
    // A Sensor that sends its mode stamp gets this unit's back (mode_sync.h).
    // Older Sensors send none and get the reply they know.
    if (peerArg("ms").length() && EsgMode::current().mode) {
      char stamp[14];
      EsgMode::encode(EsgMode::current(), stamp);
      strcat(state, "|"); strcat(state, stamp);
    }
    command.text = state;
    return;
  }
#if ESG_LEGACY_PEER_HTTPS
  server.sendHeader(F("X-ESG-Ack"), commandAck);
  server.sendHeader(F("X-ESG-State"), siren.estop ? F("stopped") : cfg.buzzerPaused ? F("paused") : F("online"));
  server.send(200, F("text/plain"), F("OK"));
#endif
}
void peerRefuse(const char *state, int httpCode) {
  if (command.packet) { command.code = EsgOscore::Conflict; command.text = state; return; }
#if ESG_LEGACY_PEER_HTTPS
  server.send(httpCode, F("text/plain"), state);
#endif
}
bool peerBlocked(bool panic) {
  if (siren.estop) { peerRefuse("stopped", 423); return true; }
  if (cfg.buzzerPaused) { peerRefuse("paused", 409); return true; }
  if (siren.quietUntil && !panic) { peerRefuse("stopped", 423); return true; } // silenced with the button
  return false;
}

// ---- Commands --------------------------------------------------------------------------
void noteSensor() {
  SensorInfo &s = sensors[command.key];
  s.address = command.from;
  s.seen = true; s.seenAt = millis();
  s.oldLink = !command.packet;
  String name = peerArg("name"), id = peerArg("id"); // in the regular check
  if (!name.length()) { name = peerArg("sensorName"); id = peerArg("sensorId"); } // in an alarm
  if (name.length()) s.name = name.substring(0, 48);
  if (id.length()) s.id = id.substring(0, 32);
}
bool sensorOnline(int i) { return sensors[i].seen && uint32_t(millis() - sensors[i].seenAt) < sensors[i].ttlMs; }
uint32_t durationArg(uint32_t fallback, uint32_t maximum) {
  const long v = peerArg("duration").toInt();
  return v > 0 && uint32_t(v) <= maximum ? uint32_t(v) : fallback;
}
int patternArg(int fallback) { const long v = peerArg("pattern").toInt(); return v >= 1 && v <= 4 ? int(v) : fallback; }

// The Sensor repeats a command when the answer was lost. Sound it only once.
bool alreadyHandled() {
  static String recent[6];
  static uint8_t next = 0;
  const String id = peerArg("eid");
  if (!id.length()) return false;
  const String key = String(command.key) + ":" + id;
  for (const auto &r : recent) if (r == key) return true;
  recent[next] = key;
  next = (next + 1) % 6;
  return false;
}

void soundFor(uint32_t fallbackMs, int fallbackPattern) {
  const String kind = peerArg("event");
  const bool panic = kind == "panic", test = kind == "test";
  if (test && siren.active && siren.real) { peerRefuse("busy", 409); return; }
  if (peerBlocked(panic)) return;
  noteSensor();
  if (alreadyHandled()) { peerOk(); return; }
  uint32_t duration = durationArg(fallbackMs, 300000UL);
  if (siren.active && siren.real) {
    const uint32_t elapsed = millis() - siren.startedAt;
    duration = Esg06::preserveDuration(elapsed, siren.durationMs, duration); // never shorten an alarm
    if (strcmp(siren.event, "panic") == 0 && !panic) {
      siren.durationMs = elapsed + duration;
      Esg12Buzzer::extend(duration);
      peerOk();
      return;
    }
  }
  startSiren(patternArg(fallbackPattern), duration, panic ? "panic" : test ? "test" : "intrusion");
  peerOk();
  Esg06::broadcastStateHint();
  if (test) return;
  const time_t now = time(nullptr);
  callers[nextCaller] = CallerInfo{uint8_t(command.key), now > 100000 ? uint32_t(now) : 0, true};
  nextCaller = (nextCaller + 1) % 5;
  const SensorInfo &s = sensors[command.key];
  sendTelegram((panic ? String(F("🆘 Panic siren\n\nFrom: ")) : String(F("🚨 The siren is sounding\n\nFrom: "))) + (s.name.length() ? s.name : String(F("a linked Sensor"))));
}
void startTest(int pattern, uint32_t durationMs) {
  startSiren(pattern, durationMs, "test");
  Esg06::broadcastStateHint();
}
void peerTest() {
  if (siren.active && siren.real) { peerRefuse("busy", 409); return; }
  if (peerBlocked(false)) return;
  noteSensor();
  if (!alreadyHandled()) startTest(patternArg(1), durationArg(5000, 5000));
  peerOk();
}
void peerStop() {
  noteSensor();
  stopSiren();
  peerOk();
  Esg06::broadcastStateHint();
}
void peerAnnounce() {
  noteSensor();
  SensorInfo &s = sensors[command.key];
  s.shortPattern = peerArg("shortPattern").toInt();
  s.shortSec = peerArg("shortSec").toInt();
  s.longPattern = peerArg("longPattern").toInt();
  s.longSec = peerArg("longSec").toInt();
  s.thresholdSec = peerArg("thresholdSec").toInt();
  const long ttl = peerArg("ttl").toInt(); // the Sensor knows how often it calls
  s.ttlMs = ttl >= 10 && ttl <= 1800 ? uint32_t(ttl) * 1000UL : 400000UL;
  // The Sensor's mode stamp: a newer one is taken over here, and the reply
  // tells the Sensor this unit's stamp, so the newer one wins on both sides.
  const String ms = peerArg("ms");
  EsgMode::Stamp peer;
  if (ms.length() && EsgMode::decode(ms.c_str(), ms.length(), peer) && EsgMode::adoptFromPeer(peer)) {
    applyPeerMode(EsgMode::name(peer.mode));
  }
  peerOk();
}
bool runPeerCommand(const String &path) {
  if (path == "trigger") soundFor(5000, 1);
  else if (path == "pulse") soundFor(10000, 2);
  else if (path == "test") peerTest();
  else if (path == "stop") peerStop();
  else if (path == "announce") peerAnnounce();
  else return false;
  return true;
}

static WiFiUDP peerLink;
static bool peerLinkOpen = false;
static int heldPacket = 0; // size of a packet that was seen but not read yet
bool peerPacketWaiting() {
  if (peerLinkOpen && heldPacket <= 0) heldPacket = peerLink.parsePacket();
  return heldPacket > 0;
}
void servicePeerPackets() {
  WiFiUDP &link = peerLink;
  bool &open = peerLinkOpen;
  static std::unique_ptr<EsgOscore::Session> sessions[MAX_SENSORS];
  if (setupMode) { if (open) link.stop(); open = false; heldPacket = 0; return; }
  if (!open && !(open = link.begin(EsgOscore::Port) != 0)) return;
  static uint32_t checkedAt = millis();
  const uint32_t waited = millis() - checkedAt;
  checkedAt = millis();
  for (uint8_t n = 0; n < 4; ++n) { // a flood must not hold up the siren or the app
    const int size = heldPacket > 0 ? heldPacket : link.parsePacket();
    heldPacket = 0;
    if (size <= 0) return;
    const uint32_t readAt = micros(), soundsBefore = siren.sounds;
    uint8_t packet[EsgOscore::MaxPacket];
    if (size > int(sizeof(packet)) || link.read(packet, size) != size) { while (link.available()) link.read(); continue; }
    for (int key = 0; key < int(EsgPeer::keyCount()) && key < MAX_SENSORS; ++key) {
      const uint8_t *secret = EsgPeer::keyAt(key);
      if (!EsgOscore::Session::addressedTo(secret, packet, size_t(size))) continue;
      if (!sessions[key]) sessions[key].reset(new (std::nothrow) EsgOscore::Session());
      if (!sessions[key]) break;
      command = PeerCommand();
      command.key = key; command.packet = true; command.from = link.remoteIP();
      const uint16_t port = link.remotePort();
      String path;
      uint8_t reply[EsgOscore::MaxReply];
      size_t replySize = 0;
      const auto result = sessions[key]->receive(secret, packet, size_t(size), millis(), path, command.query, reply, replySize);
      if (result == EsgOscore::Session::Result::Command) {
        if (!runPeerCommand(path)) command.code = 0x84; // 4.04
        if (siren.sounds != soundsBefore) { siren.soundUs = siren.soundAtUs - readAt; siren.waitMs = waited; }
        replySize = sessions[key]->finish(command.code, command.text, reply);
      }
      if (replySize && link.beginPacket(command.from, port)) { link.write(reply, replySize); link.endPacket(); }
      break;
    }
  }
}
