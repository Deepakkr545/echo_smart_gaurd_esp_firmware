/*
  alarm.cpp — controls up to MAX_BUZZER_UNITS remote buzzer ESP8266
  devices over WiFi (HTTP). Every trigger/test/stop/pulse command is
  sent to ALL configured, non-empty buzzer IP slots (settings.buzzerIps).
*/

#include "alarm.h"
#include "esg_alarm_policy.h"
#include "esg_part13_direct.h"
#include "esg_part14_auto.h"
#include "config.h"
#include "notify.h"
#include "wifi.h"
#include "esg_connectivity.h"
#include "esg_part06_web_policy.h"
#include <ESP8266WiFi.h>
#include <ESP8266HTTPClient.h>
#if 1 && 1
#include <WiFiUdp.h>
#endif
#if 1
#include <WiFiClientSecureBearSSL.h>
#include "esg_identity_store.h"
#endif
#include <time.h>
#if 1 || 0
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
static bool pendingManual=false, pendingStop=false;
static unsigned pendingAttempts=0;
static uint32_t lastAttemptAt=0;
static bool attemptedSlot=false;
static bool directSlotWaiting=false;
static uint32_t directSlotSince=0;
static uint32_t slotAckAt[MAX_BUZZER_UNITS]={};
static String slotAckIp[MAX_BUZZER_UNITS];
static bool pending = false;
static bool sustainedDeferred=false;
static uint32_t sustainedRequestedAt=0;
static unsigned long pendingSince = 0;
bool deliveryPending() { return pending; }
const char *eventKind() { return lastEvent; }
bool reportableActive() { return active && (strcmp(lastEvent, "intrusion") == 0 || strcmp(lastEvent, "panic") == 0); }
uint32_t reportedAlarmCount() { return reportCount; }
static void cancelPending() {
  pending = false; pendingManual=false; pendingStop=false; pendingAttempts=0; attemptedSlot=false; directSlotWaiting=false;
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

// Fresh, key-bound address hints only. A hint never authorizes an alarm.
#if 1 && 1 && 1
static WiFiUDP peerDiscovery;
static bool peerDiscoveryStarted = false;
static IPAddress peerNetworkIp, peerNetworkMask;
static bool peerBindAttempted=false, peerRound=false;
static uint32_t peerBindAt=0, peerRoundAt=0;
static String peerRoundNonce;
struct EsgAddressHint { IPAddress address; uint32_t learned=0; bool valid=false, accepted=false; };
static EsgAddressHint peerHints[MAX_BUZZER_UNITS];
static size_t esgPeerCount(){return EsgRuntime::peerCount();}
static void resetPeerDiscovery() {
  if (peerDiscoveryStarted) peerDiscovery.stop();
  peerDiscoveryStarted=false; peerBindAttempted=false; peerRound=false; peerRoundNonce="";
  for (auto &hint:peerHints) hint=EsgAddressHint();
}
static void receivePeerAddress() {
  if ((Esg13Direct::enabled() || Esg14::active()) || !EsgConnectivity::hasLease()) { resetPeerDiscovery(); return; }
  const IPAddress own=WiFi.localIP(), mask=WiFi.subnetMask();
  if (own!=peerNetworkIp || mask!=peerNetworkMask) {
    resetPeerDiscovery(); peerNetworkIp=own; peerNetworkMask=mask;
  }
  const uint32_t now=millis();
  if (!peerDiscoveryStarted) {
    if (peerBindAttempted && Esg07::elapsed(now,peerBindAt)<3000UL) return;
    peerBindAttempted=true; peerBindAt=now;
    peerDiscoveryStarted=peerDiscovery.begin(42173)!=0;
  }
  if (!peerDiscoveryStarted) return;
  // At most one packet per loop. Reject truncation, foreign subnet and malformed data.
  const int size=peerDiscovery.parsePacket();
  if (size>0) {
    char buffer[160];
    if (size>=(int)sizeof(buffer)) { while (peerDiscovery.available()) peerDiscovery.read(); return; }
    const int count=peerDiscovery.read(reinterpret_cast<uint8_t*>(buffer),size);
    const IPAddress source=peerDiscovery.remoteIP();
    if (count==size && peerDiscovery.remotePort()==42172 &&
        Esg07::onLink(static_cast<uint32_t>(source),static_cast<uint32_t>(own),static_cast<uint32_t>(mask)) &&
        peerRound && Esg07::elapsed(now,peerRoundAt)<4500UL) {
      buffer[count]=0;
      const String packet(buffer);
      const String message=String("esg-peer-found-v2:")+peerRoundNonce+":"+own.toString()+":"+source.toString();
      int match=-1;
      if (packet.length()==message.length()+65 && packet.startsWith(message+"|")) {
        const String proof=packet.substring(message.length()+1);
        for (size_t i=0;i<esgPeerCount();++i) {
          if (!EsgPeer::equal(proof,EsgPeer::mac(EsgRuntime::peer(i)->key,message),64)) continue;
          if (match>=0) { match=-2; break; } // ambiguous duplicate provisioned key
          match=static_cast<int>(i);
        }
      }
      if (match>=0 && Esg07::replyWindow(peerRound,peerHints[match].accepted,now,peerRoundAt)) {
        bool conflict=false;
        for (size_t i=0;i<esgPeerCount();++i) {
          if (i!=static_cast<size_t>(match) && Esg07::cacheFresh(peerHints[i].valid,now,peerHints[i].learned) && peerHints[i].address==source) {
            peerHints[i].valid=false; conflict=true;
          }
        }
        peerHints[match].accepted=true;
        peerHints[match].valid=!conflict;
        peerHints[match].address=source; peerHints[match].learned=now;
      }
    }
  }
  // Jitter by chip ID; bounded traffic. No flash writes, no TLS in discovery.
  if (peerRound && Esg07::elapsed(now,peerRoundAt)<6000UL+(ESP.getChipId()%1000UL)) return;
  if (ESP.getFreeHeap()<12000UL || ESP.getMaxFreeBlockSize()<6000UL) return;
  const uint32_t addr=static_cast<uint32_t>(own), netmask=static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask==0xffffffffUL) return;
  peerRoundNonce=EsgPeer::nonce();
  if (!EsgPeer::isHex(peerRoundNonce,32)) return;
  peerRound=true; peerRoundAt=now;
  const IPAddress broadcast(addr|~netmask);
  const String query=String("esg-peer-find-v2:")+peerRoundNonce+":"+own.toString();
  for (size_t i=0;i<esgPeerCount();++i) {
    peerHints[i].accepted=false;
    const String proof=EsgPeer::mac(EsgRuntime::peer(i)->key,query);
    if (!EsgPeer::isHex(proof,64)) continue;
    const String packet=query+"|"+proof;
    if (peerDiscovery.beginPacket(broadcast,42172)) {
      peerDiscovery.write(reinterpret_cast<const uint8_t*>(packet.c_str()),packet.length());
      peerDiscovery.endPacket();
    }
  }
}
#endif

String peerLabelForAddress(const String &value){
  if(EsgRuntime::peerByLabel(value))return value;
  // Never use stale hints, another interface, or direct-AP addresses as an identity binding.
  if(Esg14::active()||Esg13Direct::enabled()||!EsgConnectivity::hasLease()||WiFi.localIP()!=peerNetworkIp||WiFi.subnetMask()!=peerNetworkMask)return String();
  for(size_t i=0;i<EsgRuntime::peerCount();++i)if(Esg07::cacheFresh(peerHints[i].valid,millis(),peerHints[i].learned)&&value==peerHints[i].address.toString())return String(EsgRuntime::peer(i)->label);
  return String();
}
String peerDisplayAddress(const String &value){
  const String label=peerLabelForAddress(value);
  if(!label.length()||Esg14::active()||Esg13Direct::enabled()||!EsgConnectivity::hasLease()||WiFi.localIP()!=peerNetworkIp||WiFi.subnetMask()!=peerNetworkMask)return value;
  for(size_t i=0;i<EsgRuntime::peerCount();++i)if(label==EsgRuntime::peer(i)->label&&Esg07::cacheFresh(peerHints[i].valid,millis(),peerHints[i].learned))return peerHints[i].address.toString();
  return label;
}

#if 1 || 0
static bool sendAuthenticated(const String &ip, const String &path, unsigned long timeoutMs, uint32_t started, uint32_t budget, bool *commandAttempted) {
  using namespace EsgPeer;
  // Each target has an independent wired-provisioned key.
  // Never downgrade to legacy if the secure peer is missing or rejects a request.
  String credentialLabel;
  String destination;
#if 1 && 1 && 1
#endif
#if 1 && 1 && 1
  receivePeerAddress();
  credentialLabel=peerLabelForAddress(ip);
  if(!credentialLabel.length())return false;
  for (size_t i=0;i<esgPeerCount();++i) {
    if (credentialLabel==EsgRuntime::peer(i)->label &&
        (Esg07::cacheFresh(peerHints[i].valid,millis(),peerHints[i].learned) ||
         (peerHints[i].valid && Esg07::elapsed(millis(),peerHints[i].learned)<300000UL))) {
      destination=peerHints[i].address.toString(); break;
    }
  }
#endif
  const uint8_t *secret = keyFor(credentialLabel);
  if (!secret || !EsgConnectivity::hasLease() || Esg14::probing()) return false;
  if((Esg13Direct::enabled() || Esg14::active())) {
#if 1 && 1
    if(Esg13Direct::enabled() && !Esg13::directPair(EsgRuntime::peerCount(),EsgRuntime::peerCount()))return false;
    if(!Esg13Direct::linked(secret))return false;
    destination=WiFi.gatewayIP().toString();
#else
    return false;
#endif
  }
  if(!destination.length())return false; // never send to a logical label or unauthenticated address
  if(budget && !Esg13::remaining(millis(),started,budget))return false;

  String request = canonical(path);
  if (!request.length() || request.length() > 768) return false;
  String clientNonce = nonce();
  if (!isHex(clientNonce, 32)) return false;
  String proof = mac(secret, "challenge:" + clientNonce);
  if (!isHex(proof, 64)) return false;
#if 1
#if 1
  const auto *provisioned=EsgRuntime::peerByLabel(credentialLabel);
  if(!provisioned||!provisioned->tlsKey)return false;
  size_t peerIndex=0;
  for(;peerIndex<EsgRuntime::peerCount();++peerIndex)if(EsgRuntime::peer(peerIndex)==provisioned)break;
  if(peerIndex>=MAX_BUZZER_UNITS)return false;
  static uint32_t peerCooldownUntil[MAX_BUZZER_UNITS] = {};
  if (request.startsWith("/announce") && peerCooldownUntil[peerIndex] &&
      static_cast<int32_t>(millis() - peerCooldownUntil[peerIndex]) < 0) {
    return false;
  }
  if (ESP.getFreeHeap() < 9000 || ESP.getMaxFreeBlockSize() < 5000) {
    Serial.println(F("[ALARM] Peer TLS deferred: insufficient heap; no acknowledgement")); return false;
  }
  // One session per immutable provisioned key-table entry; never shared across peers.
  static BearSSL::Session peerSessions[MAX_BUZZER_UNITS];
  BearSSL::WiFiClientSecure challengeClient;
  challengeClient.setSession(&peerSessions[peerIndex]);
  // WiFiClientSecure::setBufferSizes adds 325/85 internally for TLS record framing.
  challengeClient.setBufferSizes(4096, 1024);
  if (!challengeClient.setSSLVersion(BR_TLS12,BR_TLS12)) return false;
  challengeClient.setKnownKey(provisioned->tlsKey);
  challengeClient.setTimeout(timeoutMs);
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
  HTTPClient http;
  http.setReuse(true);
  http.setTimeout(timeoutMs);
  if (!http.begin(challengeClient, root + "/peer/challenge?client=" + clientNonce + "&proof=" + proof)) return false;
  int status = http.GET();
  String response;
  if (status == 200 && http.getSize() == 97) response = http.getString();
  http.end();
  if (status <= 0) { challengeClient.stop(); peerCooldownUntil[peerIndex] = millis() + 8000UL; }
  if (response.length() != 97 || response[32] != '|') { challengeClient.stop(); return false; }
  String serverNonce = response.substring(0, 32);
  if (!isHex(serverNonce, 32) || !equal(response.substring(33), mac(secret, "server:" + clientNonce + ":" + serverNonce), 64)) {
    challengeClient.stop();
    return false;
  }
  if(budget && !Esg13::remaining(millis(),started,budget)) { challengeClient.stop(); return false; }
  String commandMac = mac(secret, "request:" + serverNonce + ":" + request);
  if (!isHex(commandMac, 64)) { challengeClient.stop(); return false; }
  if (!http.begin(challengeClient, root + path)) { challengeClient.stop(); return false; }
  if(budget && !Esg13::remaining(millis(),started,budget)){http.end();challengeClient.stop();return false;}
  const char *headers[] = {"X-ESG-Ack"};
  http.collectHeaders(headers, 1);
  http.addHeader("X-ESG-Nonce", serverNonce);
  http.addHeader("X-ESG-Mac", commandMac);
  if(commandAttempted) *commandAttempted=true;
  int code = http.GET();
  bool ok = code == 200 && equal(http.header("X-ESG-Ack"), mac(secret, "ack:" + serverNonce + ":" + request + ":200"), 64);
  if (ok) { peerCooldownUntil[peerIndex] = 0; }
  else if (code <= 0) { peerCooldownUntil[peerIndex] = millis() + 8000UL; }
  http.end();
  challengeClient.stop();
#if 1 && 1 && 1
#endif
  return ok;
}
#endif

static bool sendRemote(const String &ip, const String &path, unsigned long timeoutMs = 1000, uint32_t started=0,uint32_t budget=0,bool *commandAttempted=nullptr) {
  yield();
  if(commandAttempted) *commandAttempted=false;
#if 1 || 0
  return sendAuthenticated(ip, path, timeoutMs,started,budget,commandAttempted);
#else
  (void)ip; (void)path; (void)timeoutMs;
  return false;  // Never silently send an unauthenticated alarm.
#endif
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
static void queueDelivery(const Settings &settings, const String &path, bool manual=false, bool stop=false) {
  cancelPending();
  lastTargets = lastAcknowledged = 0;
  pendingPath = path; pendingManual=manual; pendingStop=stop;
  pendingSlot = 0;
  pendingSince = millis();
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) {
    pendingIps[i] = settings.buzzerIps[i];
    if (pendingIps[i].length()) ++lastTargets;
  }
  pending = lastTargets > 0 && (!Esg13Direct::enabled() || lastTargets==1);
  if(Esg13Direct::enabled() && lastTargets!=1)Serial.println(F("[DIRECT BENCH] Exactly one configured target required; delivery rejected"));
}

void update(const Settings &settings, bool allowAutomaticDelivery) {
#if 1 && 1 && 1
  receivePeerAddress();
#endif
  for (int i=0;i<MAX_BUZZER_UNITS;++i) {
    if(!EsgConnectivity::hasLease() || slotAckIp[i]!=settings.buzzerIps[i] ||
       !Esg15::fresh(slotReachable[i],millis(),slotAckAt[i],BUZZER_HEARTBEAT_INTERVAL_MS*(MAX_BUZZER_UNITS+1UL))) {
      if(slotReachable[i]) recordConnStateChange(i,false);
      slotReachable[i]=false;
    }
  }
  if (active && millis() - alarmStartMillis >= alarmDurationMs) {
    active = false;
    Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  }
  if (!allowAutomaticDelivery || !settings.buzzerMasterEnabled ||
      (sustainedDeferred && uint32_t(millis()-sustainedRequestedAt)>=30000UL)) sustainedDeferred=false;
  if (!pending) {
    if (sustainedDeferred) { sustainedDeferred=false; triggerSustained(settings); }
    return;
  }
  if ((!pendingStop && ((!pendingManual && !allowAutomaticDelivery) || !settings.buzzerMasterEnabled)) || millis() - pendingSince >= 30000UL) {
    cancelPending();
    Serial.println(F("[ALARM] Pending delivery cancelled or expired; incomplete acknowledgements retained."));
    return;
  }
  if(Esg14::probing() || (!Esg14::active() && !EsgConnectivity::hasLease()))return;
  while (pendingSlot < MAX_BUZZER_UNITS) {
    const int i = pendingSlot;
    if (!pendingIps[i].length() || pendingIps[i]!=settings.buzzerIps[i]) {
      ++pendingSlot; pendingAttempts=0; attemptedSlot=false; directSlotWaiting=false; continue;
    }
    if(Esg14::active()){
      if(!directSlotWaiting){directSlotWaiting=true;directSlotSince=millis();}
      if(!WiFiManager::selectDirectPeer(pendingIps[i])){
        if(uint32_t(millis()-directSlotSince)<5000UL)return;
        recordConnStateChange(i,false);slotReachable[i]=false;
        Serial.println(F("[HANDOVER] Peer association deadline exceeded; continue to next target"));
        ++pendingSlot;pendingAttempts=0;attemptedSlot=false;directSlotWaiting=false;continue;
      }
    }
    if(attemptedSlot && uint32_t(millis()-lastAttemptAt)<1000UL)return;
    attemptedSlot=true; lastAttemptAt=millis(); ++pendingAttempts;
    bool commandAttempted=false;
    const bool ok=sendRemote(pendingIps[i],pendingPath,1500,pendingSince,30000UL,&commandAttempted);
    if(ok) {
      ++lastAcknowledged; recordConnStateChange(i,true); slotReachable[i]=true; slotAckAt[i]=millis(); slotAckIp[i]=pendingIps[i];
    } else if(Esg15::retryable(commandAttempted,pendingAttempts,millis(),pendingSince)) {
      Serial.println(F("[ALARM] Pre-command failure; bounded retry queued")); return;
    }
    if(!ok) {recordConnStateChange(i,false); slotReachable[i]=false; Serial.println(F("[ALARM] Peer unconfirmed; no blind retransmit after possible execution"));}
    ++pendingSlot; pendingAttempts=0; attemptedSlot=false; directSlotWaiting=false;
    break;
  }
  while (pendingSlot < MAX_BUZZER_UNITS && !pendingIps[pendingSlot].length()) ++pendingSlot;
  if (pendingSlot >= MAX_BUZZER_UNITS) {
    cancelPending();
    Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
    Serial.printf("[ALARM] Batch completed: %d/%d peer acknowledgements (not sound proof)\n", lastAcknowledged, lastTargets);
  }
}

static void triggerEvent(const Settings &settings, bool manualPanic) {
  if (!manualPanic && Notify::isTestMode() && reportableActive()) return;
  // Preserve unfinished delivery. Normal events coalesce; STOP is never replaced by an automatic alarm.
  if(pending && (pendingStop || !manualPanic || pendingManual)) {
    Serial.println(F("[ALARM] Existing delivery retained; overlapping trigger coalesced")); return;
  }
  sustainedDeferred=false;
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
  queueDelivery(settings, path, manualPanic);
  Serial.print(F("[ALARM] Trigger requested for "));
  Serial.print(durationSec);
  Serial.println(F("s."));
}

void trigger(const Settings &settings) { triggerEvent(settings, false); }
void triggerManualPanic(const Settings &settings) { triggerEvent(settings, true); }

void triggerSustained(const Settings &settings) {
  if (Notify::isTestMode() && reportableActive()) return;
  if (pendingStop) return;
  if (pending) {
    if (!sustainedDeferred) { sustainedDeferred=true; sustainedRequestedAt=millis(); }
    return;
  }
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
  queueDelivery(settings, "/test?duration=" + String(TEST_BUZZER_DURATION_MS) + identitySuffix(settings),true);
}

void emergencyStop(const Settings &settings) {
  sustainedDeferred=false;
  active = false;
  queueDelivery(settings, "/stop", true, true);
  Serial.println(F("[ALARM] STOP queued with priority; acknowledgement pending, check buzzers immediately."));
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
  if(Esg13Direct::enabled()){int count=0;for(int j=0;j<MAX_BUZZER_UNITS;++j)if(strlen(settings.buzzerIps[j]))++count;if(count!=1)return;}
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

    if(Esg14::active()){
      // Do not retune for optional heartbeat; only test the currently associated peer.
#if 1 && 1
      const uint8_t *key=EsgPeer::keyFor(peerLabelForAddress(settings.buzzerIps[i]));
      if(!key || !Esg13Direct::linked(key))continue;
#else
      continue;
#endif
    }
    bool ok = sendRemote(settings.buzzerIps[i], announcePath);

    // One attempt per scheduled slot; no immediate blocking retries.

#if 1 && 1 && 1
    if (!(Esg13Direct::enabled() || Esg14::active()) && ok) {
      const String label=peerLabelForAddress(settings.buzzerIps[i]);
      if(label.length() && label!=settings.buzzerIps[i]) {
        bool duplicate=false;for(int j=0;j<MAX_BUZZER_UNITS;++j)if(j!=i&&label==peerLabelForAddress(settings.buzzerIps[j]))duplicate=true;
        if(!duplicate){
          char before[16],legacy[16];memcpy(before,settings.buzzerIps[i],sizeof(before));memcpy(legacy,settings.buzzerDeviceIp,sizeof(legacy));
          label.toCharArray(settings.buzzerIps[i],sizeof(settings.buzzerIps[i]));strncpy(settings.buzzerDeviceIp,settings.buzzerIps[0],sizeof(settings.buzzerDeviceIp)-1);
          if(!Storage::save(settings)){memcpy(settings.buzzerIps[i],before,sizeof(before));memcpy(settings.buzzerDeviceIp,legacy,sizeof(legacy));Serial.println(F("[ALARM] Peer label migration not committed"));}
        }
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
    if(ok){slotAckAt[i]=millis();slotAckIp[i]=settings.buzzerIps[i];}
    break; // Checked one real slot this cycle — done until next call.
  }
}

// True if AT LEAST ONE configured buzzer is currently reachable — used
// for a simple overall "connected" indicator on the dashboard.
bool isBuzzerReachable() {
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (Esg15::fresh(slotReachable[i],millis(),slotAckAt[i],BUZZER_HEARTBEAT_INTERVAL_MS*(MAX_BUZZER_UNITS+1UL))) return true;
  }
  return false;
}

bool isBuzzerSlotReachable(int index) {
  if (index < 0 || index >= MAX_BUZZER_UNITS) return false;
  return Esg15::fresh(slotReachable[index],millis(),slotAckAt[index],BUZZER_HEARTBEAT_INTERVAL_MS*(MAX_BUZZER_UNITS+1UL));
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
  sustainedDeferred=false;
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
