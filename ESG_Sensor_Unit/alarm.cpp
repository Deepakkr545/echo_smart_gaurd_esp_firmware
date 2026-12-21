#include "alarm.h"
#include "alarm_policy.h"
#include "config.h"
#include "esg_identity_store.h"
#include "esg_oscore.h"
#include "mode_sync.h"
#include "esg_peer_protocol.h"
#include "event_log.h"
#include "network_recovery.h"
#include "notify.h"
#include "state.h"
#include "web_security.h"
#include "wifi.h"
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
#if ESG_LEGACY_PEER_HTTPS
#include <ESP8266HTTPClient.h>
#include <WiFiClientSecureBearSSL.h>
#endif
#include <memory>
#include <new>
#include <time.h>

namespace Alarm {
using EsgDeliveryPolicy::Decision;
using EsgDeliveryPolicy::Kind;

// ---- Finding linked Buzzers on the LAN ---------------------------------------
// An address is accepted only with a proof made with that Buzzer's pair key.
// It is a hint about where to connect, never permission to do anything.
static WiFiUDP peerDiscovery;
static bool peerDiscoveryStarted = false;
static IPAddress peerNetworkIp, peerNetworkMask;
static bool peerBindAttempted=false, peerRound=false;
static uint32_t peerBindAt=0, peerRoundAt=0;
static String peerRoundNonce;
struct EsgAddressHint { IPAddress address; uint32_t learned=0; bool valid=false, accepted=false; };
static EsgAddressHint peerHints[MAX_BUZZER_UNITS];
static void resetPeerDiscovery() {
  if (peerDiscoveryStarted) peerDiscovery.stop();
  peerDiscoveryStarted=false; peerBindAttempted=false; peerRound=false; peerRoundNonce="";
  for (auto &hint:peerHints) hint=EsgAddressHint();
}
static void receivePeerAddress() {
  if (EsgDirect::active() || !EsgConnectivity::hasLease()) { resetPeerDiscovery(); return; }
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
      const String message=String(F("esg-peer-found-v2:"))+peerRoundNonce+":"+own.toString()+":"+source.toString();
      int match=-1;
      if (packet.length()==message.length()+65 && packet.startsWith(message+"|")) {
        const String proof=packet.substring(message.length()+1);
        for (size_t i=0;i<EsgRuntime::peerCount();++i) {
          if (!EsgPeer::equal(proof,EsgPeer::macFor(int(i),message),64)) continue;
          if (match>=0) { match=-2; break; } // ambiguous duplicate provisioned key
          match=static_cast<int>(i);
        }
      }
      if (match>=0 && Esg07::replyWindow(peerRound,peerHints[match].accepted,now,peerRoundAt)) {
        bool conflict=false;
        for (size_t i=0;i<EsgRuntime::peerCount();++i) {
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
  const String query=String(F("esg-peer-find-v2:"))+peerRoundNonce+":"+own.toString();
  for (size_t i=0;i<EsgRuntime::peerCount();++i) {
    peerHints[i].accepted=false;
    const String proof=EsgPeer::macFor(int(i),query);
    if (!EsgPeer::isHex(proof,64)) continue;
    const String packet=query+"|"+proof;
    if (peerDiscovery.beginPacket(broadcast,42172)) {
      peerDiscovery.write(reinterpret_cast<const uint8_t*>(packet.c_str()),packet.length());
      peerDiscovery.endPacket();
    }
  }
}

static bool hintsUsable() {
  return !EsgDirect::active() && EsgConnectivity::hasLease() &&
      WiFi.localIP() == peerNetworkIp && WiFi.subnetMask() == peerNetworkMask;
}
static int peerIndex(const String &label) {
  for (size_t i = 0; i < EsgRuntime::peerCount(); ++i) if (label == EsgRuntime::peer(i)->label) return int(i);
  return -1;
}
String peerLabelForAddress(const String &value) {
  if (peerIndex(value) >= 0) return value;
  if (hintsUsable()) for (size_t i = 0; i < EsgRuntime::peerCount(); ++i)
    if (Esg07::cacheFresh(peerHints[i].valid, millis(), peerHints[i].learned) && value == peerHints[i].address.toString())
      return String(EsgRuntime::peer(i)->label);
  return String();
}
String peerDisplayAddress(const String &value) {
  const int i = peerIndex(peerLabelForAddress(value));
  if (i >= 0 && hintsUsable() && Esg07::cacheFresh(peerHints[i].valid, millis(), peerHints[i].learned))
    return peerHints[i].address.toString();
  return value;
}

// ---- One authenticated exchange with a Buzzer --------------------------------
enum class Reply : uint8_t { NoAnswer, Ok, Busy, Paused, Stopped, Refused }; // Busy: a test during an alarm
static BuzzerState lastPeerState = BuzzerState::Unknown; // from the last Ok reply
static EsgMode::Stamp lastPeerStamp; // mode stamp in the last reply, if it had one
static bool havePeerStamp = false;

static String urlEncode(const String &value) {
  static const char hex[] = "0123456789ABCDEF";
  String out; out.reserve(value.length() * 3);
  for (unsigned i = 0; i < value.length(); ++i) {
    const unsigned char c = static_cast<unsigned char>(value[i]);
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += char(c);
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}

// Waits for the answer and repeats the same packet while it is missing. The
// Buzzer carries a repeated packet out only once.
static Reply sendPacket(int index, const IPAddress &destination, const String &path, uint32_t timeoutMs, bool check) {
  static std::unique_ptr<EsgOscore::Client> clients[MAX_BUZZER_UNITS]; // only for linked Buzzers
  static uint8_t context[EsgOscore::ContextSize]; // random for each start; the radio is on by now
  static bool haveContext = false;
  if (!haveContext) { ESP.random(context, sizeof(context)); haveContext = true; }
  if (!clients[index]) {
    clients[index].reset(new (std::nothrow) EsgOscore::Client());
    if (!clients[index]) return Reply::NoAnswer;
    clients[index]->begin(EsgRuntime::peer(index)->key, context);
  }
  EsgOscore::Client &client = *clients[index];

  const int question = path.indexOf('?');
  const String name = path.substring(1, question < 0 ? path.length() : question);
  const String query = question < 0 ? String() : path.substring(question + 1);
  uint8_t packet[EsgOscore::MaxPacket];
  size_t size = client.build(name.c_str(), query.c_str(), nullptr, packet, sizeof(packet));
  WiFiUDP link;
  if (!size || !link.begin(42176)) return Reply::NoAnswer;

  const uint32_t started = millis();
  uint32_t sentAt = started, gap = 0; // gap 0: send now
  uint8_t challenges = 0, code = 0;
  char text[32]; // state, "+r"/"+n", "|" and a mode stamp
  havePeerStamp = false;
  bool answered = false;
  while (!answered && uint32_t(millis() - started) < timeoutMs) {
    if (check && device.movementWaiting()) break; // an alarm may be next
    if (!gap || uint32_t(millis() - sentAt) >= gap) {
      if (link.beginPacket(destination, EsgOscore::Port)) { link.write(packet, size); link.endPacket(); }
      sentAt = millis();
      gap = !gap ? 60 : gap < 800 ? gap * 2 : gap;
    }
    delay(1);
    const int received = link.parsePacket();
    if (received <= 0) continue;
    uint8_t reply[EsgOscore::MaxReply], echo[EsgOscore::EchoSize];
    if (received > int(sizeof(reply)) || link.remoteIP() != destination || link.remotePort() != EsgOscore::Port) {
      while (link.available()) link.read();
      continue;
    }
    if (link.read(reply, received) != received) continue;
    switch (client.receive(reply, size_t(received), echo, code, text, sizeof(text))) {
      case EsgOscore::Client::Result::Done: answered = true; break;
      case EsgOscore::Client::Result::Resend:
        // The Buzzer asks for proof that this command is new.
        if (++challenges > 3) break;
        size = client.build(name.c_str(), query.c_str(), echo, packet, sizeof(packet));
        if (!size) { link.stop(); return Reply::NoAnswer; }
        gap = 0;
        break;
      default: break;
    }
  }
  link.stop();
  if (!answered) return Reply::NoAnswer;
  if (code == EsgOscore::Changed) {
    // Since 1.6.1 a Buzzer adds its mode stamp: "online|a64f1c2d0b7e3".
    if (char *bar = strchr(text, '|')) {
      havePeerStamp = EsgMode::decode(bar + 1, strlen(bar + 1), lastPeerStamp);
      *bar = 0;
    }
    if (char *router = strchr(text, '+')) {
      if (EsgDirect::active()) WiFiManager::notePeerRouter(router[1] == 'r');
      *router = 0;
    }
    lastPeerState = !strcmp(text, "paused") ? BuzzerState::Paused : !strcmp(text, "stopped") ? BuzzerState::Stopped : BuzzerState::Online;
    return Reply::Ok;
  }
  if (code != EsgOscore::Conflict) return Reply::Refused;
  return !strcmp(text, "stopped") ? Reply::Stopped : !strcmp(text, "paused") ? Reply::Paused : Reply::Busy;
}

#if ESG_LEGACY_PEER_HTTPS
// The same command for a Buzzer up to firmware 1.4.0.
static Reply sendHttps(int index, const IPAddress &destination, const String &path, uint32_t timeoutMs) {
  const String request = EsgPeer::canonical(path), clientNonce = EsgPeer::nonce();
  const String proof = EsgPeer::macFor(index, "challenge:" + clientNonce);
  if (!request.length() || request.length() > 768 || !EsgPeer::isHex(proof, 64)) return Reply::NoAnswer;
  if (ESP.getFreeHeap() < 9000 || ESP.getMaxFreeBlockSize() < 6500) {
    Serial.println(F("[ALARM] Waiting for free memory")); return Reply::NoAnswer;
  }

  const auto key = EsgRuntime::peerPublicKey(size_t(index));
  if (!key) return Reply::NoAnswer;
  BearSSL::WiFiClientSecure client;
  client.setBufferSizes(2048, 1024); // a Buzzer sends records of at most 1 KB
  if (!client.setSSLVersion(BR_TLS12, BR_TLS12)) return Reply::NoAnswer;
  client.setKnownKey(key.get());
  client.setTimeout(timeoutMs);
  HTTPClient http;
  http.setReuse(true);
  http.setTimeout(timeoutMs);
  const String root = "https://" + destination.toString();

  if (!http.begin(client, root + "/peer/challenge?client=" + clientNonce + "&proof=" + proof)) return Reply::NoAnswer;
  String response;
  if (http.GET() == 200 && http.getSize() == 97) response = http.getString();
  http.end();
  const String serverNonce = response.substring(0, 32);
  if (response.length() != 97 || response[32] != '|' || !EsgPeer::isHex(serverNonce, 32) ||
      !EsgPeer::equal(response.substring(33), EsgPeer::macFor(index, "server:" + clientNonce + ":" + serverNonce), 64)) {
    client.stop(); return Reply::NoAnswer;
  }
  if (!http.begin(client, root + path)) { client.stop(); return Reply::NoAnswer; }
  const char *wanted[] = {"X-ESG-Ack", "X-ESG-State"};
  http.collectHeaders(wanted, 2);
  http.addHeader("X-ESG-Nonce", serverNonce);
  http.addHeader("X-ESG-Mac", EsgPeer::macFor(index, "request:" + serverNonce + ":" + request));
  const int code = http.GET();
  const bool confirmed = code == 200 && EsgPeer::equal(http.header("X-ESG-Ack"),
      EsgPeer::macFor(index, "ack:" + serverNonce + ":" + request + ":200"), 64);
  const String state = http.header("X-ESG-State");
  http.end();
  client.stop();
  if (confirmed) {
    lastPeerState = state == "paused" ? BuzzerState::Paused : state == "stopped" ? BuzzerState::Stopped : BuzzerState::Online;
    return Reply::Ok;
  }
  // The connection is pinned to this Buzzer, so its refusal can be believed.
  return code == 423 ? Reply::Stopped : code == 409 ? Reply::Paused : code > 0 ? Reply::Refused : Reply::NoAnswer;
}
#endif

static Link links[MAX_BUZZER_UNITS]; // how each linked Buzzer answered last
Link linkOf(const String &label) { const int i = peerIndex(label); return i < 0 || i >= MAX_BUZZER_UNITS ? Link::Unknown : links[i]; }

// check: the regular check, which also finds out that an old Buzzer was updated.
// first: the first try of an alarm. It is short, so one Buzzer that is switched
// off cannot hold up the others.
static Reply sendRemote(const String &target, const String &path, uint32_t timeoutMs, bool check, bool first = false) {
  receivePeerAddress();
  const int index = peerIndex(peerLabelForAddress(target));
  if (index < 0 || index >= MAX_BUZZER_UNITS) return Reply::NoAnswer;
  if (!EsgConnectivity::hasLease() || EsgDirect::probing()) return Reply::NoAnswer;
  IPAddress destination;
  if (EsgDirect::active()) {
    if (!EsgDirect::linked(EsgRuntime::peer(index)->key)) return Reply::NoAnswer;
    destination = WiFi.gatewayIP();
  } else {
    // An address that answered in the last five minutes is still worth trying:
    // no other device has the pair key.
    const auto &hint = peerHints[index];
    if (!hint.valid || Esg07::elapsed(millis(), hint.learned) >= 300000UL) return Reply::NoAnswer;
    destination = hint.address;
  }
#if ESG_LEGACY_PEER_HTTPS
  // A Buzzer that has answered a packet since the start never needs HTTPS.
  // Sending both ways is safe: the event ID makes it sound only once.
  const bool oldFirst = links[index] == Link::Https && !check;
  if (oldFirst) { const Reply r = sendHttps(index, destination, path, 3000UL); if (r != Reply::NoAnswer) return r; }
  const uint32_t limit = links[index] == Link::Packet ? timeoutMs : links[index] == Link::Https ? 500UL : 1000UL;
  const uint32_t wait = limit < timeoutMs ? limit : timeoutMs;
#else
  (void)first;
  const uint32_t wait = timeoutMs;
#endif
  Reply r = sendPacket(index, destination, path, wait, check);
  if (r != Reply::NoAnswer) { links[index] = Link::Packet; return r; }
#if ESG_LEGACY_PEER_HTTPS
  if (links[index] != Link::Packet && !oldFirst && !first && !(check && device.movementWaiting())) {
    r = sendHttps(index, destination, path, check ? 2000UL : 3000UL);
    if (r != Reply::NoAnswer) links[index] = Link::Https;
  }
#endif
  return r;
}

// ---- State of each linked Buzzer ---------------------------------------------
struct SlotInfo {
  String label;
  BuzzerState state = BuzzerState::Unknown;
  uint32_t seenAt = 0, connectedSince = 0;
  uint32_t checkAt = 0, offlineAt = 0;   // next regular check; when it stopped answering
  uint8_t misses = 0;                    // checks without an answer, one after the other
  bool lostToTell = false, told = false; // a message follows only when it stays away
};
static SlotInfo slots[MAX_BUZZER_UNITS];
static bool reachable(BuzzerState s) { return s == BuzzerState::Online || s == BuzzerState::Paused || s == BuzzerState::Stopped; }

static void setState(int i, BuzzerState next) {
  SlotInfo &s = slots[i];
  const bool was = reachable(s.state), is = reachable(next);
  const time_t now = time(nullptr);
  const uint32_t epoch = now > 100000 ? uint32_t(now) : 0;
  if (is && !was) s.connectedSince = epoch;
  if (!is && was) { s.connectedSince = 0; s.offlineAt = millis(); s.lostToTell = true; }
  if (is) { s.seenAt = millis(); s.misses = 0; }
  if (s.state != next) Esg06::broadcastStateHint(); // the app shows this as part of the protection
  s.state = next;
}
static int targetCount(const Settings &settings) {
  int n = 0;
  for (const auto &label : settings.buzzerIps) if (label[0]) ++n;
  return n;
}
// A Buzzer that answers packets is asked all the time, because a check is only a
// small packet each way. Others need a secure connection, or another network
// while the router is down, and are asked seldom.
static bool checkedOften(const String &label) {
  return linkOf(label) == Link::Packet && (!EsgDirect::active() || WiFiManager::onDirectLinkTo(label));
}
static uint32_t slowCheckMs(int targets) {
  const uint32_t all = BUZZER_CHECK_MIN_GAP_MS * uint32_t(targets > 0 ? targets : 1);
  return all > BUZZER_CHECK_PERIOD_MS ? all : BUZZER_CHECK_PERIOD_MS;
}
// How long an answer counts as the state of a Buzzer.
static uint32_t stateLifetime(const String &label, int targets) {
  return checkedOften(label) ? BUZZER_LOST_MS : slowCheckMs(targets) * 3UL + 15000UL;
}

static void refreshSlots(const Settings &settings) {
  const int targets = targetCount(settings);
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) {
    SlotInfo &s = slots[i];
    if (s.label != settings.buzzerIps[i]) { s = SlotInfo(); s.label = settings.buzzerIps[i]; s.checkAt = millis(); }
    // Time alone is not enough: a firmware upload can keep the Sensor busy.
    if (reachable(s.state) && s.misses >= 3 && uint32_t(millis() - s.seenAt) >= stateLifetime(s.label, targets)) setState(i, BuzzerState::Offline);
    if (s.lostToTell && !reachable(s.state) && uint32_t(millis() - s.offlineAt) >= BUZZER_LOST_MESSAGE_MS) {
      s.lostToTell = false; s.told = true;
      Notify::sendTextMessage(String(F("⚠️ Buzzer not reachable\n\nCheck the power and Wi-Fi of the Buzzer at ")) + peerDisplayAddress(s.label) + ".");
    }
  }
}
static void learn(int i, Reply reply) {
  setState(i, reply == Reply::Ok ? lastPeerState : reply == Reply::Busy ? BuzzerState::Online : reply == Reply::Paused ? BuzzerState::Paused :
      reply == Reply::Stopped ? BuzzerState::Stopped : BuzzerState::Offline);
}

BuzzerState buzzerState(int i) { return i < 0 || i >= MAX_BUZZER_UNITS ? BuzzerState::Unknown : slots[i].state; }
const __FlashStringHelper *buzzerStateName(int i) {
  switch (buzzerState(i)) {
    case BuzzerState::Online: return F("online");
    case BuzzerState::Paused: return F("paused");
    case BuzzerState::Stopped: return F("stopped");
    case BuzzerState::Offline: return F("offline");
    default: return F("unknown");
  }
}
bool isBuzzerSlotReachable(int i) { return reachable(buzzerState(i)); }
bool isBuzzerReachable() {
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) if (isBuzzerSlotReachable(i)) return true;
  return false;
}
uint32_t getBuzzerConnectedSince(int i) { return i < 0 || i >= MAX_BUZZER_UNITS ? 0 : slots[i].connectedSince; }

// ---- Delivery ----------------------------------------------------------------
enum class Progress : uint8_t { Waiting, Done, Blocked };
struct Delivery {
  Kind kind = Kind::None;
  String path;
  uint32_t since = 0;
};
static Delivery current, queued;
static Progress progress[MAX_BUZZER_UNITS];
static uint8_t attempts[MAX_BUZZER_UNITS];
static uint32_t nextAttemptAt[MAX_BUZZER_UNITS];
static int cursor = 0, targets = 0, acknowledged = 0;
static bool directWaiting = false;
static uint32_t directSince = 0, eventCounter = 0;

static bool active = false;
static uint32_t activeSince = 0, activeMs = 0;
static uint32_t triggerCount = 0, reportCount = 0;
static unsigned long lastTriggerMillis = 0;
static const char *lastEvent = "unknown";
static Timing lastTiming;
const Timing &timing() { return lastTiming; }

bool deliveryPending() { return current.kind != Kind::None || queued.kind != Kind::None; }
bool deliveryComplete() { return !deliveryPending() && targets > 0 && acknowledged == targets; }
int deliveryTargets() { return targets; }
int deliveryAcknowledged() { return acknowledged; }
const char *eventKind() { return lastEvent; }
bool isActive() { return active; }
bool reportableActive() { return active && strcmp(lastEvent, "test") != 0; }
uint32_t reportedAlarmCount() { return reportCount; }
uint32_t getTriggerCount() { return triggerCount; }
unsigned long getLastTriggerMillis() { return lastTriggerMillis; }

static void begin(const Settings &settings, const Delivery &next) {
  current = next;
  targets = acknowledged = cursor = 0;
  directWaiting = false;
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) {
    const bool wanted = settings.buzzerIps[i][0] != 0;
    progress[i] = wanted ? Progress::Waiting : Progress::Done;
    attempts[i] = 0; nextAttemptAt[i] = millis();
    if (wanted) ++targets;
  }
  if (!targets) current = Delivery();
}
static void send(const Settings &settings, Kind kind, const String &path) {
  Delivery next; next.kind = kind; next.path = path; next.since = millis();
  switch (EsgDeliveryPolicy::decide(current.kind, kind)) {
    case Decision::Start: if (kind == Kind::Stop || kind == Kind::Panic) queued = Delivery(); begin(settings, next); break;
    case Decision::Queue: queued = next; break;
    case Decision::Merge: break;
  }
}
static String describe(const Settings &settings, const char *event) {
  return "&sensorName=" + urlEncode(String(settings.deviceName)) + "&sensorId=" + urlEncode(String(settings.deviceId)) +
      "&event=" + event + "&eid=" + String(ESP.getChipId(), HEX) + "-" + String(millis(), HEX) + "-" + String(++eventCounter);
}
static void finishDelivery() {
  int blocked = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) if (progress[i] == Progress::Blocked) ++blocked;
  if (blocked && (current.kind == Kind::Intrusion || current.kind == Kind::Panic))
    Notify::sendTextMessage(String("⚠️ ") + String(blocked) + " Buzzer(s) did not sound because they are paused or in Emergency Stop.", true, true);
  else if (!acknowledged && (current.kind == Kind::Intrusion || current.kind == Kind::Panic))
    Notify::sendTextMessage(F("⚠️ The alarm was raised but no Buzzer confirmed it. Check the Buzzer now."), true, true);
  Serial.printf_P(PSTR("[ALARM] %d of %d Buzzers confirmed\n"), acknowledged, targets);
  current = Delivery();
  Esg06::broadcastStateHint();
}

void update(const Settings &settings, bool automaticAllowed) {
  receivePeerAddress();
  refreshSlots(settings);
  if (active && uint32_t(millis() - activeSince) >= activeMs) { active = false; Esg06::broadcastStateHint(); }

  const bool muted = !settings.buzzerMasterEnabled;
  auto cancelled = [&](const Delivery &d) {
    return d.kind != Kind::None && d.kind != Kind::Stop && (muted || (d.kind == Kind::Intrusion && !automaticAllowed));
  };
  if (cancelled(queued)) queued = Delivery();
  if (cancelled(current)) current = Delivery();
  if (current.kind == Kind::None) {
    if (queued.kind == Kind::None) return;
    const Delivery next = queued; queued = Delivery();
    begin(settings, next);
    if (current.kind == Kind::None) return;
  }
  if (uint32_t(millis() - current.since) >= EsgDeliveryPolicy::LifetimeMs) { finishDelivery(); return; }
  if (EsgDirect::probing() || (!EsgDirect::active() && !EsgConnectivity::hasLease())) return;

  // Take the next Buzzer that is due. Every Buzzer gets its first attempt
  // before any of them gets a second one.
  int i = -1;
  bool waiting = false;
  for (int pass = 0; pass < 2 && i < 0; ++pass) for (int n = 0; n < MAX_BUZZER_UNITS; ++n) {
    const int at = (cursor + n) % MAX_BUZZER_UNITS;
    if (progress[at] != Progress::Waiting) continue;
    waiting = true;
    if (!pass && (attempts[at] || !reachable(slots[at].state))) continue; // first the ones that answered lately
    if (int32_t(millis() - nextAttemptAt[at]) >= 0) { i = at; break; }
  }
  if (!waiting) { finishDelivery(); return; }
  if (i < 0) return;

  if (EsgDirect::active()) {
    if (!directWaiting) { directWaiting = true; directSince = millis(); }
    if (!WiFiManager::selectDirectPeer(String(settings.buzzerIps[i]))) {
      if (uint32_t(millis() - directSince) < 5000UL) return;
      directWaiting = false;
      nextAttemptAt[i] = millis() + 1000UL; cursor = i + 1;
      return;
    }
    directWaiting = false;
  }
  const bool first = !attempts[i], alarm = current.kind != Kind::Stop;
  if (alarm && lastTiming.sendMs < 0) lastTiming.sendMs = int32_t(millis() - current.since);
  if (alarm && lastTiming.confirmMs < 0 && lastTiming.attempts < 255) ++lastTiming.attempts;
  const Reply reply = sendRemote(String(settings.buzzerIps[i]), current.path, first ? 400 : 1000, false, first);
  cursor = i + 1;
  learn(i, reply);
  if (alarm && reply == Reply::Ok && lastTiming.confirmMs < 0) lastTiming.confirmMs = int32_t(millis() - current.since);
  if (reply == Reply::Ok) { progress[i] = Progress::Done; ++acknowledged; }
  else if (reply == Reply::Busy || reply == Reply::Paused || reply == Reply::Stopped) progress[i] = Progress::Blocked;
  else nextAttemptAt[i] = millis() + EsgDeliveryPolicy::retryDelay(++attempts[i]);
}

static void startAlarm(const Settings &settings, bool panic, bool sustained, int32_t detectMs = -1) {
  const bool test = Notify::isTestMode() && !panic;
  if (test && reportableActive()) return;
  lastEvent = panic ? "panic" : test ? "test" : "intrusion";
  if (!test) ++reportCount;
  if (!sustained) { ++triggerCount; lastTriggerMillis = millis(); }
  EventLog::add(panic ? EventLog::Kind::Panic : test ? EventLog::Kind::Test : sustained ? EventLog::Kind::Sustained : EventLog::Kind::Intrusion);
  if (!settings.buzzerMasterEnabled) { Serial.println(F("[ALARM] Recorded; Buzzers are switched off in settings")); return; }
  const uint32_t seconds = sustained ? settings.longTermBuzzerDurationSec : settings.alarmDurationSec;
  activeMs = (seconds ? seconds : 5UL) * 1000UL;
  active = true; activeSince = millis();
  if (!sustained) { lastTiming = Timing(); lastTiming.detectMs = detectMs; }
  send(settings, panic ? Kind::Panic : test ? Kind::Test : Kind::Intrusion,
      String(sustained ? "/pulse" : "/trigger") + "?duration=" + String(activeMs) + "&pattern=" +
      String(sustained ? settings.longTermBuzzerPattern : settings.shortTermBuzzerPattern) + describe(settings, lastEvent));
}
void trigger(const Settings &settings, uint16_t detectMs) { startAlarm(settings, false, false, detectMs); }
void triggerSustained(const Settings &settings) {
  // The first alarm may still be on its way; this longer one replaces it.
  if (current.kind == Kind::Intrusion) current = Delivery();
  startAlarm(settings, false, true);
}
bool triggerManualPanic(const Settings &settings) {
  startAlarm(settings, true, false);
  return settings.buzzerMasterEnabled && targetCount(settings) > 0;
}
void testBuzzer(const Settings &settings) {
  if (deliveryPending() || active || !settings.buzzerMasterEnabled) return;
  lastEvent = "test";
  lastTiming = Timing();
  send(settings, Kind::Test, "/test?duration=" + String(TEST_BUZZER_DURATION_MS) + describe(settings, "test"));
}
void stop(const Settings &settings) {
  active = false;
  send(settings, Kind::Stop, "/stop");
}

// ---- Regular check -------------------------------------------------------------
void announceNow() { for (auto &s : slots) s.checkAt = millis(); }

void checkHeartbeat(const Settings &settings) {
  const int count = targetCount(settings);
  if (!count || deliveryPending()) return;
  static int next = 0;
  int i = -1;
  for (int n = 0; n < MAX_BUZZER_UNITS && i < 0; ++n) {
    const int at = (next + n) % MAX_BUZZER_UNITS;
    if (settings.buzzerIps[at][0] && slots[at].label == settings.buzzerIps[at] && int32_t(millis() - slots[at].checkAt) >= 0) i = at;
  }
  if (i < 0) return;
  SlotInfo &slot = slots[i];
  const String label(settings.buzzerIps[i]);
  if (EsgDirect::active() && !WiFiManager::onDirectLinkTo(label)) {
    // It is on another private network. Change over, and give up after a while.
    static uint32_t since = 0;
    static int joining = -1;
    if (joining != i) { joining = i; since = millis(); }
    if (!WiFiManager::selectDirectPeer(label)) {
      if (uint32_t(millis() - since) >= 8000UL) { joining = -1; if (slot.misses < 255) ++slot.misses; slot.checkAt = millis() + slowCheckMs(count); next = i + 1; }
      return;
    }
    joining = -1;
  }
  next = i + 1;
  const bool often = checkedOften(label);
  const String path = "/announce?name=" + urlEncode(String(settings.deviceName)) + "&id=" + urlEncode(String(settings.deviceId)) +
      "&shortPattern=" + String(settings.shortTermBuzzerPattern) + "&shortSec=" + String(settings.alarmDurationSec) +
      "&longPattern=" + String(settings.longTermBuzzerPattern) + "&longSec=" + String(settings.longTermBuzzerDurationSec) +
      "&thresholdSec=" + String(settings.sustainedThresholdSec) + "&ttl=" +
      String(often && !EsgDirect::active() ? 12UL : stateLifetime(String(), count) / 1000UL);
  // Mode sync rides on this check (mode_sync.h): no packet of its own.
  char stamp[14];
  EsgMode::encode(EsgMode::current(), stamp);
  const String synced = EsgMode::current().mode ? path + "&ms=" + stamp : path;
  const uint32_t begun = millis();
  const Reply reply = sendRemote(label, synced, often ? 250 : 800, true);
  const uint32_t took = millis() - begun;
  if (reply == Reply::NoAnswer && device.movementWaiting()) { slot.checkAt = millis() + 200UL; return; } // interrupted
  if (reply == Reply::NoAnswer || reply == Reply::Refused) {
    // refreshSlots() decides. The longer a check blocks, the longer is the pause after it.
    if (slot.misses < 255) ++slot.misses;
    if (slot.state == BuzzerState::Unknown && slot.misses >= 3 && millis() > 15000UL) setState(i, BuzzerState::Offline);
    const uint32_t pause = took * 8UL;
    slot.checkAt = millis() + (pause < 1500UL ? 1500UL : pause > 20000UL ? 20000UL : pause);
    return;
  }
  learn(i, reply);
  // The Buzzer knows a newer mode, chosen while this Sensor was off or away.
  if (havePeerStamp && EsgMode::adoptFromPeer(lastPeerStamp)) Control::applyPeerMode(EsgMode::name(lastPeerStamp.mode));
  havePeerStamp = false;
  slot.checkAt = millis() + (checkedOften(label) ? BUZZER_CHECK_OFTEN_MS : slowCheckMs(count));
  slot.lostToTell = false;
  if (slot.told) { slot.told = false; Notify::sendTextMessage(F("✅ Buzzer back online\n\nThe connection is restored.")); }
}
} // namespace Alarm
