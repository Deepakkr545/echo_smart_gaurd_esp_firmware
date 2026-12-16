// Commands from linked Sensors.
//
// A Sensor first asks for a one-time challenge and then signs its command with
// the pair key. The answer is signed too, so both sides know who they talk to
// and an old command cannot be repeated.

struct ChallengeSlot { String nonce; uint32_t issued = 0; int key = -1; };
static ChallengeSlot challenges[MAX_SENSORS];
static int commandKey = -1; // which Sensor sent the command being handled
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
  commandKey = -1;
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
  commandKey = slot->key;
  commandAck = EsgPeer::macFor(commandKey, "ack:" + nonce + ":" + request + ":200");
  return true;
}
// The state lets the Sensor tell "paused" from "switched off".
void peerOk() {
  server.sendHeader(F("X-ESG-Ack"), commandAck);
  server.sendHeader(F("X-ESG-State"), siren.estop ? F("stopped") : cfg.buzzerPaused ? F("paused") : F("online"));
  server.send(200, F("text/plain"), F("OK"));
}
bool peerBlocked(bool panic) {
  if (siren.estop) { server.send(423, F("text/plain"), F("Emergency Stop is on")); return true; }
  if (cfg.buzzerPaused) { server.send(409, F("text/plain"), F("Buzzer is paused")); return true; }
  if (siren.quietUntil && !panic) { server.send(423, F("text/plain"), F("Silenced with the button")); return true; }
  return false;
}
void noteSensor() {
  SensorInfo &s = sensors[commandKey];
  s.address = server.client().remoteIP();
  s.seen = true; s.seenAt = millis();
  const bool announce = server.hasArg("name");
  const String name = server.arg(announce ? "name" : "sensorName"), id = server.arg(announce ? "id" : "sensorId");
  if (name.length()) s.name = name.substring(0, 48);
  if (id.length()) s.id = id.substring(0, 32);
}
bool sensorOnline(int i) { return sensors[i].seen && uint32_t(millis() - sensors[i].seenAt) < sensors[i].ttlMs; }
uint32_t durationArg(uint32_t fallback, uint32_t maximum) {
  const long v = server.arg("duration").toInt();
  return v > 0 && uint32_t(v) <= maximum ? uint32_t(v) : fallback;
}
int patternArg(int fallback) { const long v = server.arg("pattern").toInt(); return v >= 1 && v <= 4 ? int(v) : fallback; }

// The Sensor repeats a command when the answer was lost. Sound it only once.
bool alreadyHandled() {
  static String recent[6];
  static uint8_t next = 0;
  const String id = server.arg("eid");
  if (!id.length()) return false;
  const String key = String(commandKey) + ":" + id;
  for (const auto &r : recent) if (r == key) return true;
  recent[next] = key;
  next = (next + 1) % 6;
  return false;
}

void soundFor(uint32_t fallbackMs, int fallbackPattern) {
  const String kind = server.arg("event");
  const bool panic = kind == "panic", test = kind == "test";
  if (test && siren.active && siren.real) { server.send(409, F("text/plain"), F("An alarm is in progress")); return; }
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
  callers[nextCaller] = CallerInfo{uint8_t(commandKey), now > 100000 ? uint32_t(now) : 0, true};
  nextCaller = (nextCaller + 1) % 5;
  const SensorInfo &s = sensors[commandKey];
  sendTelegram((panic ? String(F("🆘 Panic siren\n\nFrom: ")) : String(F("🚨 The siren is sounding\n\nFrom: "))) + (s.name.length() ? s.name : String(F("a linked Sensor"))));
}
void peerTrigger() { if (peerCommandAllowed()) soundFor(5000, 1); }
void peerPulse() { if (peerCommandAllowed()) soundFor(10000, 2); }

void startTest() {
  startSiren(patternArg(1), durationArg(5000, 5000), "test");
  Esg06::broadcastStateHint();
}
void peerTest() {
  if (!peerCommandAllowed()) return;
  if (siren.active && siren.real) { server.send(409, F("text/plain"), F("An alarm is in progress")); return; }
  if (peerBlocked(false)) return;
  noteSensor();
  if (!alreadyHandled()) startTest();
  peerOk();
}
void peerStop() {
  if (!peerCommandAllowed()) return;
  noteSensor();
  stopSiren();
  peerOk();
  Esg06::broadcastStateHint();
}
void peerAnnounce() {
  if (!peerCommandAllowed()) return;
  noteSensor();
  SensorInfo &s = sensors[commandKey];
  s.shortPattern = server.arg("shortPattern").toInt();
  s.shortSec = server.arg("shortSec").toInt();
  s.longPattern = server.arg("longPattern").toInt();
  s.longSec = server.arg("longSec").toInt();
  s.thresholdSec = server.arg("thresholdSec").toInt();
  const long ttl = server.arg("ttl").toInt(); // the Sensor knows how often it calls
  s.ttlMs = ttl >= 60 && ttl <= 1800 ? uint32_t(ttl) * 1000UL : 400000UL;
  peerOk();
}
