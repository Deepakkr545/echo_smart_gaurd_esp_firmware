/*
  alarm.cpp — controls up to MAX_BUZZER_UNITS remote buzzer ESP8266
  devices over WiFi (HTTP). Every trigger/test/stop/pulse command is
  sent to ALL configured, non-empty buzzer IP slots (settings.buzzerIps).
*/

#include "alarm.h"
#include "config.h"
#include "notify.h"
#include "wifi.h"
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h")
#include <WiFiUdp.h>
#endif
#if __has_include("esg_tls_secret_local.h")
#include <WiFiClientSecureBearSSL.h>
struct EsgTlsPeer { const char *ip; const char *publicKey; };
#if __has_include("esg_peer_tls_secret_local.h")
#include "esg_peer_tls_secret_local.h"
#endif
#endif
#include <time.h>
#if __has_include("esg_peer_table_secret_local.h") || __has_include("esg_peer_secret_local.h")
#include "esg_peer_protocol.h"
#endif

namespace Alarm {

static bool active = false;
static unsigned long alarmStartMillis = 0;
static unsigned long alarmDurationMs = 0;
static uint32_t triggerCount = 0;
static unsigned long lastTriggerMillis = 0;

static bool slotReachable[MAX_BUZZER_UNITS] = {false, false, false, false, false};
static int lastTargets = 0;
static int lastAcknowledged = 0;
static uint32_t reportCount = 0;
static const char *lastEvent = "unknown";
static String pendingPath;
static String pendingIps[MAX_BUZZER_UNITS];
static int pendingSlot = 0;
static bool pending = false;
static unsigned long pendingSince = 0;
bool deliveryPending() { return pending; }
const char *eventKind() { return lastEvent; }
bool reportableActive() { return active && (strcmp(lastEvent, "intrusion") == 0 || strcmp(lastEvent, "panic") == 0); }
uint32_t reportedAlarmCount() { return reportCount; }
static void cancelPending() {
  pending = false;
  pendingPath = "";
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) pendingIps[i] = "";
}
int deliveryTargets() { return lastTargets; }
int deliveryAcknowledged() { return lastAcknowledged; }
bool deliveryComplete() { return !pending && lastTargets > 0 && lastAcknowledged == lastTargets; }
static unsigned long lastHeartbeatMillis = 0;

// Connect/disconnect history per buzzer slot — last 2 sessions, plus
// when the CURRENT session started (0 = not currently connected, or
// time not synced yet). RAM-only (resets on reboot, like other stats).
struct ConnEvent { uint32_t connectEpoch; uint32_t disconnectEpoch; };
static ConnEvent connHistory[MAX_BUZZER_UNITS][2];
static int connHistCount[MAX_BUZZER_UNITS] = {0, 0, 0, 0, 0};
static uint32_t currentConnectEpoch[MAX_BUZZER_UNITS] = {0, 0, 0, 0, 0};

static void recordConnStateChange(int i, bool nowOk) {
  time_t t = time(nullptr);
  bool synced = t > 100000;

  if (nowOk && !slotReachable[i]) {
    if (synced) currentConnectEpoch[i] = (uint32_t)t;
  } else if (!nowOk && slotReachable[i]) {
    if (synced && currentConnectEpoch[i] > 0) {
      int idx = connHistCount[i] % 2;
      connHistory[i][idx].connectEpoch = currentConnectEpoch[i];
      connHistory[i][idx].disconnectEpoch = (uint32_t)t;
      connHistCount[i]++;
    }
    currentConnectEpoch[i] = 0;
  }
}

// UDP discovery is only an address hint. Every command still requires the
// independently pinned peer public key and fresh challenge/acknowledgement.
#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h") && __has_include("esg_tls_secret_local.h")
static WiFiUDP peerDiscovery;
static bool peerDiscoveryStarted = false;
static String discoveredPeerAddress;
static unsigned long discoveredPeerAt = 0;
static String acknowledgedPeerAddress;
static void receivePeerAddress() {
  if (WiFi.status() != WL_CONNECTED) {
    if (peerDiscoveryStarted) peerDiscovery.stop();
    peerDiscoveryStarted = false;
    discoveredPeerAddress = "";
    return;
  }
  if (sizeof(ESG_PEERS)/sizeof(ESG_PEERS[0]) != 1) return;
  if (!peerDiscoveryStarted) peerDiscoveryStarted = peerDiscovery.begin(42173) != 0;
  if (!peerDiscoveryStarted) return;
  const int size = peerDiscovery.parsePacket();
  if (size <= 0) return;
  char buffer[128];
  if (size >= (int)sizeof(buffer)) { while (peerDiscovery.available()) peerDiscovery.read(); return; }
  const int count = peerDiscovery.read(reinterpret_cast<uint8_t*>(buffer), size);
  if (count != size) return;
  buffer[count] = 0;
  const String source = peerDiscovery.remoteIP().toString();
  const String message = "esg-peer-address-v1:" + source;
  const String expected = message + "|" + EsgPeer::mac(ESG_PEERS[0].key, message);
  if (expected.length() == (unsigned)count && EsgPeer::equal(String(buffer), expected, expected.length())) {
    discoveredPeerAddress = source;
    discoveredPeerAt = millis();
  }
}
#endif

#if __has_include("esg_peer_table_secret_local.h") || __has_include("esg_peer_secret_local.h")
static bool sendAuthenticated(const String &ip, const String &path, unsigned long timeoutMs) {
  using namespace EsgPeer;
  // Each target has an independent wired-provisioned key.
  // Never downgrade to legacy if the secure peer is missing or rejects a request.
  String credentialLabel = ip;
  String destination = ip;
#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h") && __has_include("esg_tls_secret_local.h")
  acknowledgedPeerAddress = "";
#endif
#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h") && __has_include("esg_tls_secret_local.h")
  if (sizeof(ESG_PEERS)/sizeof(ESG_PEERS[0]) == 1) {
    receivePeerAddress();
    credentialLabel = ESG_PEERS[0].ip;
    if (discoveredPeerAddress.length() && millis()-discoveredPeerAt < 15000UL) destination = discoveredPeerAddress;
  }
#endif
  const uint8_t *secret = keyFor(credentialLabel);
  if (!secret || WiFi.status() != WL_CONNECTED) return false;
  String request = canonical(path);
  if (!request.length() || request.length() > 768) return false;
  String clientNonce = nonce();
  if (!isHex(clientNonce, 32)) return false;
  String proof = mac(secret, "challenge:" + clientNonce);
  if (!isHex(proof, 64)) return false;
#if __has_include("esg_tls_secret_local.h")
#if __has_include("esg_peer_tls_secret_local.h")
  const char *publicPem = nullptr;
  for (const auto &entry : ESG_TLS_PEERS) if (credentialLabel == entry.ip) publicPem = entry.publicKey;
  if (!publicPem) return false;
  BearSSL::PublicKey peerKey(publicPem);
  if (ESP.getFreeHeap() < 9000 || ESP.getMaxFreeBlockSize() < 5000) {
    Serial.println(F("[ALARM] Peer TLS deferred: insufficient heap; no acknowledgement")); return false;
  }
  BearSSL::Session peerSession;
  BearSSL::WiFiClientSecure challengeClient;
  challengeClient.setSession(&peerSession);
  // Match the already compiled peer server profile. Hardware TLS compatibility must be measured.
  challengeClient.setBufferSizes(4421, 1109);
  challengeClient.setKnownKey(&peerKey);
  String root = "https://" + destination;
#else
  return false;
  WiFiClient challengeClient;
  String root;
#endif
#else
  String root = "http://" + destination;
  WiFiClient challengeClient;
#endif
  HTTPClient challenge;
  challenge.setTimeout(timeoutMs);
  if (!challenge.begin(challengeClient, root + "/peer/challenge?client=" + clientNonce + "&proof=" + proof)) return false;
  int status = challenge.GET();
  String response;
  if (status == 200 && challenge.getSize() == 97) response = challenge.getString();
  challenge.end();
  challengeClient.stop();
  if (response.length() != 97 || response[32] != '|') return false;
  String serverNonce = response.substring(0, 32);
  if (!isHex(serverNonce, 32) || !equal(response.substring(33), mac(secret, "server:" + clientNonce + ":" + serverNonce), 64)) return false;
  String commandMac = mac(secret, "request:" + serverNonce + ":" + request);
  if (!isHex(commandMac, 64)) return false;
  HTTPClient command;
  command.setTimeout(timeoutMs);
  if (!command.begin(challengeClient, root + path)) return false;
  const char *headers[] = {"X-ESG-Ack"};
  command.collectHeaders(headers, 1);
  command.addHeader("X-ESG-Nonce", serverNonce);
  command.addHeader("X-ESG-Mac", commandMac);
  int code = command.GET();
  bool ok = code == 200 && equal(command.header("X-ESG-Ack"), mac(secret, "ack:" + serverNonce + ":" + request + ":200"), 64);
  command.end();
#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h") && __has_include("esg_tls_secret_local.h")
  if (ok) acknowledgedPeerAddress = destination;
#endif
  return ok;
}
#endif

static bool sendRemote(const String &ip, const String &path, unsigned long timeoutMs = 1500) {
#if __has_include("esg_peer_table_secret_local.h") || __has_include("esg_peer_secret_local.h")
  return sendAuthenticated(ip, path, timeoutMs);
#else
  (void)ip; (void)path; (void)timeoutMs;
  return false;  // Never silently send an unauthenticated alarm.
#endif
}

// Sends the given path+query to every configured, non-empty buzzer slot.
static void broadcastToBuzzers(const Settings &settings, const String &pathAndQuery) {
  cancelPending();
  lastTargets = 0;
  lastAcknowledged = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (strlen(settings.buzzerIps[i]) > 0) {
      lastTargets++;
      if (sendRemote(settings.buzzerIps[i], pathAndQuery)) lastAcknowledged++;
      yield();
    }
  }
  Serial.printf("[ALARM] Peer acknowledgements: %d/%d (not proof of audible output)\n", lastAcknowledged, lastTargets);
}

// Extra "&sensorName=X&sensorId=Y" suffix so a buzzer that hasn't received
// an /announce yet (e.g. right after its own reboot) still knows WHICH
// sensor triggered it, immediately, without waiting for the next
// heartbeat/announce cycle.
static String esgUrlEncode(const String &value) {
  String out;
  const char hex[] = "0123456789ABCDEF";
  out.reserve(value.length() * 3);
  for (unsigned int i = 0; i < value.length(); ++i) {
    unsigned char c = (unsigned char)value[i];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}
static String identitySuffix(const Settings &settings) {
  String name = esgUrlEncode(String(settings.deviceName));
  String id = esgUrlEncode(String(settings.deviceId));
  return "&sensorName=" + name + "&sensorId=" + id;
}

void begin() {
  Serial.println(F("[ALARM] Multi-buzzer client ready (up to 5 units, set via dashboard Danger Zone)."));
}

// The ESP8266 HTTP/TLS exchange is still synchronous; dispatch at most
// one peer per loop, and never retry an alarm whose execution is uncertain.
static void queueDelivery(const Settings &settings, const String &path) {
  cancelPending();
  lastTargets = lastAcknowledged = 0;
  pendingPath = path;
  pendingSlot = 0;
  pendingSince = millis();
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) {
    pendingIps[i] = settings.buzzerIps[i];
    if (pendingIps[i].length()) ++lastTargets;
  }
  pending = lastTargets > 0;
}

void update(const Settings &settings, bool allowAutomaticDelivery) {
#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h") && __has_include("esg_tls_secret_local.h")
  receivePeerAddress();
#endif
  if (active && millis() - alarmStartMillis >= alarmDurationMs) active = false;
  if (!pending) return;
  if (!allowAutomaticDelivery || !settings.buzzerMasterEnabled || millis() - pendingSince >= 30000UL) {
    cancelPending();
    Serial.println(F("[ALARM] Pending delivery cancelled or expired; incomplete acknowledgements retained."));
    return;
  }
  while (pendingSlot < MAX_BUZZER_UNITS) {
    const int i = pendingSlot++;
    if (!pendingIps[i].length()) continue;
    // Never send to a changed target from an old configuration snapshot.
    if (pendingIps[i] == settings.buzzerIps[i] && sendRemote(pendingIps[i], pendingPath)) ++lastAcknowledged;
    break;
  }
  while (pendingSlot < MAX_BUZZER_UNITS && !pendingIps[pendingSlot].length()) ++pendingSlot;
  if (pendingSlot >= MAX_BUZZER_UNITS) {
    cancelPending();
    Serial.printf("[ALARM] Batch completed: %d/%d peer acknowledgements (not sound proof)\n", lastAcknowledged, lastTargets);
  }
}

static void triggerEvent(const Settings &settings, bool manualPanic) {
  if (!manualPanic && Notify::isTestMode() && reportableActive()) return;
  cancelPending();
  lastTargets = lastAcknowledged = 0;
  lastEvent = manualPanic ? "panic" : (Notify::isTestMode() ? "test" : "intrusion");
  if (strcmp(lastEvent, "test") != 0) ++reportCount;
  triggerCount++;
  lastTriggerMillis = millis();
  Serial.print(F("[ALARM] INTRUDER EVENT #"));
  Serial.println(triggerCount);

  // NOTE: settings.alarmEnabled ("Pause Telegram Alerts") is Telegram-only
  // now — the buzzer is NOT gated by it. Buzzer muting/pausing is the
  // buzzer unit's own responsibility (its own dashboard controls).
  if (!settings.buzzerMasterEnabled) {
    Serial.println(F("[ALARM] Buzzer hardware muted — event logged, buzzers not triggered."));
    return;
  }

  uint16_t durationSec = (settings.alarmDurationSec > 0) ? settings.alarmDurationSec : 5;
  alarmDurationMs = (unsigned long)durationSec * 1000UL;
  active = true;
  alarmStartMillis = millis();

  String path = "/trigger?duration=" + String(alarmDurationMs) +
                "&pattern=" + String(settings.shortTermBuzzerPattern) +
                identitySuffix(settings) + "&event=" + lastEvent;
  if (manualPanic) broadcastToBuzzers(settings, path);
  else {
    queueDelivery(settings, path);
    update(settings, true);
  }
  Serial.print(F("[ALARM] Trigger requested for "));
  Serial.print(durationSec);
  Serial.println(F("s."));
}

void trigger(const Settings &settings) { triggerEvent(settings, false); }
void triggerManualPanic(const Settings &settings) { triggerEvent(settings, true); }

void triggerSustained(const Settings &settings) {
  if (Notify::isTestMode() && reportableActive()) return;
  cancelPending();
  lastTargets = lastAcknowledged = 0;
  lastEvent = Notify::isTestMode() ? "test" : "intrusion";
  if (strcmp(lastEvent, "test") != 0) ++reportCount;
  Serial.println(F("[ALARM] SUSTAINED / STRONG ACTIVITY DETECTED."));

  if (!settings.buzzerMasterEnabled) {
    Serial.println(F("[ALARM] Buzzer hardware muted — sustained event logged, buzzers not triggered."));
    return;
  }

  uint16_t durationSec = (settings.longTermBuzzerDurationSec > 0) ? settings.longTermBuzzerDurationSec : 10;
  alarmDurationMs = (unsigned long)durationSec * 1000UL;
  active = true;
  alarmStartMillis = millis();

  queueDelivery(settings, "/pulse?duration=" + String(alarmDurationMs) +
                "&pattern=" + String(settings.longTermBuzzerPattern) +
                identitySuffix(settings) + "&event=" + lastEvent);
  update(settings, true);
  Serial.print(F("[ALARM] Pulse requested for "));
  Serial.print(durationSec);
  Serial.println(F("s."));
}

void testBuzzer(const Settings &settings) {
  if (pending || active) return;
  lastEvent = "test";
  lastTargets = lastAcknowledged = 0;
  if (!settings.buzzerMasterEnabled) {
    Serial.println(F("[ALARM] Buzzer hardware muted — test skipped."));
    return;
  }
  Serial.println(F("[ALARM] Sending test beep to all buzzers."));
  broadcastToBuzzers(settings, "/test?duration=" + String(TEST_BUZZER_DURATION_MS) + identitySuffix(settings));
}

void emergencyStop(const Settings &settings) {
  active = false;
  broadcastToBuzzers(settings, "/stop");
  Serial.println(deliveryComplete() ? "[ALARM] STOP acknowledged by all configured peers." : "[ALARM] STOP not fully acknowledged; check buzzers immediately.");
}

bool isActive() {
  return active;
}

uint32_t getTriggerCount() {
  return triggerCount;
}

unsigned long getLastTriggerMillis() {
  return lastTriggerMillis;
}

static String buildAnnouncePath(const Settings &settings) {
  String name = esgUrlEncode(String(settings.deviceName));
  String id = esgUrlEncode(String(settings.deviceId));
  String ownIp = WiFiManager::getIPAddress();
  return "/announce?name=" + name + "&id=" + id + "&ip=" + ownIp +
    "&shortPattern=" + String(settings.shortTermBuzzerPattern) +
    "&shortSec=" + String(settings.alarmDurationSec) +
    "&longPattern=" + String(settings.longTermBuzzerPattern) +
    "&longSec=" + String(settings.longTermBuzzerDurationSec) +
    "&thresholdSec=" + String(settings.sustainedThresholdSec);
}

// Call once right after WiFi connects — pushes this sensor's identity to
// every configured buzzer immediately, instead of waiting up to
// BUZZER_HEARTBEAT_INTERVAL_MS (60s) for the first automatic announce.
void announceNow(const Settings &settings) {
  (void)settings;
  lastHeartbeatMillis = millis() - BUZZER_HEARTBEAT_INTERVAL_MS;
  Serial.println(F("[ALARM] Identity announcement scheduled"));
}

void checkHeartbeat(Settings &settings) {
  if (pending) return;
  unsigned long now = millis();
  if (now - lastHeartbeatMillis < BUZZER_HEARTBEAT_INTERVAL_MS) return;
  lastHeartbeatMillis = now;

  // Round-robin: check only ONE buzzer slot per cycle (not all 5 in a
  // row). Worst case blocking is now bounded to a single timeout
  // (~2s) no matter how many buzzers are configured — previously all
  // configured buzzers were checked back-to-back, so 5 unreachable
  // buzzers could block the dashboard for up to ~10s. Each buzzer is
  // now re-checked roughly once every (MAX_BUZZER_UNITS × 60s) instead
  // of every 60s — an acceptable tradeoff for a reachability check.
  static int nextSlot = 0;
  String announcePath = buildAnnouncePath(settings);

  for (int attempts = 0; attempts < MAX_BUZZER_UNITS; attempts++) {
    int i = nextSlot;
    nextSlot = (nextSlot + 1) % MAX_BUZZER_UNITS;
    if (strlen(settings.buzzerIps[i]) == 0) continue; // skip empty slots, try next

    bool ok = sendRemote(settings.buzzerIps[i], announcePath);

    // One attempt per scheduled slot; no immediate blocking retries.

#if __has_include("esg_peer_table_secret_local.h") && __has_include("esg_peer_tls_secret_local.h") && __has_include("esg_tls_secret_local.h")
    // Change displayed/persisted IP only after authenticated TLS and command acknowledgement.
    if (ok && sizeof(ESG_PEERS)/sizeof(ESG_PEERS[0]) == 1 && acknowledgedPeerAddress.length() && acknowledgedPeerAddress != settings.buzzerIps[i]) {
      int configured = 0;
      for (int j=0; j<MAX_BUZZER_UNITS; ++j) if (strlen(settings.buzzerIps[j])) ++configured;
      if (configured == 1) {
        acknowledgedPeerAddress.toCharArray(settings.buzzerIps[i], sizeof(settings.buzzerIps[i]));
        strncpy(settings.buzzerDeviceIp, settings.buzzerIps[0], sizeof(settings.buzzerDeviceIp)-1);
        if (!Storage::save(settings)) Serial.println(F("[ALARM] Peer address persistence failed."));
      }
    }
#endif
    if (!ok && slotReachable[i]) {
      Notify::sendTextMessage("⚠️ Buzzer Unit Unreachable\n\nCould not reach buzzer at " +
                               String(settings.buzzerIps[i]) + ". Check its power/WiFi connection.");
    } else if (ok && !slotReachable[i]) {
      Notify::sendTextMessage("✅ Buzzer Unit Back Online\n\nConnection to " +
                               String(settings.buzzerIps[i]) + " restored.");
    }
    recordConnStateChange(i, ok);
    slotReachable[i] = ok;
    break; // Checked one real slot this cycle — done until next call.
  }
}

// True if AT LEAST ONE configured buzzer is currently reachable — used
// for a simple overall "connected" indicator on the dashboard.
bool isBuzzerReachable() {
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (slotReachable[i]) return true;
  }
  return false;
}

bool isBuzzerSlotReachable(int index) {
  if (index < 0 || index >= MAX_BUZZER_UNITS) return false;
  return slotReachable[index];
}

// 0 if not currently connected (or time not synced when it connected).
uint32_t getBuzzerConnectedSince(int index) {
  if (index < 0 || index >= MAX_BUZZER_UNITS) return 0;
  return currentConnectEpoch[index];
}

// n=0 → most recent past session, n=1 → the one before that.
// Returns {0,0} if that many sessions haven't happened yet.
void getBuzzerHistory(int index, int n, uint32_t &connectEpoch, uint32_t &disconnectEpoch) {
  connectEpoch = 0; disconnectEpoch = 0;
  if (index < 0 || index >= MAX_BUZZER_UNITS) return;
  if (n < 0 || n >= 2) return;
  int count = connHistCount[index];
  if (n >= count) return; // not enough history yet
  int idx = ((count - 1 - n) % 2 + 2) % 2;
  connectEpoch = connHistory[index][idx].connectEpoch;
  disconnectEpoch = connHistory[index][idx].disconnectEpoch;
}

void resetAll() {
  cancelPending();
  reportCount = 0;
  lastEvent = "unknown";
  lastTargets = lastAcknowledged = 0;
  active = false;
  alarmStartMillis = 0;
  alarmDurationMs = 0;
  triggerCount = 0;
  lastTriggerMillis = 0;
  lastHeartbeatMillis = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    slotReachable[i] = false; // unknown until the next authenticated heartbeat
    connHistCount[i] = 0;
    currentConnectEpoch[i] = 0;
    connHistory[i][0] = ConnEvent{0, 0};
    connHistory[i][1] = ConnEvent{0, 0};
  }
  Serial.println(F("[ALARM] All RAM-only counters/history cleared (factory reset)."));
}

} // namespace Alarm
