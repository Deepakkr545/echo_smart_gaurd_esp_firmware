#include "network_recovery.h"
#include "esg_identity_store.h"
#include "alarm_policy.h"
#include "live_config_guard.h"
#include "storage_atomic.h"
#include "web_security.h"
#include "buzzer_driver.h"
#include "config_storage.h"
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include "setup_code.h"
#include "family_access.h"
#include <WiFiClientSecure.h>
#include "telegram_transport.h"
#include <EEPROM.h>
#include <time.h>
#include "esg_peer_protocol.h"
#include "esg_identity_protocol.h"
#include <WiFiUdp.h>

namespace Esg06 {
inline bool readSerialLine(String &out) {
  static String buffer;
  static bool discard = false;
  static uint32_t lastByte = 0;
  if (buffer.length() && uint32_t(millis() - lastByte) > 2000UL) { buffer = ""; discard = true; }
  for (uint8_t budget = 0; budget < 64 && Serial.available(); ++budget) {
    const int c = Serial.read(); if (c < 0) break; lastByte = millis();
    if (c == '\n') {
      if (discard) { buffer = ""; discard = false; return false; }
      out = buffer; buffer = ""; out.trim(); return out.length() != 0;
    }
    if (discard) continue;
    if (buffer.length() >= 2048 || !buffer.concat(char(c))) { buffer = ""; discard = true; }
  }
  return false;
}
inline bool migrationCommand(const String &command, uint8_t &version, String &tag) {
  const String prefix = "RECOVERY_MIGRATE_V";
  if (!command.startsWith(prefix)) return false;
  const int sep = command.indexOf(':', prefix.length());
  if (sep < 0 || sep > int(prefix.length() + 2) || sep == int(prefix.length())) return false;
  const String number = command.substring(prefix.length(), sep);
  for (unsigned i = 0; i < number.length(); ++i) if (number[i] < '0' || number[i] > '9') return false;
  if (number[0] == '0') return false;
  version = static_cast<uint8_t>(number.toInt()); tag = command.substring(sep + 1);
  return tag.length() == 4;
}
}

void forceApMode();
void handleAddSensor();
void handleRemoveSensor();
bool recordShutdownTimestamp();

// ---------------------------------------------------------------------
// Pins
// ---------------------------------------------------------------------
#define PIN_BUZZER      D5
#define PIN_BUTTON      D6


#define AP_SSID     "ESG-Buzzer"
#define AP_PASSWORD "12345678"
#define ESTOP_DURATION_MS (5UL * 60UL * 1000UL) // 5 minutes
#define ALIVE_SAVE_INTERVAL_MS (21600000UL)      // 6 hours



#include <ESP8266WebServerSecure.h>
static BearSSL::ESP8266WebServerSecure server(443);
// Six bounded session slots (100 bytes each); reduce app/peer session eviction.
static BearSSL::ServerSessions esgLanTlsSessions(6);
static void esgLanHint(bool ap) {
  static unsigned long lastSent = 0;
  if (ap || WiFi.status() != WL_CONNECTED || millis() - lastSent < 1500UL ||
      ESP.getFreeHeap() < 9500UL) return;
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask == 0xffffffffUL) return;
  lastSent = millis();
  const IPAddress broadcast(addr | ~netmask);
  WiFiUDP udp;
  static const char hint[] = "ESG-LAN-HINT";
  if (udp.beginPacket(broadcast, 42174)) {
    udp.write(reinterpret_cast<const uint8_t*>(hint), sizeof(hint) - 1);
    udp.endPacket();
  }
  udp.stop();
}
bool apMode = false;
bool apModeForcedByButton = false;
static bool esg13DirectReady=false;
static Esg14Policy::Loss esg14RouterLoss;
static uint32_t esg14ApAttempt=0,esg14LeaseAt=0;
static bool esg14LeaseSeen=false;

bool buzzerEStopActive = false;
unsigned long buzzerEStopStartMillis = 0;

bool sessionMarked = false;
unsigned long lastAliveSaveMillis = 0;
unsigned long lastNtpWarnMillis = 0;

// ---------------------------------------------------------------------
// Buzzer pattern engine (non-blocking)
// ---------------------------------------------------------------------
#define PATTERN_COUNT 4

bool buzzActive = false;
unsigned long buzzStartMillis = 0;
unsigned long buzzDurationMs = 0;
int currentPattern = 1;
unsigned long lastBuzzMillis = 0;
static uint32_t esgAlarmSequence = 0;
static const char *esgAlarmEventKind = "unknown";

bool buzzWasRealTrigger = false; // true only for handleTrigger()/handlePulse() (real sensor relays) — never for handleTest(), so dashboard test beeps don't spam Telegram

// ---------------------------------------------------------------------
// Telegram integration (added BZ06) — deliberately minimal compared to
// the Sensor Unit's notify.cpp: no incoming-command polling (no /status
// command here), just outbound alerts for the handful of events that
// are genuinely useful to know about from the Buzzer Unit specifically:
// it started/stopped sounding a REAL alert, and it was paused/resumed
// from its own dashboard. Test beeps, WiFi reconnects, and e-stop
// toggles are deliberately NOT sent — kept quiet on purpose, matching
// the app-wide "declutter notifications" pass this was added alongside.
// ---------------------------------------------------------------------
bool isTelegramConfigured() {
  return strlen(cfg.telegramBotToken) > 0;
}

bool buzzerTestModeActive = false; // RAM-only — see Sensor Unit's notify.cpp for why this exists

static EsgP01Notify::Queue esgNotifyQueue;
static uint32_t esgNotifyExpired=0;
void sendTelegramMessage(const String &text) {
  if (!isTelegramConfigured() || !cfg.telegramEnabled) return;

  String fullText = text;
  if (buzzerTestModeActive) fullText = "🧪 TEST MODE\n\n" + fullText;
  fullText += "\n\n🔊 Device name: " + String(cfg.name) + ", ID: " + String(cfg.id);

  if (!esgNotifyQueue.push(fullText,buzzActive,cfg.telegramBotToken,cfg.telegramChatId,cfg.telegramChatId2,cfg.telegramChatId3))
    Serial.println("[TELEGRAM] Queue full or low heap; message not queued");
}

#define MAX_CALLERS 5
struct CallerEntry { String ip, name, id; long epoch; };
CallerEntry recentCallers[MAX_CALLERS];
int callerIdx = 0;

void logCaller(const String &ip, const String &name, const String &id) {
  time_t t = time(nullptr);
  long epoch = (t > 100000) ? (long)t : -1;
  recentCallers[callerIdx % MAX_CALLERS] = {ip, name, id, epoch};
  callerIdx++;
}

// ---------------------------------------------------------------------
// Auto-tracked sensors (pushed via /announce, /trigger, /pulse)
// ---------------------------------------------------------------------
#define MAX_SENSORS 5
struct SensorSlot {
  String ip, name, id;
  int shortPattern, shortSec, longPattern, longSec, thresholdSec;
  unsigned long lastAnnounceMillis;
  unsigned long lastTriggerMillis;
};
SensorSlot sensors[MAX_SENSORS];
int lastTriggerSensorIdx = -1;

int findOrCreateSensorSlot(const String &ip) {
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip == ip) return i;
  }
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip.length() == 0) { sensors[i].ip = ip; return i; }
  }
  int oldest = 0;
  for (int i = 1; i < MAX_SENSORS; i++) {
    if (sensors[i].lastAnnounceMillis < sensors[oldest].lastAnnounceMillis) oldest = i;
  }
  sensors[oldest] = SensorSlot();
  sensors[oldest].ip = ip;
  return oldest;
}

#define SENSOR_TIMEOUT_MS 90000UL
void pruneStaleSensors() {
  unsigned long now = millis();
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip.length() == 0) continue;
    unsigned long a = sensors[i].lastAnnounceMillis, t = sensors[i].lastTriggerMillis;
    unsigned long lastSeen = (a == 0) ? t : ((t == 0) ? a : ((now - a) < (now - t) ? a : t));
    if (lastSeen > 0 && now - lastSeen > SENSOR_TIMEOUT_MS) {
      sensors[i] = SensorSlot();
      if (lastTriggerSensorIdx == i) lastTriggerSensorIdx = -1;
    }
  }
}


// ---------------------------------------------------------------------
// OLED / display state
// ---------------------------------------------------------------------
// The existing five-second setup hold is timed by Timer1 so TLS cannot
// delay silencing the output. Wi-Fi reconfiguration stays in the main loop.
void checkButton() {
  if (!Esg12Buzzer::takeSetupRequest()) return;
  Serial.println("[MAIN] Setup button held; switching to Access Point mode.");
  forceApMode();
}

void updateBuzzer() {
  if (!buzzActive) { Esg12Buzzer::stop(); return; }
  // A hardware timer owns the actual GPIO and absolute deadline, even while
  // synchronous networking is in progress. Main loop only reconciles state.
  if (!Esg12Buzzer::running() || millis()-buzzStartMillis>=buzzDurationMs) {
    Esg12Buzzer::stop(); buzzActive=false;
    Esg06::broadcastStateHint(apMode);
    if (buzzWasRealTrigger) {
      sendTelegramMessage("✅ Buzzer Alert Ended"); buzzWasRealTrigger=false;
    }
    return;
  }
  Esg12Buzzer::mute(cfg.buzzerPaused || buzzerEStopActive);
}

void checkEstopAutoResume() {
  if (buzzerEStopActive && millis() - buzzerEStopStartMillis >= ESTOP_DURATION_MS) {
    buzzerEStopActive = false;
    Esg12Buzzer::mute(cfg.buzzerPaused);
    Esg06::broadcastStateHint(apMode);
    Serial.println("[MAIN] Emergency Stop auto-resumed after 5 minutes.");
  }
}

// ---------------------------------------------------------------------
// Auth (optional — empty username = no login required)
// ---------------------------------------------------------------------
static bool esg14AdminAllowed() {
  if(!Esg14::stationRequest(server.client().localIP())){server.send(403,"text/plain","Private peer link only");return false;}
  return true;
}
bool checkAuth() {
  if(!esg14AdminAllowed())return false;
  if(Esg13Direct::enabled()){server.send(403,"text/plain","Direct bench: peer authentication only");return false;}
  const bool readOnly = server.method() == HTTP_GET && (server.uri() == "/" || server.uri() == "/info");
  if (!readOnly && !Esg06::mutationAllowed(server,server.client().localIP().toString())) {
    server.send(403,"text/plain","Cross-origin request blocked"); return false;
  }
  if (!strlen(cfg.dashUsername) || !strlen(cfg.dashPassword)) {
    server.send(403, "text/plain", "Configure the device in the ESG app");
    return false;
  }
  if (!(apMode) && !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::allowed(server.uri()) && EsgFamily::homeLan(server) && EsgFamily::authenticated(server)) return true;
  if (server.authenticate(cfg.dashUsername, cfg.dashPassword)) return true;
  server.requestAuthentication();
  return false;
}

// ---------------------------------------------------------------------
// HTTP handlers — buzzer control (no auth — sensor ESPs call these freely)
// ---------------------------------------------------------------------
unsigned long getDurationArg(unsigned long defaultMs) {
  if (server.hasArg("duration")) {
    long v = server.arg("duration").toInt();
    if (v > 0 && v <= 300000L) return (unsigned long)v;
  }
  return defaultMs;
}

int getPatternArg(int defaultPattern) {
  if (server.hasArg("pattern")) {
    int p = server.arg("pattern").toInt();
    if (p >= 1 && p <= PATTERN_COUNT) return p;
  }
  return defaultPattern;
}

void startPattern(int patternId, unsigned long durationMs) {
  currentPattern = patternId;
  buzzDurationMs = durationMs;
  buzzActive = true;
  buzzStartMillis = millis();
  lastBuzzMillis = millis();
  // The ISR owns pattern edges and cutoff from the instant of acceptance.
  Esg12Buzzer::start(patternId,durationMs,cfg.buzzerPaused || buzzerEStopActive);
}

void recordTriggerSource() {
  String ip = server.client().remoteIP().toString();
  int idx = findOrCreateSensorSlot(ip);
  if (server.hasArg("sensorName")) sensors[idx].name = server.arg("sensorName").substring(0, 48);
  if (server.hasArg("sensorId")) sensors[idx].id = server.arg("sensorId").substring(0, 32);
  sensors[idx].lastTriggerMillis = millis();
  lastTriggerSensorIdx = idx;
  logCaller(ip, sensors[idx].name, sensors[idx].id);
}

#if 1
struct EsgChallengeSlot { String nonce; IPAddress source; uint32_t issued=0; int key=-1; };
static EsgChallengeSlot esgChallengeSlots[5];
static String esgAck;

static void esgPeerChallenge() {
  using namespace EsgPeer;
  String client = server.arg("client");
  const int key=(server.args()==2 && isHex(client,32)) ? matchingKey("challenge:"+client,server.arg("proof")) : -1;
  if (key<0) {
    server.send(403, "text/plain", "Peer authentication required"); return;
  }
  const uint32_t now=millis();
  const IPAddress source=server.client().remoteIP();
  EsgChallengeSlot *slot=nullptr;
  for (auto &entry:esgChallengeSlots) {
    if (entry.nonce.length() && uint32_t(now-entry.issued)<=8000UL) {
      // Refresh an unconsumed challenge from the same peer IP instead of forcing an 8s 409 blackout on retry.
      if (entry.source==source) { slot=&entry; break; }
    } else if (!slot) slot=&entry;
  }
  if (!slot) { server.send(429,"text/plain","Peer challenge capacity reached"); return; }
  slot->nonce=nonce(); slot->issued=now; slot->source=source; slot->key=key;
  if (!isHex(slot->nonce,32)) { slot->nonce=""; server.send(503,"text/plain","Nonce unavailable"); return; }
  String proof=macFor(slot->key,"server:"+client+":"+slot->nonce);
  if (!isHex(proof,64)) { slot->nonce=""; server.send(503,"text/plain","Authentication unavailable"); return; }
  server.send(200,"text/plain",slot->nonce+"|"+proof);
}
#endif

static bool esgPeerAllowed(bool permitAdminTest = false) {
#if 1
  using namespace EsgPeer;
  esgAck = "";
  String n = server.header("X-ESG-Nonce");
  String supplied = server.header("X-ESG-Mac");
  if (permitAdminTest && !n.length() && !supplied.length()) {
    if (!Esg06::browserRequestAllowed(server,server.client().localIP().toString())) {
      server.send(403,"text/plain","Cross-origin request blocked"); return false;
    }
    return checkAuth();
  }
  EsgChallengeSlot *slot=nullptr;
  for (auto &entry:esgChallengeSlots) {
    if (entry.source==server.client().remoteIP() && entry.nonce.length()==32 &&
        uint32_t(millis()-entry.issued)<=8000UL && equal(n,entry.nonce,32)) { slot=&entry; break; }
  }
  if (server.args() > 10 || !slot) {
    server.send(403, "text/plain", "Peer challenge expired or missing"); return false;
  }
  String request = field(server.uri());
  for (int i = 0; i < server.args(); ++i) request += field(server.argName(i)) + field(server.arg(i));
  if (request.length() > 768 || !equal(supplied, macFor(slot->key,"request:" + n + ":" + request), 64)) {
    server.send(403, "text/plain", "Peer command authentication failed"); return false;
  }
  slot->nonce = "";  // consume before performing any side effect
  esgAck = macFor(slot->key,"ack:" + n + ":" + request + ":200");
  if (!isHex(esgAck, 64)) { server.send(503, "text/plain", "Authentication unavailable"); return false; }
#else
  // A fresh candidate without peer provisioning must not accept anonymous alarm commands.
  if (permitAdminTest) return checkAuth();
  server.send(503, "text/plain", "Peer provisioning required");
  return false;
#endif
  return true;
}

static void esgPeerOk() {
#if 1
  if (esgAck.length() == 64) server.sendHeader("X-ESG-Ack", esgAck);
  esgAck = "";
#endif
  server.send(200, "text/plain", "OK");
}

static void classifyRelayEvent() {
  String kind = server.arg("event");
  if (kind == "test") esgAlarmEventKind = "test";
  else if (kind == "panic") esgAlarmEventKind = "panic";
  else if (kind == "intrusion") esgAlarmEventKind = "intrusion";
  else esgAlarmEventKind = "unknown";
}

void handleTrigger() {
  if (!esgPeerAllowed()) return;
  if (server.arg("event") == "test" && buzzActive && buzzWasRealTrigger) { server.send(409, "text/plain", "Alarm already active"); return; }
  if (cfg.buzzerPaused || buzzerEStopActive) {
    server.send(409, "text/plain", "Buzzer paused or emergency stop active");
    return;
  }

  recordTriggerSource();
  unsigned long dur = getDurationArg(5000);
  int pattern = getPatternArg(1);
  const bool realActive=buzzActive && buzzWasRealTrigger && millis()-buzzStartMillis<buzzDurationMs;
  if (realActive) {
    dur=Esg06::preserveDuration(millis()-buzzStartMillis,buzzDurationMs,dur);
    // Never replace an active panic with a lower-priority pulse/trigger.
    if (strcmp(esgAlarmEventKind,"panic")==0 && server.arg("event")!="panic") {
      buzzDurationMs=(millis()-buzzStartMillis)+dur;
      Esg12Buzzer::extend(dur);
      esgPeerOk();
      Esg06::broadcastStateHint(apMode);
      return;
    }
  }
  startPattern(pattern, dur);
  classifyRelayEvent();
  buzzWasRealTrigger = strcmp(esgAlarmEventKind, "test") != 0;
  if (buzzWasRealTrigger) ++esgAlarmSequence;
  Serial.print("[BUZZ] Trigger — pattern "); Serial.print(pattern);
  Serial.print(" for "); Serial.print(dur); Serial.println("ms");
  esgPeerOk();
  Esg06::broadcastStateHint(apMode);
  int idx = lastTriggerSensorIdx;
  String from = (idx >= 0) ? sensors[idx].name + " (" + sensors[idx].id + ")" : "an unnamed sensor";
  if (buzzWasRealTrigger) sendTelegramMessage(String(strcmp(esgAlarmEventKind, "panic") == 0 ? "Manual panic requested" : "Buzzer output requested") + "\n\nSource: " + from);
}

void handleTest() {
  if (!esgPeerAllowed(true)) return;
  if (buzzActive && buzzWasRealTrigger) { server.send(409, "text/plain", "Alarm already active"); return; }
  if (cfg.buzzerPaused || buzzerEStopActive) {
    server.send(409, "text/plain", "Buzzer paused or emergency stop active");
    return;
  }

  unsigned long dur = getDurationArg(5000);
  int pattern = getPatternArg(1);
  if (dur > 5000UL) { server.send(400,"text/plain","Test duration too long"); return; }
  startPattern(pattern, dur);
  esgAlarmEventKind = "test";
  buzzWasRealTrigger = false;
  Serial.println("[BUZZ] Test beep");
  esgPeerOk();
  Esg06::broadcastStateHint(apMode);
}

void handlePulse() {
  if (!esgPeerAllowed()) return;
  if (server.arg("event") == "test" && buzzActive && buzzWasRealTrigger) { server.send(409, "text/plain", "Alarm already active"); return; }
  if (cfg.buzzerPaused || buzzerEStopActive) {
    server.send(409, "text/plain", "Buzzer paused or emergency stop active");
    return;
  }

  recordTriggerSource();
  unsigned long dur = getDurationArg(10000);
  int pattern = getPatternArg(2);
  const bool realActive=buzzActive && buzzWasRealTrigger && millis()-buzzStartMillis<buzzDurationMs;
  if (realActive) {
    dur=Esg06::preserveDuration(millis()-buzzStartMillis,buzzDurationMs,dur);
    // Never replace an active panic with a lower-priority pulse/trigger.
    if (strcmp(esgAlarmEventKind,"panic")==0 && server.arg("event")!="panic") {
      buzzDurationMs=(millis()-buzzStartMillis)+dur;
      Esg12Buzzer::extend(dur);
      esgPeerOk();
      Esg06::broadcastStateHint(apMode);
      return;
    }
  }
  startPattern(pattern, dur);
  classifyRelayEvent();
  buzzWasRealTrigger = strcmp(esgAlarmEventKind, "test") != 0;
  if (buzzWasRealTrigger) ++esgAlarmSequence;
  Serial.print("[BUZZ] Pulse — pattern "); Serial.print(pattern);
  Serial.print(" for "); Serial.print(dur); Serial.println("ms");
  esgPeerOk();
  Esg06::broadcastStateHint(apMode);
  int idx = lastTriggerSensorIdx;
  String from = (idx >= 0) ? sensors[idx].name + " (" + sensors[idx].id + ")" : "an unnamed sensor";
  if (buzzWasRealTrigger) sendTelegramMessage(String(strcmp(esgAlarmEventKind, "panic") == 0 ? "Manual panic requested" : "Buzzer output requested") + "\n\nSource: " + from);
}

void handleStop() {
  if (!esgPeerAllowed(true)) return;

  Esg12Buzzer::stop();
  buzzActive = false;
  buzzWasRealTrigger = false;
  Serial.println("[BUZZ] Stopped");
  esgPeerOk();
  Esg06::broadcastStateHint(apMode);
}

void handleAnnounce() {
  if (!esgPeerAllowed()) return;
  // Never attribute a legacy announcement to a caller-selected address.
  String ip = server.client().remoteIP().toString();
  int idx = findOrCreateSensorSlot(ip);
  if (server.hasArg("name")) sensors[idx].name = server.arg("name").substring(0, 48);
  if (server.hasArg("id")) sensors[idx].id = server.arg("id").substring(0, 32);
  if (server.hasArg("shortPattern")) sensors[idx].shortPattern = server.arg("shortPattern").toInt();
  if (server.hasArg("shortSec")) sensors[idx].shortSec = server.arg("shortSec").toInt();
  if (server.hasArg("longPattern")) sensors[idx].longPattern = server.arg("longPattern").toInt();
  if (server.hasArg("longSec")) sensors[idx].longSec = server.arg("longSec").toInt();
  if (server.hasArg("thresholdSec")) sensors[idx].thresholdSec = server.arg("thresholdSec").toInt();
  sensors[idx].lastAnnounceMillis = millis();
  esgPeerOk();
  Esg06::broadcastStateHint(apMode);
}

// --- Pause / Resume ---
#if 1
static String esgControlNonce;
static unsigned long esgControlAt = 0;
static String esgControlAction;
static String esgControlRequestNonce;
static bool esgControlSilent = false;
static bool esgControlAuthorized = false;
static void esgControlReply(int code, const char *message) {
  if (!esgControlAuthorized) { server.send(code, "text/plain", message); return; }
  const String status = String(code);
  const String proof = EsgIdentity::sign("esg-control-ack-v1:buzzer:" + esgControlRequestNonce + ":" + esgControlAction + ":" + (esgControlSilent ? "1" : "0") + ":" + status);
  if (proof.length() != 64) { server.send(503, "text/plain", "Proof unavailable"); return; }
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-ESG-Control-Ack", proof);
  server.send(code, "text/plain", message);
}
#else
static void esgControlReply(int code, const char *message) { server.send(code, "text/plain", message); }
#endif
static bool esgControlAuth() {
#if 1
  if (esgControlAuthorized) return true;
#endif
  return checkAuth();
}
static bool esgSilentControl() {
#if 1
  if (esgControlAuthorized) return esgControlSilent;
#endif
  return server.hasArg("silent");
}

void handlePause() {
  if (!esgControlAuth()) return;
  cfg.buzzerPaused = true;
  buzzActive = false;
  buzzWasRealTrigger = false;
  Esg12Buzzer::stop();
  if (!saveConfig()) { esgControlReply(503, "Paused in RAM only; may resume after reboot; storage recovery required"); Esg06::broadcastStateHint(apMode); return; }
  esgControlReply(200, "OK");
  Esg06::broadcastStateHint(apMode);
  if (!esgSilentControl()) {
    sendTelegramMessage("🔕 Buzzer Paused\n\nThis device will not sound until resumed.");
  }
}
void handleResume() {
  if (!esgControlAuth()) return;
  const bool prior=cfg.buzzerPaused;
  cfg.buzzerPaused = false;
  if (!saveConfig()) { cfg.buzzerPaused=prior; esgControlReply(503, "Persistence failed; pause state unchanged; recovery required"); return; }
  esgControlReply(200, "OK");
  Esg06::broadcastStateHint(apMode);
  if (!esgSilentControl()) {
    sendTelegramMessage("🔔 Buzzer Resumed");
  }
}

// --- Emergency Stop (5 min, RAM-only, auto-resume) ---
void handleEstopToggle() {
  if (!checkAuth()) return;
if (!buzzerEStopActive) {
    buzzerEStopActive = true;
    buzzerEStopStartMillis = millis();
  } else {
    buzzerEStopActive = false;
  }
  Esg12Buzzer::mute(cfg.buzzerPaused || buzzerEStopActive);
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}

// --- OLED on/off (also settable from dashboard, not just the button) ---

// ---------------------------------------------------------------------
// Manual sensor management (pull model)
// ---------------------------------------------------------------------
int countManualSensors() {
  int n = 0;
  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) if (strlen(cfg.manualSensors[i].ip) > 0) n++;
  return n;
}

void handleAddSensor() {
  if (!checkAuth()) return;
if (!server.hasArg("ip")) { server.send(400, "text/plain", "Missing ip"); return; }
  String ip = server.arg("ip");
  ip.trim();
  String user = server.hasArg("username") ? server.arg("username") : "";
  String pass = server.hasArg("password") ? server.arg("password") : "";
  IPAddress parsedIp;
  if (!parsedIp.fromString(ip) || ip.length() >= 16 || !Esg17::cleanText(user) || !Esg17::cleanText(pass)) {
    server.send(400, "text/plain", "Invalid IP or credentials"); return;
  }

  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
    if (ip.equals(String(cfg.manualSensors[i].ip))) {
      server.send(409, "text/plain", "Sensor already added"); return;
    }
  }
  int uniqueTotal = countManualSensors();
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip.length() == 0) continue;
    bool inManual = false;
    for (int m = 0; m < MAX_MANUAL_SENSORS; m++) {
      if (sensors[i].ip.equals(String(cfg.manualSensors[m].ip))) { inManual = true; break; }
    }
    if (!inManual) uniqueTotal++;
  }
  if (uniqueTotal >= MAX_SENSORS) {
    server.send(400, "text/plain", "Max 5 connected sensors reached"); return;
  }
  int freeSlot = -1;
  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
    if (strlen(cfg.manualSensors[i].ip) == 0) { freeSlot = i; break; }
  }
  if (freeSlot < 0) { server.send(400, "text/plain", "Max 5 manual sensors"); return; }

  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503, "text/plain", "Insufficient memory; configuration unchanged"); return; }
  ip.toCharArray(cfg.manualSensors[freeSlot].ip, sizeof(cfg.manualSensors[freeSlot].ip));
  user.toCharArray(cfg.manualSensors[freeSlot].username, sizeof(cfg.manualSensors[freeSlot].username));
  pass.toCharArray(cfg.manualSensors[freeSlot].password, sizeof(cfg.manualSensors[freeSlot].password));
  if (!saveConfig()) { server.send(503, "text/plain", "Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}

void handleRemoveSensor() {
  if (!checkAuth()) return;
if (!server.hasArg("ip")) { server.send(400, "text/plain", "Missing ip"); return; }
  String ip = server.arg("ip");
  ip.trim();
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
    if (ip.equals(String(cfg.manualSensors[i].ip))) {
      memset(&cfg.manualSensors[i], 0, sizeof(ManualSensorEntry));
    }
  }
  if (!saveConfig()) { server.send(503, "text/plain", "Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}

// ---------------------------------------------------------------------
// Setup page (AP mode only)
// ---------------------------------------------------------------------
static const char SETUP_HTML[] PROGMEM = R"SETUPPAGE(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the ESG Android app and choose Set up a new device. Select the device in the app and follow Wi-Fi setup. This page does not accept Wi-Fi passwords.</p></body></html>)SETUPPAGE";

// ---------------------------------------------------------------------
// Main dashboard — full-width desktop layout matching Sensor Unit style
// ---------------------------------------------------------------------

static const char EMERGENCY_HTML[] PROGMEM = R"EMERG(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>ESG Buzzer Emergency</title><style>body{font:15px system-ui;margin:0;padding:20px;background:#0b1412;color:#e3eeeb}.card{max-width:460px;margin:auto;background:#12201d;border:1px solid #1e3530;border-radius:14px;padding:18px}h2{margin:0 0 8px;color:#10b981}p{color:#9cb3ad;line-height:1.45}.row{display:flex;justify-content:space-between;padding:8px 0;border-bottom:1px solid #1c2e2a}.btns{display:flex;gap:10px;margin-top:16px}button{flex:1;padding:11px;border:0;border-radius:10px;font-weight:700;cursor:pointer}.stop{background:#dc2626;color:#fff}.rst{background:#1f2f2c;color:#e3eeeb}</style></head><body><div class="card"><h2>ESG Buzzer Unit</h2><p>Use the <b>Echo Smart Guard</b> mobile app for full live controls and setup.</p><div class="row"><span>State</span><b id="st">--</b></div><div class="row"><span>Siren</span><b id="sr">--</b></div><div class="row"><span>Wi-Fi</span><b id="wf">--</b></div><div class="btns"><button class="stop" onclick="act('/stop')">Stop Siren</button><button class="rst" onclick="act('/restart')">Restart</button></div></div><script>const h={'X-ESG-Intent':'1'};function r(){fetch('/info',{headers:h}).then(x=>x.json()).then(d=>{document.getElementById('st').textContent=d.estopActive?'E-STOP':(d.buzzerPaused?'Paused':'Active');document.getElementById('sr').textContent=d.buzzActive?'SOUNDING':'Standby';document.getElementById('wf').textContent=d.currentSsid||'--';}).catch(()=>{});}function act(u){fetch(u,{method:'POST',headers:h}).then(()=>setTimeout(r,300)).catch(()=>{});}r();</script></body></html>)EMERG";

void handleRoot() {
  if (apMode) {
    server.send_P(200, "text/html; charset=utf-8", SETUP_HTML);
    return;
  }
  if (!checkAuth()) return;
  server.sendHeader(F("X-Frame-Options"), F("DENY"));
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send_P(200, "text/html; charset=utf-8", EMERGENCY_HTML);
}

void handleInfoOptions() {


  server.send(204);
}

static String esgJsonEscape(const String &value) {
  String out;
  out.reserve(value.length() + 8);
  const char hex[] = "0123456789abcdef";
  for (unsigned int i = 0; i < value.length(); ++i) {
    unsigned char c = (unsigned char)value[i];
    if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
    else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
    else { out += (char)c; }
  }
  return out;
}

void handleInfo() {
  // Unauthenticated discovery reveals type only, never live status, identities,
  // network topology, history or heap. Authenticated dashboard retains its API.
  if (!strlen(cfg.dashUsername) || !strlen(cfg.dashPassword) ||
      !(server.authenticate(cfg.dashUsername, cfg.dashPassword) || (!apMode && !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::homeLan(server) && EsgFamily::authenticated(server)))) {
    if (server.hasHeader("Authorization")) {
      server.send(401, "text/plain", "Unauthorized");
    } else {
      server.send(200, "application/json", "{\"deviceType\":\"buzzer\",\"authenticationRequired\":true}");
    }
    return;
  }
  String json = "{";
  // Reserved upfront so the ~30 "+=" concatenations below reuse this one
  // buffer instead of repeatedly reallocating — this handler is hit every
  // ~3 seconds by the dashboard, and the resulting heap churn from dozens
  // of tiny reallocations per call was fragmenting the heap badly enough
  // to crash the device every few minutes. 1800 bytes comfortably covers
  // the worst case (5 sensors + 5 manual sensors + history arrays).
  json.reserve(2400);
  json += "\"name\":\"" + esgJsonEscape(String(cfg.name)) + "\",";
  json += "\"id\":\"" + esgJsonEscape(String(cfg.id)) + "\",";
  json += "\"firmwareVersion\":\"" + String(FIRMWARE_VERSION) + "\",";
  json += "\"persistenceBlocked\":" + String((configRecoveryRequired || configWritesBlocked) ? "true" : "false") + ",";
  json += "\"buildId\":\"" + String(ESG_BUILD_ID) + "\",";
  json += "\"buildRole\":\"buzzer\",";
  json += "\"cpuMHz\":" + String(ESP.getCpuFreqMHz()) + ",";
  json += "\"peerAuthMode\":\"provisioned-hmac-candidate\",";
  json += "\"freeHeapBytes\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"rssi\":" + String(WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0) + ",";
  json += "\"resetReason\":\"" + esgJsonEscape(ESP.getResetReason()) + "\",";
  json += "\"uptimeSeconds\":" + String(millis() / 1000UL) + ",";
  json += "\"bootEpoch\":\"" + EsgIdentity::bootEpoch() + "\",";
  json += "\"testMode\":" + String(buzzerTestModeActive ? "true" : "false") + ",";
  json += "\"currentMode\":\"" + esgJsonEscape(String(cfg.currentMode)) + "\",";
  json += "\"alarmEventKind\":\"" + String(esgAlarmEventKind) + "\",";
  json += "\"buzzActive\":" + String(buzzActive ? "true" : "false") + ",";
  json += "\"buzzerPaused\":" + String(cfg.buzzerPaused ? "true" : "false") + ",";
  json += "\"estopActive\":" + String(buzzerEStopActive ? "true" : "false") + ",";
  json += "\"telegramConfigured\":" + String(isTelegramConfigured() ? "true" : "false") + ",";
  json += "\"telegramEnabled\":" + String(cfg.telegramEnabled ? "true" : "false") + ",";
  json += "\"telegramPending\":" + String(esgNotifyQueue.count()) + ",";
  json += "\"telegramExpired\":" + String(esgNotifyExpired) + ",";
  json += "\"currentPattern\":" + String(currentPattern) + ",";
  json += "\"lastBuzzSecAgo\":" + String(lastBuzzMillis > 0 ? (long)((millis() - lastBuzzMillis) / 1000) : -1) + ",";
  json += "\"recentCallers\":[";
  {
    bool firstCaller = true;
    for (int offset = 1; offset <= MAX_CALLERS; offset++) {
      int idx = ((callerIdx - offset) % MAX_CALLERS + MAX_CALLERS) % MAX_CALLERS;
      if (recentCallers[idx].ip.length() == 0) continue;
      if (!firstCaller) json += ",";
      firstCaller = false;
      json += "{\"ip\":\"" + esgJsonEscape(recentCallers[idx].ip) + "\",\"name\":\"" + esgJsonEscape(recentCallers[idx].name) +
              "\",\"id\":\"" + esgJsonEscape(recentCallers[idx].id) + "\",\"epoch\":" + String(recentCallers[idx].epoch) + "}";
    }
  }
  json += "],";
  json += "\"wifiConnected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false") + ",";
  json += "\"currentSsid\":\"" + esgJsonEscape(WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String("--")) + "\",";
  json += "\"dashboardIp\":\"" + (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("--")) + "\",";
  json += "\"loginEnabled\":" + String(strlen(cfg.dashUsername) > 0 ? "true" : "false") + ",";
  json += "\"sensors\":[";
  {
    bool first = true;
    for (int i = 0; i < MAX_SENSORS; i++) {
      if (sensors[i].ip.length() == 0) continue;
      if (!first) json += ",";
      first = false;
      json += "{";
      json += "\"ip\":\"" + esgJsonEscape(sensors[i].ip) + "\",";
      json += "\"name\":\"" + esgJsonEscape(sensors[i].name) + "\",";
      json += "\"id\":\"" + esgJsonEscape(sensors[i].id) + "\",";
      json += "\"shortPattern\":" + String(sensors[i].shortPattern) + ",";
      json += "\"shortSec\":" + String(sensors[i].shortSec) + ",";
      json += "\"longPattern\":" + String(sensors[i].longPattern) + ",";
      json += "\"longSec\":" + String(sensors[i].longSec) + ",";
      json += "\"thresholdSec\":" + String(sensors[i].thresholdSec) + ",";
      json += "\"lastAnnounceSecAgo\":" + String(sensors[i].lastAnnounceMillis > 0 ? (long)((millis() - sensors[i].lastAnnounceMillis) / 1000) : -1);
      json += "}";
    }
  }
  json += "],";
  json += "\"manualSensors\":[";
  {
    bool first = true;
    for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
      if (strlen(cfg.manualSensors[i].ip) == 0) continue;
      if (!first) json += ",";
      first = false;
      json += "{\"ip\":\"" + esgJsonEscape(String(cfg.manualSensors[i].ip)) + "\"}";
    }
  }
  json += "],";

  // Diagnostics
  json += "\"sessionStartEpoch\":" + String((long)cfg.sessionStartEpoch) + ",";
  {
    String hs = "[", he = "[";
    int count = cfg.historyCount;
    int shown = (count < 5) ? count : 5;
    for (int n = 0; n < shown; n++) {
      int idx = ((count - 1 - n) % 5 + 5) % 5;
      if (n > 0) { hs += ","; he += ","; }
      hs += String((long)cfg.historyStart[idx]);
      he += String((long)cfg.historyEnd[idx]);
    }
    hs += "]"; he += "]";
    json += "\"historyStart\":" + hs + ",";
    json += "\"historyEnd\":" + he + ",";
  }
  {
    String wh = "[";
    int count = cfg.wifiReconnectCount;
    int shown = (count < 5) ? count : 5;
    for (int n = 0; n < shown; n++) {
      int idx = ((count - 1 - n) % 5 + 5) % 5;
      if (n > 0) wh += ",";
      wh += String((long)cfg.wifiReconnectLog[idx]);
    }
    wh += "]";
    json += "\"wifiHistory\":" + wh;
  }
  json += "}";
  server.send(200, "application/json", json);
}

void handleSetInfo() {
  if (!checkAuth()) return;
for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="name" && arg!="id") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!server.hasArg("name") || !server.hasArg("id")) {
    server.send(400, "text/plain", "Missing fields"); return;
  }
  String n = server.arg("name");
  String i = server.arg("id");
  if (!Esg17::cleanText(n) || !Esg17::cleanText(i) || n.length() == 0 || n.length() >= sizeof(cfg.name) || i.length()==0 || i.length() >= sizeof(cfg.id)) {
    server.send(400, "text/plain", "Invalid"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  n.toCharArray(cfg.name, sizeof(cfg.name));
  i.toCharArray(cfg.id, sizeof(cfg.id));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  Serial.println("[CONFIG] Identity updated via dashboard.");
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}

// --- Telegram config endpoints (added BZ06) — same request shape as
// the Sensor Unit's /settelegram, so the app's existing "push this bot
// token/chat ID to every selected device" flow works against both
// device types without any per-type branching.
void handleSetTelegram() {
  if (!checkAuth()) return;
for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="token" && arg!="chatid") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!server.hasArg("token") || !server.hasArg("chatid")) {
    server.send(400, "text/plain", "Missing fields"); return;
  }
  String token = server.arg("token");
  String chatid = server.arg("chatid");
  if (!Esg17::cleanText(token) || !Esg17::cleanText(chatid) || chatid.length()==0 || token.length() == 0 || token.length() >= sizeof(cfg.telegramBotToken) ||
      chatid.length() >= sizeof(cfg.telegramChatId)) {
    server.send(400, "text/plain", "Too long"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  token.toCharArray(cfg.telegramBotToken, sizeof(cfg.telegramBotToken));
  chatid.toCharArray(cfg.telegramChatId, sizeof(cfg.telegramChatId));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
  sendTelegramMessage("✅ Telegram Bot Configuration Updated\n\nThis message confirms the new token/chat ID works.");
}

void handleRemoveTelegram() {
  if (!checkAuth()) return;
// Clear credentials only after verified persistence; no speculative disconnect notification.
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  cfg.telegramBotToken[0] = '\0';
  cfg.telegramChatId[0] = '\0';
  cfg.telegramChatId2[0] = '\0';
  cfg.telegramChatId3[0] = '\0';
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}

// POST /mute, /unmute — same route names as the Sensor Unit's own
// Telegram mute endpoints, so the app's existing DeviceApiService
// calls work against both device types unchanged.
void handleMuteTelegram() {
  if (!checkAuth()) return;
Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  cfg.telegramEnabled = false;
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}
void handleUnmuteTelegram() {
  if (!checkAuth()) return;
Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  cfg.telegramEnabled = true;
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}
void handleTestModeOn() {
  if (!checkAuth()) return;
buzzerTestModeActive = true;
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}
void handleTestModeOff() {
  if (!checkAuth()) return;
buzzerTestModeActive = false;
  server.send(200, "text/plain", "OK");
  Esg06::broadcastStateHint(apMode);
}
// Manages the 2 EXTRA Telegram recipients (the primary one is
// configured via the Telegram Bot setup already in place). Mirrors
// the Sensor Unit's /setextrarecipients exactly.
void handleSetExtraRecipients() {
  if (!checkAuth()) return;
for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="chatid2" && arg!="chatid3") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  String chatid2 = server.hasArg("chatid2") ? server.arg("chatid2") : String(cfg.telegramChatId2);
  String chatid3 = server.hasArg("chatid3") ? server.arg("chatid3") : String(cfg.telegramChatId3);
  if (!Esg17::cleanText(chatid2) || !Esg17::cleanText(chatid3) || chatid2.length() >= sizeof(cfg.telegramChatId2) ||
      chatid3.length() >= sizeof(cfg.telegramChatId3)) {
    server.send(400, "text/plain", "Too long"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  chatid2.toCharArray(cfg.telegramChatId2, sizeof(cfg.telegramChatId2));
  chatid3.toCharArray(cfg.telegramChatId3, sizeof(cfg.telegramChatId3));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}
// Records which mode the app just applied — same purpose as the Sensor
// Unit's /setmode, purely a label for /info to report back later.
void handleApplyMode() {
  if (!checkAuth()) return;
if (server.args() != 1 || !server.hasArg("value")) { server.send(400,"text/plain","Missing mode"); return; }
  const String value = server.arg("value");
  if (value != "off" && value != "home" && value != "red_alert" && value != "test") { server.send(400,"text/plain","Invalid mode"); return; }
  const bool changed = String(cfg.currentMode) != value;
  const bool paused = value == "off";
  const bool priorPaused=cfg.buzzerPaused;
  char priorMode[sizeof(cfg.currentMode)]; memcpy(priorMode,cfg.currentMode,sizeof(priorMode));
  cfg.buzzerPaused = paused;
  value.toCharArray(cfg.currentMode, sizeof(cfg.currentMode));
  if (!saveConfig()) {
    cfg.buzzerPaused=priorPaused; memcpy(cfg.currentMode,priorMode,sizeof(priorMode));
    server.send(503,"text/plain","Persistence failed; live mode unchanged; recovery required"); return;
  }
  if (paused) { Esg12Buzzer::stop(); buzzActive = false; buzzWasRealTrigger = false; }
  buzzerTestModeActive = value == "test";
  server.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(apMode);
  if (changed) sendTelegramMessage("Mode Activated: " + value);
}
void handleSetMode() { handleApplyMode(); }

void handleSetWifi() {
  if (!checkAuth()) return;
  if (buzzActive) {
    server.send(409, "text/plain", "Wait until the alarm is clear before changing Wi-Fi");
    return;
  }
for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="ssid" && arg!="password") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!server.hasArg("ssid")) { server.send(400, "text/plain", "Missing ssid"); return; }
  String ssid = server.arg("ssid");
  String password = server.arg("password");
  if (!Esg17::cleanText(ssid) || !Esg17::cleanText(password) || ssid.length() == 0 || ssid.length() >= sizeof(cfg.wifiSSID) || password.length() >= sizeof(cfg.wifiPassword)) {
    server.send(400, "text/plain", "Invalid"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  if (!Esg18::stageWifi(cfg.wifiSSID, cfg.wifiPassword)) {
    server.send(503, "text/plain", "Wi-Fi recovery marker unavailable");
    return;
  }
  ssid.toCharArray(cfg.wifiSSID, sizeof(cfg.wifiSSID));
  password.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  recordShutdownTimestamp();
  server.send(200, "text/plain", "OK - restarting");
  delay(400);
  ESP.restart();
}

void handleSetAuth() {
  // Network changes require current per-device login.
  if (!checkAuth()) return;
for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="username" && arg!="password") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  String user = server.hasArg("username") ? server.arg("username") : "";
  String pass = server.hasArg("password") ? server.arg("password") : "";
  if (!Esg17::cleanText(user) || !Esg17::cleanText(pass) || user.length() == 0 || user == "esg-family" || user.indexOf(':') >= 0) {
    server.send(400, "text/plain", "Invalid credentials"); return;
  }
  if (pass.length() < 12) {
    server.send(400, "text/plain", "Password must be at least 12 characters"); return;
  }
  if (user.length() >= sizeof(cfg.dashUsername) || pass.length() >= sizeof(cfg.dashPassword)) {
    server.send(400, "text/plain", "Too long"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
  pass.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  Serial.println("[CONFIG] Dashboard login updated.");
  server.send(200, "text/plain", "OK");
}

bool recordShutdownTimestamp() {
  time_t t = time(nullptr);
  if (t > 100000 && cfg.sessionStartEpoch > 0) {
    cfg.lastAliveEpoch = (uint32_t)t;
    if (!saveConfig()) return false;
  }
  return true;
}

void handleRestart() {
  if (!checkAuth()) return;
if (!recordShutdownTimestamp()) {
    server.send(503, "text/plain", "Persistence failed; RAM state may have changed");
    return;
  }
  server.send(200, "text/plain", "Restarting");
  delay(300);
  ESP.restart();
}

void handleFactoryReset() {
  if (!checkAuth()) return;
if (!cfg.buzzerPaused || buzzActive) { server.send(409, "text/plain", "Pause and stop Buzzer before reset"); return; }
  if (!EsgFamily::clearGrants()) { server.send(503,"text/plain","Family grant reset failed"); return; }
  Esg17::LiveConfigGuard<BuzzerConfig> resetGuard(cfg);
  if(!resetGuard.ready()){server.send(503,"text/plain","Insufficient memory; reset not attempted");return;}
  setFactoryConfig();
  if(!saveConfig()){server.send(503,"text/plain","Reset not committed; live configuration restored");return;}
  resetGuard.commit();
  esgNotifyQueue.clear();
  server.send(200, "text/plain", "Reset persisted; restarting");
  delay(300);
  ESP.restart();
}

// ---------------------------------------------------------------------
// Serial commands
// ---------------------------------------------------------------------
#if __has_include("esg_ota_public_key.h")
#define ESG_MAINTENANCE_ROLE "buzzer"
#include "ota_manager.h"
static bool esgMaintenanceSafe() { return !Esg13Direct::enabled() && !Esg14::active() && cfg.buzzerPaused && !buzzActive && !apMode && WiFi.status()==WL_CONNECTED; }
#endif
void checkSerialCommands() {
  if (!Serial.available()) return;
  String line;
  if (!Esg06::readSerialLine(line)) return;
#if __has_include("esg_ota_public_key.h")
  if (line == "OTAIDENTITY") { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); return; }
#endif
  if (line == "STATUS") { EsgRuntime::printStatus(); return; }
  Serial.println(F("Diagnostic only: STATUS or OTAIDENTITY"));
}

// ---------------------------------------------------------------------
// WiFi connect with AP fallback (first-time setup)
// ---------------------------------------------------------------------
bool wifiConnectingMode = false;
static bool pendingWifiVerify = false;
static uint32_t pendingWifiStart = 0;
static bool esgBootStreakCleared = false;
static bool esgCheckBootStreak() {
  if (Esg18::checkBootStreak("/esg-boot-streak")) {
    esgBootStreakCleared = true;
    return true;
  }
  return false;
}

static void attemptConnect(bool waitAtBoot = false) {
  Serial.print("[WIFI] Connecting to "); Serial.println(cfg.wifiSSID);
  WiFi.persistent(false);
  WiFi.mode(Esg14::active()?WIFI_AP_STA:WIFI_STA);
  const bool esgDhcpEnabled = WiFi.config(IPAddress(0,0,0,0), IPAddress(0,0,0,0), IPAddress(0,0,0,0));
  Serial.printf("[ESG-NET] DHCP configuration: %s\n", esgDhcpEnabled ? "OK" : "FAILED");
  // Disables WiFi modem-sleep power-saving — see the matching comment in
  // the Sensor Unit's wifi.cpp for the full explanation. This is the
  // most likely real fix for the "Buzzer Unit Unreachable" / "Back
  // Online" message pairs arriving a minute or so apart, which usually
  // isn't the Buzzer actually losing power — it's the radio's own
  // power-save mode missing a beacon.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  EsgConnectivity::prepare(cfg.wifiSSID);
  WiFi.setAutoReconnect(!Esg14::active());
  WiFi.begin(cfg.wifiSSID, cfg.wifiPassword);
  unsigned long start = millis();
  while (waitAtBoot && WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    apMode = false;
    apModeForcedByButton = false;
    wifiConnectingMode = false;
    Serial.print("[WIFI] Connected. IP: ");
    Serial.println(WiFi.localIP());
    configTime(BUZZ_NTP_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
  } else {
    wifiConnectingMode = true;
    Serial.println("[WIFI] Not connected yet, will keep retrying in the background (no auto-setup-mode).");
  }
}

// Manually switch to setup (Access Point) mode right now — used by
// rapid power-cycle detection and a long-press of the physical button.
// Unlike a failed connection attempt, this is a deliberate request, so
// it's the ONLY thing allowed to actually start the AP.
void forceApMode() {
  if(Esg14::active()){WiFi.softAPdisconnect(true);Esg14::active()=false;}
  esg14RouterLoss=Esg14Policy::Loss();esg14LeaseSeen=false;
  if(Esg13Direct::enabled()){Serial.println(F("[DIRECT BENCH] Setup AP disabled; restore normal firmware for setup"));return;}
  Serial.println("[WIFI] Starting setup (Access Point) mode.");
  pendingWifiVerify = false;
  Esg18::flagClear("/esg-wifi-pending");
  apMode = true;
  apModeForcedByButton = true;
  wifiConnectingMode = false;
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  const String setupSsid = String(AP_SSID) + "-" + String(ESP.getChipId(), HEX);
  if (!WiFi.softAP(setupSsid.c_str(), AP_PASSWORD)) {
    apMode = false;
    wifiConnectingMode = true;
    Serial.println("[WIFI] Setup AP start failed; restart to retry");
    return;
  }
  EsgSetupCode::begin();
  Serial.println(F("[SETUP] App claim available for 10 minutes on unconfigured device"));
  Serial.print("[WIFI] Setup mode. Connect to '");
  Serial.print(setupSsid);
  Serial.print("' then browse to: ");
  Serial.println(WiFi.softAPIP());
}

// ---------------------------------------------------------------------
// Rapid power-cycle detection — lets you manually force setup (Access
// Point) mode with NO USB, just the physical power connection: unplug/
// replug power 3 times quickly. Does NOT use RTC memory (it does not
// survive a genuine power loss on ESP8266 — only resets/deep-sleep
// while VCC stays up). Uses a dedicated flash address well past the
// main BuzzerConfig region (BUZZ_EEPROM_SIZE=700) so it never collides.
//
// Logic: every boot increments a counter. If the device stays powered
// continuously for 10s without another reboot, the counter resets to
// 0 — a normal boot (or an occasional power blip) always clears it
// long before it could reach the trigger count. Only a deliberate
// rapid unplug-replug sequence racks it up to 3.
// ---------------------------------------------------------------------





void connectWifi() {
  if (strlen(cfg.wifiSSID) == 0) {
    Serial.println("[WIFI] No saved WiFi, going to setup mode.");
    forceApMode();
    return;
  }
  pendingWifiVerify = Esg18::flagExists("/esg-wifi-pending");
  if (pendingWifiVerify) pendingWifiStart = millis();
  attemptConnect(false);
}

// Call every loop() iteration. Keeps retrying the saved network forever
// while disconnected — NEVER automatically falls back to AP mode (a
// device running on an inverter may need to wait out a multi-hour power
// cut before the router itself comes back).
#define WIFI_RETRY_INTERVAL_MS 30000UL
void retryWifiIfNeeded() {
#if 1 && 1
  if(!apMode && cfg.wifiSSID[0] && EsgPeer::keyCount()==1) {
    const uint32_t now=millis();const bool lease=EsgConnectivity::hasLease() && WiFi.SSID()==cfg.wifiSSID;
    if(Esg14::active()) {
      if(lease){
        if(!esg14LeaseSeen){esg14LeaseSeen=true;esg14LeaseAt=now;}
        if(Esg14Policy::canDropAP(Esg14Policy::elapsed(now,esg14LeaseAt,Esg14Policy::stableMs),buzzActive,WiFi.softAPgetStationNum())){
          WiFi.softAPdisconnect(true);WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);Esg14::active()=false;esg14RouterLoss=Esg14Policy::Loss();
          Serial.println(F("[HANDOVER] Router recovered; private AP retired"));
        }
      }else esg14LeaseSeen=false;
      // While sounding or hosting a connected peer, do not initiate a router association which retunes the radio.
      if(!lease && (buzzActive || WiFi.softAPgetStationNum() > 0))return;
    } else if(esg14RouterLoss.due(now,lease) && !EsgConnectivity::state().scanning && Esg14Policy::elapsed(now,esg14ApAttempt,Esg14Policy::outageMs)) {
      esg14ApAttempt=now;
      if(Esg14::startAP(EsgPeer::keyAt(0))){Esg14::active()=true;esg14LeaseSeen=false;Serial.println(F("[HANDOVER] Private peer AP started; station recovery retained"));}
    }
  }
#endif
  if (apMode) return; // manual override — never auto-leave this
  if (!wifiConnectingMode && !EsgConnectivity::hasLease()) {
    wifiConnectingMode = true; // was connected, just dropped
    Serial.println("[WIFI] Connection dropped — will retry.");
  }
  if (EsgConnectivity::hasLease()) {
    if (pendingWifiVerify) {
      pendingWifiVerify = false;
      Esg18::flagClear("/esg-wifi-pending");
      Esg18::clearWifiBackup();
      Serial.println(F("[WIFI] New Wi-Fi credentials confirmed."));
    }
    if (wifiConnectingMode) {
      wifiConnectingMode = false;
      configTime(BUZZ_NTP_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
    }
    return;
  }
  if (pendingWifiVerify && uint32_t(millis() - pendingWifiStart) >= 45000UL) {
    if (buzzActive) return;
    Esg18::WifiBackup backup{};
    if (Esg18::readWifiBackup(backup)) {
      Esg17::LiveConfigGuard<BuzzerConfig> guard(cfg);
      if (guard.ready()) {
        memcpy(cfg.wifiSSID, backup.ssid, sizeof(backup.ssid));
        memcpy(cfg.wifiPassword, backup.password, sizeof(backup.password));
        if (saveConfig()) {
          guard.commit();
          if (Esg18::clearWifiBackup()) {
            pendingWifiStart = millis();
            attemptConnect(false);
            return;
          }
        }
      }
    }
    pendingWifiVerify = false;
    Esg18::flagClear("/esg-wifi-pending");
    Serial.println(F("[WIFI] Newly configured Wi-Fi failed — auto-returning to setup AP."));
    forceApMode();
    return;
  }
  if (!wifiConnectingMode) return; // still connected, nothing to do
  if (strlen(cfg.wifiSSID) == 0) return;

  if (!EsgConnectivity::shouldRetryStation()) return;
  Serial.println("[WIFI] Retrying connection...");
  attemptConnect();
}

void logWifiEvent() {
  time_t t = time(nullptr);
  if (t <= 100000) return; // only log once time is meaningful
  static uint32_t lastSavedWifiLog = 0;
  int idx = cfg.wifiReconnectCount % 5;
  cfg.wifiReconnectLog[idx] = (uint32_t)t;
  cfg.wifiReconnectCount = cfg.wifiReconnectCount < 250 ? cfg.wifiReconnectCount + 1 : 5 + (cfg.wifiReconnectCount + 1) % 5;
  if (lastSavedWifiLog == 0 || (uint32_t)t - lastSavedWifiLog >= 900UL) {
    lastSavedWifiLog = (uint32_t)t;
    saveConfig();
  }
}

// ---------------------------------------------------------------------
// Optional locally provisioned public key. No private key belongs in firmware.
#if __has_include("esg_ota_public_key.h")
#include "esg_ota_public_key.h"
#include <Updater.h>
#include <WiFiClientSecureBearSSL.h>
static BearSSL::PublicKey esgOtaKey;
static BearSSL::HashSHA256 esgOtaHash;
static BearSSL::SigningVerifier esgOtaVerifier(&esgOtaKey);
#endif

void setup() {
#if __has_include("esg_ota_public_key.h")
  { String pem(FPSTR(ESG_OTA_PUBLIC_KEY)); esgOtaKey.parse(pem.c_str()); }
  Update.installSignature(&esgOtaHash, &esgOtaVerifier);
#endif
  digitalWrite(PIN_BUZZER, LOW);
  pinMode(PIN_BUZZER, OUTPUT);
  static_assert(PIN_BUZZER<16,"Buzzer output must be GPIO0..15");
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Esg12Buzzer::begin(PIN_BUZZER, PIN_BUTTON);
  Serial.begin(115200);
  delay(200);
  if(!EsgRuntime::begin()){
    Esg12Buzzer::stop(); Serial.println(F("[RECOVERY] Identity unavailable")); return;
  }
  Serial.printf("[ESG-BUILD] %s buzzer CPU=%u MHz\n", ESG_BUILD_ID, ESP.getCpuFreqMHz());
  EEPROM.begin(BUZZ_EEPROM_SIZE);
  loadConfig();
  if(configRecoveryRequired) {
    Serial.println(F("[RECOVERY] Buzzer output disabled; USB backup/restore required")); return;
  }
  EEPROM.end();

  // Push previous session into uptime history before starting a new one.
  if (cfg.sessionStartEpoch > 0 && cfg.lastAliveEpoch >= cfg.sessionStartEpoch) {
    int idx = cfg.historyCount % 5;
    cfg.historyStart[idx] = cfg.sessionStartEpoch;
    cfg.historyEnd[idx] = cfg.lastAliveEpoch;
    cfg.historyCount = cfg.historyCount < 250 ? cfg.historyCount + 1 : 5 + (cfg.historyCount + 1) % 5;
    Serial.println("[MAIN] Recorded previous session into uptime history.");
  }
  cfg.sessionStartEpoch = 0; // set once NTP syncs this session
  if(!saveConfig()) Serial.println(F("[STORAGE] Boot history save failed"));

  if (Esg13Direct::enabled()) {
    // No normal dashboard, enrollment, OTA or administrative routes are registered.
    apMode=false;wifiConnectingMode=false;
    const uint8_t *peer=EsgPeer::keyCount()==1?EsgPeer::keyAt(0):nullptr;
    if(!Esg13Direct::accessPoint(peer)){Serial.println(F("[DIRECT BENCH] AP rejected; restart after checking provisioning"));return;}
    server.collectHeaders("X-ESG-Nonce","X-ESG-Mac");
    server.on("/peer/challenge",HTTP_GET,esgPeerChallenge);
    server.on("/trigger",HTTP_GET,handleTrigger);
    server.on("/pulse",HTTP_GET,handlePulse);
    server.on("/test",HTTP_GET,handleTest);
    server.on("/stop",HTTP_GET,handleStop);
    server.on("/announce",HTTP_GET,handleAnnounce);
    if(EsgRuntime::privateKey()->isEC()) server.getServer().setECCert(EsgRuntime::certificate(),BR_KEYTYPE_EC,EsgRuntime::privateKey());
    else server.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
    server.getServer().setCache(&esgLanTlsSessions);
    server.getServer().setBufferSizes(4421,1109);
    server.begin();esg13DirectReady=true;
    Serial.println(F("[DIRECT BENCH] Private peer HTTPS AP ready; Internet/setup/OTA unavailable"));
    return;
  }
  connectWifi();
  if (esgCheckBootStreak()) {
    Serial.println(F("[RECOVERY] Rapid power-cycle detected — forcing AP setup mode"));
    forceApMode();
  }
  if (!apMode) logWifiEvent(); // initial connect counts as an event too


#if 1
#if 1
  // Fresh or physically requested AP provisioning. No factory login and no HTTP fallback.
  auto manageFamily = []() {
    if (!checkAuth()) return;
    if (apMode || Esg13Direct::enabled() || Esg14::active() || !EsgFamily::homeLan(server)) {
      server.send(403, "text/plain", "Home LAN required"); return;
    }
    EsgFamily::manage(server);
  };
  server.on("/pair/family/issue", HTTP_POST, manageFamily);
  server.on("/pair/family/revoke", HTTP_POST, manageFamily);
  server.on("/pair/enroll", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    if (!(apMode)) { server.send(403, "text/plain", "Setup AP required"); return; }
    // The one-time code is checked only inside the private HTTPS server.
    if ((cfg.wifiSSID[0] != 0 && !apModeForcedByButton) || server.args() != 1 || server.arg("code") != "auto" || server.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(server,WiFi.softAPIP().toString()) || !EsgSetupCode::claim(server.client().remoteIP())) {
      server.send(403, "text/plain", "Setup claim rejected or expired"); return;
    }
    const char hexDigits[] = "0123456789abcdef";
    String key;
    if (!key.reserve(64)) { server.send(503, "text/plain", "Enrollment unavailable"); return; }
    for (size_t i = 0; i < sizeof(EsgRuntime::identityKey); ++i) {
      const uint8_t value = EsgRuntime::identityKey[i];
      key += hexDigits[value >> 4]; key += hexDigits[value & 15];
    }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", String("buzzer:") + key);
  });
  server.on("/pair/wifi-scan", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    if (!(apMode) || WiFi.status() == WL_CONNECTED) { server.send(403, "text/plain", "setup only"); return; }
    server.sendHeader("Cache-Control", "no-store");
    if (!EsgConnectivity::requestSetupScan()) { server.send(202, "text/plain", "pending"); return; }
    server.send(200, "text/plain", EsgConnectivity::setupScanText());
  });
  server.on("/pair/setup", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    Serial.printf("[TLS] Buzzer setup GET reached; heap=%lu; maxblock=%lu\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
    if (!(apMode)) { server.send(403, "text/plain", "Setup AP required"); return; }
    EsgSetupCode::touch();
    const String epoch = EsgIdentity::bootEpoch();
    server.sendHeader("Cache-Control", "no-store");
    server.send(epoch.length() == 32 ? 200 : 503, "text/plain", epoch);
  });
  server.on("/pair/setup", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    static bool committed = false;
    if (committed || !(apMode) || (cfg.wifiSSID[0] != 0 && !apModeForcedByButton) || server.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(server,WiFi.softAPIP().toString()) || !EsgSetupCode::claimActive(server.client().remoteIP())) { server.send(403, "text/plain", "Setup AP required"); return; }
    if (server.args() != 7 || !server.hasArg("ssid") || !server.hasArg("wifiPassword") ||
        !server.hasArg("username") || !server.hasArg("loginPassword") || !server.hasArg("name") ||
        !server.hasArg("epoch") || !server.hasArg("mac")) { server.send(400, "text/plain", "Invalid setup fields"); return; }
    const String ssid = server.arg("ssid"), wifiPass = server.arg("wifiPassword");
    const String user = server.arg("username"), login = server.arg("loginPassword"), name = server.arg("name");
    const String epoch = server.arg("epoch");
    auto clean = [](const String &value) {
      for (size_t i = 0; i < value.length(); ++i) {
        const uint8_t c = (uint8_t)value[i];
        if (c < 32 || c == 127) return false;
      }
      return true;
    };
    if (ssid.length() == 0 || ssid.length() >= sizeof(cfg.wifiSSID) || wifiPass.length() >= sizeof(cfg.wifiPassword) ||
        user.length() == 0 || user.length() >= sizeof(cfg.dashUsername) || user.indexOf(':') >= 0 ||
        login.length() < 12 || login.length() >= sizeof(cfg.dashPassword) || name.length() == 0 || name.length() >= sizeof(cfg.name) ||
        !clean(ssid) || !clean(wifiPass) || !clean(user) || !clean(login) || !clean(name)) {
      server.send(400, "text/plain", "Invalid setup values"); return;
    }
    if (!EsgIdentity::validNonce(epoch) || epoch != EsgIdentity::bootEpoch()) { server.send(403, "text/plain", "Expired setup challenge"); return; }
    auto field = [](const String &value) { return String(value.length()) + ":" + value; };
    const String message = String("esg-setup-v1:buzzer:") + epoch + field(ssid) + field(wifiPass) + field(user) + field(login) + field(name);
    if (!EsgIdentity::equalMac(server.arg("mac"), EsgIdentity::sign(message))) { server.send(403, "text/plain", "Setup authentication failed"); return; }
    Esg17::LiveConfigGuard<BuzzerConfig> setupGuard(cfg);
    if (!setupGuard.ready()) { server.send(503,"text/plain","Setup memory unavailable"); return; }
    if (!Esg18::stageWifi("", "")) {
      server.send(503, "text/plain", "Wi-Fi recovery marker unavailable");
      return;
    }
    ssid.toCharArray(cfg.wifiSSID, sizeof(cfg.wifiSSID));
    wifiPass.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
    user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
    login.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
    name.toCharArray(cfg.name, sizeof(cfg.name));
    if (!saveConfig()) { server.send(503, "text/plain", "Setup persistence failed"); return; }
    setupGuard.commit();
    EsgSetupCode::close();
    committed = true;
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", "Setup persisted; restarting");
    delay(500);
    ESP.restart();
  });
#endif
  server.on("/pair/proof", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    String proof = EsgIdentity::proof("buzzer", server.arg("nonce"));
    if (server.args() != 1 || proof.length() != 64) { server.send(400, "text/plain", "Invalid challenge"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", proof);
  });
#endif
#if 1
  server.on("/pair/alarm", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    String n = server.arg("nonce");
    if (server.args() != 2 || !EsgIdentity::validNonce(n) || !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-alarm-query-v1:buzzer:" + n))) { server.send(403, "text/plain", "Authentication required"); return; }
    String active = (buzzActive && buzzWasRealTrigger) ? "1" : "0";
    String count = String((uint32_t)(esgAlarmSequence));
    String proof = EsgIdentity::alarmProof("buzzer", n, active, count);
    if (proof.length() != 64) { server.send(503, "text/plain", "Proof unavailable"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", active + "|" + count + "|" + proof);
  });
#endif
#if 1
  server.on("/pair/alarm/v2", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    const String n = server.arg("nonce");
    if (server.args() != 2 || !EsgIdentity::validNonce(n) ||
        !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-alarm-query-v2:buzzer:" + n))) {
      server.send(403, "text/plain", "Authentication required"); return;
    }
    const String epoch = EsgIdentity::bootEpoch();
    const String active = (buzzActive && buzzWasRealTrigger) ? "1" : "0";
    const String count = String((uint32_t)(esgAlarmSequence));
    const String proof = EsgIdentity::sign("esg-alarm-v2:buzzer:" + n + ":" + epoch + ":" + active + ":" + count);
    if (epoch.length() != 32 || proof.length() != 64) { server.send(503, "text/plain", "Proof unavailable"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", epoch + "|" + active + "|" + count + "|" + proof);
  });
#endif
#if 1
  server.on("/pair/control/challenge", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    const String client = server.arg("client");
    if (server.args() != 2 || !EsgIdentity::validNonce(client) ||
        !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-control-challenge-v1:buzzer:" + client))) {
      server.send(403, "text/plain", "Authentication required"); return;
    }
    if (esgControlNonce.length() && millis() - esgControlAt < 8000UL) { server.send(409, "text/plain", "Challenge busy"); return; }
    uint8_t raw[16]; ESP.random(raw, sizeof(raw));
    const char hex[] = "0123456789abcdef";
    esgControlNonce = "";
    if (!esgControlNonce.reserve(32)) { server.send(503, "text/plain", "Nonce unavailable"); return; }
    for (size_t i=0; i<sizeof(raw); ++i) { esgControlNonce += hex[raw[i]>>4]; esgControlNonce += hex[raw[i]&15]; }
    esgControlAt = millis();
    const String proof = EsgIdentity::sign("esg-control-server-v1:buzzer:" + client + ":" + esgControlNonce);
    if (proof.length() != 64) { esgControlNonce = ""; server.send(503, "text/plain", "Proof unavailable"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", esgControlNonce + "|" + proof);
  });
  server.on("/pair/control", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    const String action = server.arg("action");
    const String silent = server.arg("quiet");
    const String nonce = server.arg("nonce");
    if (server.args() != 4 || (action != "pause" && action != "resume") || (silent != "0" && silent != "1") ||
        !EsgIdentity::validNonce(nonce) || nonce != esgControlNonce || millis() - esgControlAt >= 8000UL ||
        !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-control-request-v1:buzzer:" + nonce + ":" + action + ":" + silent))) {
      server.send(403, "text/plain", "Authentication required"); return;
    }
    esgControlNonce = "";
    esgControlRequestNonce = nonce; esgControlAction = action; esgControlSilent = silent == "1";
    esgControlAuthorized = true;
    if (action == "pause") handlePause(); else if (action == "resume") handleResume(); else {}
    esgControlAuthorized = false; esgControlRequestNonce = ""; esgControlAction = "";
  });
#endif
  server.on("/", HTTP_GET, [](){if(!esg14AdminAllowed())return; handleRoot();});
  server.collectHeaders("X-ESG-Nonce", "X-ESG-Mac", "Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
#if 1
  server.on("/peer/challenge", HTTP_GET, esgPeerChallenge);
#endif
  server.on("/trigger", HTTP_GET, handleTrigger);
  server.on("/test", HTTP_GET, handleTest);
  server.on("/test", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleTest();});
  server.on("/pulse", HTTP_GET, handlePulse);
  server.on("/stop", HTTP_GET, handleStop);
  server.on("/stop", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleStop();});
  server.on("/info", HTTP_GET, [](){if(!esg14AdminAllowed())return; handleInfo();});
  server.on("/info", HTTP_OPTIONS, [](){if(!esg14AdminAllowed())return; handleInfoOptions();});
  server.on("/setinfo", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetInfo();});
  server.on("/setwifi", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetWifi();});
  server.on("/setauth", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetAuth();});
  server.on("/announce", HTTP_GET, handleAnnounce);
  server.on("/addsensor", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleAddSensor();});
  server.on("/removesensor", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleRemoveSensor();});
  server.on("/pause", HTTP_POST, [](){if(!esg14AdminAllowed())return; handlePause();});
  server.on("/resume", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleResume();});
  server.on("/settelegram", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetTelegram();});
  server.on("/removetelegram", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleRemoveTelegram();});
  server.on("/mute", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleMuteTelegram();});
  server.on("/testmode/on", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleTestModeOn();});
  server.on("/testmode/off", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleTestModeOff();});
  server.on("/applymode", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleApplyMode();});
  server.on("/setmode", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetMode();});
  server.on("/setextrarecipients", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetExtraRecipients();});
  server.on("/unmute", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleUnmuteTelegram();});
  server.on("/estop/toggle", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleEstopToggle();});
  server.on("/restart", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleRestart();});
  server.on("/factoryreset", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleFactoryReset();});

  // Unsigned network OTA blocked; wired service recovery only until signing is provisioned.
  server.on("/pair/peer", HTTP_POST, [](){
    if(!checkAuth())return;
    if(!(!buzzActive && !apMode && cfg.buzzerPaused && WiFi.status()==WL_CONNECTED && !Esg14::active() && !Esg13Direct::enabled())){server.send(409,"text/plain","Disarm or pause before linking");return;}
    if(server.args()!=2||!server.hasArg("key")||!server.hasArg("publicKey")){server.send(400,"text/plain","Invalid peer fields");return;}
    const String keyText=server.arg("key"),pubText=server.arg("publicKey");
    if(keyText.length()!=64||pubText.length()>1024||pubText.length()%2 ||pubText.length()!=0){server.send(400,"text/plain","Invalid key size");return;}
    auto hex=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    uint8_t peerKey[32];
    auto decode=[&](const String &s,uint8_t *out)->bool{for(unsigned i=0;i<s.length()/2;++i){int a=hex(s[2*i]),b=hex(s[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t((a<<4)|b);}return true;};
    if(!decode(keyText,peerKey)){server.send(400,"text/plain","Invalid key encoding");return;}
    int slot=EsgRuntime::appendPeer(peerKey,nullptr,0);memset(peerKey,0,sizeof(peerKey));
    if(slot<1){server.send(409,"text/plain","Peer rejected or storage unavailable");return;}
    server.sendHeader("Cache-Control","no-store");server.send(200,"text/plain",String("PEER_SAVED_REBOOT_REQUIRED:")+slot);
  });
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::registerRoute(server, [](){ return esgMaintenanceSafe(); }, [](){
    return (server.method()==HTTP_GET || Esg06::mutationAllowed(server,server.client().localIP().toString())) &&
      strlen(cfg.dashUsername) && strlen(cfg.dashPassword) && server.authenticate(cfg.dashUsername,cfg.dashPassword);
  });
#endif
#if 1
  if(EsgRuntime::privateKey()->isEC()) server.getServer().setECCert(EsgRuntime::certificate(),BR_KEYTYPE_EC,EsgRuntime::privateKey());
  else server.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
  server.getServer().setCache(&esgLanTlsSessions);
  // Setup requests are short. Reserve enough space for normal TLS ClientHello
  // and provisioning records while leaving heap for BearSSL RSA handshake.
  // Keep full default buffers on the normal LAN dashboard/OTA path.
  const bool setupAtBoot = (apMode);
  // ESG-TLS-LAN-v1: reuse the existing setup buffer profile on both AP and LAN.
  server.getServer().setBufferSizes(4096 + 325, 1024 + 85);
  Serial.printf("[ESG-TLS] rx=4421 tx=1109 mode=%s heap=%lu maxblock=%lu\n",
      setupAtBoot ? "AP" : "LAN",
      static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
  Serial.printf("[TLS] Buzzer RSA key=%s; setup buffers=%s; heap=%lu; maxblock=%lu\n",
                EsgRuntime::privateKey()->isRSA() ? "YES" : "NO", setupAtBoot ? "reduced" : "reduced",
                (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
#endif
  server.begin();
#if 1
  Serial.println("[WEB] HTTPS server started on port 443 (TLS setup fix v1).");
#else
  Serial.println("[WEB] HTTP development server started on port 80.");
#endif
  Serial.println("[MAIN] Diagnostic commands: STATUS | OTAIDENTITY");

}

// V2 authenticated fresh-address response; V1 broadcast retained only for old Sensors.
#if 1 && 1
static void answerPeerDiscovery() {
  static WiFiUDP discovery;
  static bool started=false, tried=false, replied=false;
  static uint32_t tryAt=0, replyAt=0;
  static IPAddress previousIp, previousMask;
  if (apMode || !EsgConnectivity::hasLease()) {
    if (started) discovery.stop();
    started=false; tried=false; replied=false; return;
  }
  const IPAddress own=WiFi.localIP(), mask=WiFi.subnetMask();
  if (own!=previousIp || mask!=previousMask) {
    if (started) discovery.stop();
    started=false; tried=false; replied=false; previousIp=own; previousMask=mask;
  }
  const uint32_t now=millis();
  if (!started) {
    if (tried && Esg07::elapsed(now,tryAt)<3000UL) return;
    tried=true; tryAt=now; started=discovery.begin(42172)!=0;
  }
  if (!started) return;
  const int size=discovery.parsePacket();
  if (size<=0) return;
  char buffer[160];
  if (size>=(int)sizeof(buffer)) { while (discovery.available()) discovery.read(); return; }
  const int count=discovery.read(reinterpret_cast<uint8_t*>(buffer),size);
  const IPAddress source=discovery.remoteIP();
  if (count!=size || discovery.remotePort()!=42173 ||
      !Esg07::onLink(static_cast<uint32_t>(source),static_cast<uint32_t>(own),static_cast<uint32_t>(mask)) ||
      (replied && Esg07::elapsed(now,replyAt)<200UL) || ESP.getFreeHeap()<10000UL) return;
  buffer[count]=0;
  const String packet(buffer), prefix="esg-peer-find-v2:";
  if (!packet.startsWith(prefix) || packet.length()<prefix.length()+32+1+7+65) return;
  const String nonce=packet.substring(prefix.length(),prefix.length()+32);
  if (!EsgPeer::isHex(nonce,32)) return;
  const String query=prefix+nonce+":"+source.toString();
  if (packet.length()!=query.length()+65 || !packet.startsWith(query+"|")) return;
  const int key=EsgPeer::matchingKey(query,packet.substring(query.length()+1));
  if (key<0) return;
  const String message=String("esg-peer-found-v2:")+nonce+":"+source.toString()+":"+own.toString();
  const String proof=EsgPeer::macFor(key,message);
  if (!EsgPeer::isHex(proof,64)) return;
  const String response=message+"|"+proof;
  replied=true; replyAt=now;
  if (discovery.beginPacket(source,42173)) {
    discovery.write(reinterpret_cast<const uint8_t*>(response.c_str()),response.length());
    discovery.endPacket();
  }
}
#endif

void loop() {
  if(!EsgRuntime::ready()){Esg12Buzzer::stop();EsgRuntime::service();return;}
  if(configRecoveryRequired) {
    Esg12Buzzer::stop();
    String command;
    if(Esg06::readSerialLine(command)) {
      if(command=="RECOVERY_STATUS") Serial.println(F("CONFIG_INVALID BUZZER_DISABLED NO_WRITES"));
      else if(command=="RECOVERY_REBOOT") ESP.restart();
      else {
        uint8_t version=0; String tag;
        if(Esg06::migrationCommand(command,version,tag)) {
          const bool ok=migratePhysicalBuzzer(version,tag.c_str());
          Serial.println(ok?F("MIGRATION_COMMITTED_REBOOT_REQUIRED"):F("MIGRATION_REJECTED_NO_CONFIRMED_COMMIT"));
        } else Serial.println(F("Physical recovery only: RECOVERY_MIGRATE_V<number>:<verified old tag>"));
      }
    }
    delay(10); return;
  }
  updateBuzzer();
  checkButton();
  checkEstopAutoResume();
  if(Esg13Direct::enabled()) {

    if(esg13DirectReady && WiFi.getMode()==WIFI_AP && static_cast<uint32_t>(WiFi.softAPIP())!=0) server.handleClient();
    checkSerialCommands();
    const uint8_t expired=esgNotifyQueue.expire(millis());
    if(expired)esgNotifyExpired=UINT32_MAX-esgNotifyExpired<expired?UINT32_MAX:esgNotifyExpired+expired;
    yield();return;
  }
  retryWifiIfNeeded();             // Keeps trying the saved network forever if disconnected — never auto-AP


#if 1
  // Log setup heap health, not credentials. A route log confirms HTTP
  // was reached; idle logging alone does not prove successful TLS.
  static unsigned long lastTlsHeapLog = 0;
  if ((apMode) && millis() - lastTlsHeapLog >= 5000UL) {
    lastTlsHeapLog = millis();
    Serial.printf("[TLS] Buzzer setup idle; heap=%lu; maxblock=%lu; frag=%u%%\n",
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize(),
                  (unsigned int)ESP.getHeapFragmentation());
  }
#endif
  // ESG network recovery: rebind on interface/IP transition, never downgrade TLS.
  {
    static bool esgSeenInterface = false;
    static uint8_t esgPreviousInterface = 0;
    static uint32_t esgPreviousAddress = 0;
    static uint32_t esg14PreviousStation=0;
    static unsigned long esgLastNetLog = 0;
    const bool esgAp = (apMode || Esg14::active());
    const IPAddress esgIp = esgAp ? WiFi.softAPIP() : WiFi.localIP();
    const uint32_t esgAddress = static_cast<uint32_t>(esgIp);
    const uint8_t esgInterface = esgAp ? (esgAddress ? 1 : 0) :
        ((WiFi.status() == WL_CONNECTED && esgAddress != 0) ? 2 : 0);
    const uint32_t esgActiveAddress = esgInterface ? esgAddress : 0;
    const uint32_t esg14Station=EsgConnectivity::hasLease()?static_cast<uint32_t>(WiFi.localIP()):0;
    if (!esgSeenInterface || esgInterface != esgPreviousInterface || esgActiveAddress != esgPreviousAddress || esg14Station!=esg14PreviousStation) {
      esg14PreviousStation=esg14Station;
      esgSeenInterface = true;
      esgPreviousInterface = esgInterface;
      esgPreviousAddress = esgActiveAddress;
      {
        // begin() closes the old listener and reopens on the configured port.
        // Do not call the application route registration routine again.
        server.stop();
        if (esgInterface != 0) server.begin();
      }
      Serial.printf("[ESG-NET] interface=%u ip=%s mask=%s gateway=%s mac=%s heap=%lu maxblock=%lu\n",
          static_cast<unsigned>(esgInterface), esgIp.toString().c_str(),
          WiFi.subnetMask().toString().c_str(), WiFi.gatewayIP().toString().c_str(), WiFi.macAddress().c_str(),
          static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
    if (millis() - esgLastNetLog >= 60000UL) {
      esgLastNetLog = millis();
      Serial.printf("[ESG-NET] status=%d ip=%s heap=%lu maxblock=%lu\n", static_cast<int>(WiFi.status()),
          esgIp.toString().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
  EsgConnectivity::poll(apMode || Esg14::active());
  // A saved SSID is treated conservatively as commissioned. Never reopen AP on a router outage; use existing physical recovery.
  EsgConnectivity::pollSetupScan(apMode);
#if 1
  {
    static unsigned long esgTlsLastProbe = 0;
    static bool esgTlsProbeSeen = false;
    if (apMode && server.getServer().hasClient() && (!esgTlsProbeSeen || millis() - esgTlsLastProbe >= 1000UL)) {
      esgTlsProbeSeen = true;
      esgTlsLastProbe = millis();
      Serial.printf("[ESG-TLS] pending TCP; heap=%lu maxblock=%lu\n",
          static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
#endif
  const uint32_t esgServeStart = millis();
  server.handleClient();
  updateBuzzer();
  checkButton();
  const uint32_t esgServeElapsed = millis() - esgServeStart;
  static uint32_t esgLastSlowServeLog = 0;
  if (esgServeElapsed >= 1000UL &&
      (esgLastSlowServeLog == 0 || millis() - esgLastSlowServeLog >= 10000UL)) {
    esgLastSlowServeLog = millis();
    Serial.printf("[ESG-PERF] role=buzzer webMs=%lu heap=%lu maxblock=%lu\n",
        (unsigned long)esgServeElapsed, (unsigned long)ESP.getFreeHeap(),
        (unsigned long)ESP.getMaxFreeBlockSize());
  }
#if 1
  esgLanHint(apMode || (Esg14::active() && !EsgConnectivity::hasLease()));
#endif
  if (!esgBootStreakCleared && millis() >= 12000UL) {
    esgBootStreakCleared = true;
    Esg18::flagClear("/esg-boot-streak");
  }
  answerPeerDiscovery();
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::tick(esgMaintenanceSafe());
#endif
  updateBuzzer();
  checkButton();
  checkSerialCommands();
  checkEstopAutoResume();

  static unsigned long lastPruneCheck = 0;
  if (millis() - lastPruneCheck > 5000) {
    lastPruneCheck = millis();
    pruneStaleSensors();
  }

  // Diagnostics: mark session start once NTP syncs, periodic alive-save
  if (!sessionMarked) {
    time_t t = time(nullptr);
    if (t > 100000) {
      cfg.sessionStartEpoch = (uint32_t)t;
      cfg.lastAliveEpoch = (uint32_t)t;
      saveConfig();
      sessionMarked = true;
      Serial.println("[MAIN] NTP time synced — diagnostics now active.");
    } else if (millis() - lastNtpWarnMillis > 30000) {
      lastNtpWarnMillis = millis();
      Serial.println("[MAIN] NTP not synced yet — Diagnostics will stay blank until it syncs.");
    }
  } else if (millis() - lastAliveSaveMillis > ALIVE_SAVE_INTERVAL_MS) {
    lastAliveSaveMillis = millis();
    time_t t = time(nullptr);
    if (t > 100000) {
      cfg.lastAliveEpoch = (uint32_t)t;
      saveConfig();
    }
  }

  if (!apMode) {
    static bool wasConnected = false, bootNoticeQueued = false;
    bool nowConnected = EsgConnectivity::hasLease();
    if(nowConnected && !bootNoticeQueued && !Esg14::active() && !Esg13Direct::enabled()) {
      bootNoticeQueued=true;
      sendTelegramMessage("✅ A Buzzer device is back online\n\nDashboard: https://" + WiFi.localIP().toString());
    }
    // Actual reconnection attempts are now handled by retryWifiIfNeeded()
    // at the top of loop() — this block just watches for a disconnected
    // -> connected transition so it can log it into WiFi Connection
    // History (Diagnostics), same as before.
    if (nowConnected && !wasConnected) {
      Serial.println("[WIFI] Reconnected.");
      configTime(BUZZ_NTP_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
      logWifiEvent();
    }
    wasConnected = nowConnected;
  }
  if (!isTelegramConfigured() || !cfg.telegramEnabled) esgNotifyQueue.clear();
  else {
    const uint8_t expired=esgNotifyQueue.expire(millis());
    if(expired) {
      esgNotifyExpired=UINT32_MAX-esgNotifyExpired<expired?UINT32_MAX:esgNotifyExpired+expired;
      Serial.println(F("[TELEGRAM] Queued notifications expired without confirmed delivery"));
    }
  }
  // Normal build defers network sends while sounding. A dedicated bench build
  // may attempt priority events during the alarm with hardware-timed output.
  // DNS/TLS/HTTP still block remote command handling; never certify this
  // option without measuring STOP, E-stop and watchdog response.
  bool notifyWindow=!buzzActive;
#if ESG12_BENCH_ACTIVE_TELEGRAM
  if (buzzActive && buzzWasRealTrigger && !cfg.buzzerPaused && !buzzerEStopActive && esgNotifyQueue.priorityPending()) notifyWindow=true;
#endif
  if (isTelegramConfigured() && cfg.telegramEnabled && !apMode && notifyWindow && WiFi.status()==WL_CONNECTED && esgNotifyQueue.pending()) {
    const uint32_t notifyStart = millis();
    const int outcome=esgNotifyQueue.tick(cfg.telegramBotToken,cfg.telegramChatId,cfg.telegramChatId2,cfg.telegramChatId3);
    const uint32_t notifyElapsed = millis() - notifyStart;
    updateBuzzer();
    if (notifyElapsed >= 1000UL) {
      Serial.printf("[ESG-PERF] role=buzzer notifyMs=%lu heap=%lu\n",
          (unsigned long)notifyElapsed, (unsigned long)ESP.getFreeHeap());
    }
    if(outcome!=0) Serial.println(outcome>0?"[TELEGRAM] Delivery confirmed":"[TELEGRAM] Delivery failed or uncertain; not replayed");
  }
}
