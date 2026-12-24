// Runs on a PC:  sh tests/run.sh
#include "alarm_policy.h"
#include "device_health.h"
#include "echo_policy.h"
#include "esg_identity_record.h"
#include "esg_oscore.h"
#include "home_access.h"
#include "mode_sync.h"
#include "http_reader.h"
#include "router_policy.h"
#include "storage_atomic.h"
#include <set>

static int checks = 0, failures = 0;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)

using namespace Esg06;

static void detection() {
  Detection d;
  CHECK(!d.sample(true, Zone::Inside, 2));
  CHECK(d.sample(true, Zone::Inside, 2));                       // second reading raises it
  for (int i = 0; i < 50; ++i) CHECK(!d.sample(true, Zone::Inside, 2)); // only once
  for (int i = 0; i < 50; ++i) CHECK(!d.sample(true, i % 2 ? Zone::Edge : Zone::Inside, 2)); // standing on the line
  CHECK(!d.sample(true, Zone::Clear, 2) && d.latched);          // one stray clear ping is ignored
  d.sample(true, Zone::Inside, 2);
  CHECK(d.latched);
  for (int i = 0; i < Detection::ClearPings - 1; ++i) d.sample(true, Zone::Clear, 2);
  CHECK(d.latched);                                             // a short gap is the same visit
  d.sample(true, Zone::Clear, 2);
  CHECK(!d.latched);
  d.sample(true, Zone::Inside, 2);
  CHECK(d.sample(true, Zone::Inside, 2));                       // the next visitor is a new alarm
  d.reset();
  d.sample(true, Zone::Inside, 2); d.sample(true, Zone::Invalid, 2);
  CHECK(d.sample(true, Zone::Inside, 2));                       // one lost echo does not hide a person
  d.reset();
  d.sample(true, Zone::Inside, 2);
  for (int i = 0; i < Detection::InvalidHold - 1; ++i) d.sample(true, Zone::Invalid, 2);
  CHECK(d.sample(true, Zone::Inside, 2));                       // a far person whose echo comes and goes is still found
  d.reset();
  d.sample(true, Zone::Inside, 2);
  for (int i = 0; i < Detection::InvalidHold; ++i) d.sample(true, Zone::Invalid, 2);
  CHECK(!d.sample(true, Zone::Inside, 2));                      // a long gap starts over
  CHECK(!d.sample(false, Zone::Inside, 1));                     // disarmed

  // Normal: 3 pings that agree, or 4 that do not.
  d.reset();
  CHECK(!d.sample(true, Zone::Inside, 4, 120, 3) && !d.sample(true, Zone::Inside, 4, 124, 3) && d.sample(true, Zone::Inside, 4, 118, 3));
  d.reset();
  CHECK(!d.sample(true, Zone::Inside, 4, 60, 3) && !d.sample(true, Zone::Inside, 4, 150, 3) && !d.sample(true, Zone::Inside, 4, 90, 3));
  CHECK(d.sample(true, Zone::Inside, 4, 100, 3));
  d.reset();                                                    // single and double stray echoes never alarm
  for (int i = 0; i < 300; ++i) CHECK(!d.sample(true, i % 4 < 2 ? Zone::Inside : Zone::Clear, 4, 100, 3));
  d.reset();                                                    // a person hidden by one clear ping in four is still found
  bool found = false;
  for (int i = 0; i < 34; ++i) found = d.sample(true, i % 4 == 3 ? Zone::Clear : Zone::Inside, 17, 100) || found;
  CHECK(found);

  // Quick pings after a first echo. Agreeing ones count, jumping ones do not.
  d.reset();
  CHECK(!d.sample(true, Zone::Inside, 4, 120, 3) && !d.sample(true, Zone::Inside, 4, 122, 3, true) && d.sample(true, Zone::Inside, 4, 119, 3, true));
  d.reset();
  CHECK(!d.sample(true, Zone::Inside, 2, 120, 2) && d.sample(true, Zone::Inside, 2, 125, 2, true));
  for (uint8_t profile = 1; profile <= 2; ++profile) {
    d.reset();                                                  // one stray echo, then two late echoes 170 cm apart, for ever
    const uint8_t need = profile == 1 ? 4 : 2, same = profile == 1 ? 3 : 2;
    for (int i = 0; i < 200; ++i) {
      CHECK(!d.sample(true, Zone::Inside, need, 90, same));
      CHECK(!d.sample(true, Zone::Inside, need, 207, same, true) && !d.sample(true, Zone::Inside, need, 37, same, true));
      for (int k = 0; k < 2; ++k) CHECK(!d.sample(true, Zone::Clear, need, 300, same));
    }
  }

  d.reset(); d.sample(true, Zone::Inside, 1);
  CHECK(!d.sustainedTick(true, Zone::Inside, false, 1000, 5000));
  CHECK(!d.sustainedTick(true, Zone::Edge, false, 5999, 5000));
  CHECK(d.sustainedTick(true, Zone::Inside, false, 6000, 5000));
  CHECK(!d.sustainedTick(true, Zone::Inside, false, 9000, 5000));
}
static void distances() {
  // Warm air makes the wall read closer. 331.3 + 0.606 T m/s.
  for (float wall = 60; wall <= 440; wall += 20) {
    const float trigger = wall - Esg15::safetyMargin(wall);
    const float warm = wall * (331.3f + 0.606f * 10) / (331.3f + 0.606f * 40); // 10 C to 40 C
    CHECK(warm > trigger);
    const float release = Esg15::releaseDistance(trigger, wall);
    CHECK(release > trigger && release < wall);
  }
  CHECK(zoneFor(-1, 100, 106) == Zone::Invalid && zoneFor(99, 100, 106) == Zone::Inside);
  CHECK(zoneFor(103, 100, 106) == Zone::Edge && zoneFor(106, 100, 106) == Zone::Clear);
  float cm = 0;
  CHECK(Esg15::distanceField("85.5", cm) && cm == 85.5f);
  CHECK(!Esg15::distanceField("451", cm) && !Esg15::distanceField("-5", cm) && !Esg15::distanceField("8x", cm));
  unsigned n = 0;
  CHECK(Esg15::unsignedField("300", 300, n) && n == 300 && !Esg15::unsignedField("301", 300, n) && !Esg15::unsignedField("", 300, n));
}
static void nightSchedule() {
  using Esg15::nightStep; using Esg15::NightStep;
  for (float bad : {0.0f, 20.0f, 451.0f, __builtin_nanf("")}) CHECK(nightStep(true, false, false, false, false, bad) == NightStep::NotCalibrated);
  CHECK(nightStep(false, false, false, false, false, 0) == NightStep::None);
  CHECK(nightStep(true, false, false, true, false, 0) == NightStep::None);    // the owner disarmed
  CHECK(nightStep(true, false, false, false, true, 85) == NightStep::None);   // calibration is running
  CHECK(nightStep(true, false, false, false, false, 85) == NightStep::Arm);   // calibrated during the night
  CHECK(nightStep(true, true, true, false, false, 85) == NightStep::None);
  CHECK(nightStep(true, false, false, true, false, 85) == NightStep::None);
  CHECK(nightStep(false, true, true, false, false, 85) == NightStep::Disarm);
  CHECK(nightStep(false, true, false, false, false, 85) == NightStep::None);  // armed by hand stays armed

  // After a calibration against a wall at 200 cm a person at 120 cm raises one alarm.
  const float trigger = 200 - Esg15::safetyMargin(200), release = Esg15::releaseDistance(trigger, 200);
  CHECK(Esg15::usableTrigger(trigger));
  Detection d;
  for (int i = 0; i < 20; ++i) CHECK(!d.sample(true, zoneFor(200, trigger, release), 2));
  CHECK(!d.sample(true, zoneFor(120, trigger, release), 2) && d.sample(true, zoneFor(120, trigger, release), 2));
}
static void routerReturn() {
  using namespace Esg14Policy;
  CHECK(!probeAllowed(true, true, PeerRouter::Away, 0, 900000UL));   // a working private link is not given up
  CHECK(probeAllowed(true, true, PeerRouter::Back, 0, 0) && !probeAllowed(true, false, PeerRouter::Back, 0, 900000UL));
  CHECK(!probeAllowed(true, true, PeerRouter::Back, 1, 19999UL) && probeAllowed(true, true, PeerRouter::Back, 1, 20000UL));
  CHECK(!probeAllowed(true, true, PeerRouter::Unknown, 0, 299999UL) && probeAllowed(false, false, PeerRouter::Away, 9, 15000UL));
  Search s; s.channel = 9; s.restart(0);
  std::set<int> seen;
  uint32_t now = 0;
  for (int i = 0; i < 26; ++i) { CHECK(!s.mayLook(now + 2499UL)); now += 2500UL; CHECK(s.mayLook(now)); const int c = s.look(now); if (i % 2 == 0) CHECK(c == 9); else seen.insert(c); }
  CHECK(seen.size() == 13);
  Search fresh; std::set<int> all; for (int i = 0; i < 13; ++i) all.insert(fresh.look(0)); CHECK(all.size() == 13);
  CHECK(s.mayJoin(now)); s.join(now); CHECK(!s.mayLook(now + 5000UL) && !s.joinFailed(now + 9999UL) && s.joinFailed(now + 10000UL));
  CHECK(!s.mayJoin(now + 19999UL) && s.mayJoin(now + 20000UL));
}
static EsgHttp::Reader readHttp(const char *text, size_t keep) { EsgHttp::Reader r; r.begin(keep); for (; *text; ++text) r.feed(*text); return r; }
static void http() {
  auto r = readHttp("HTTP/1.1 200 OK\r\nServer: x\r\nContent-Length: 5\r\nConnection: keep-alive\r\n\r\nhello", 100);
  CHECK(r.valid() && r.status() == 200 && !r.closing() && !r.truncated() && !strcmp(r.text(), "hello") && r.size() == 5);
  r = readHttp("HTTP/1.1 429 Too Many Requests\r\ncontent-length: 10\r\nConnection: close\r\n\r\n0123456789", 4);
  CHECK(r.valid() && r.status() == 429 && r.closing() && r.truncated() && !strcmp(r.text(), "0123") && r.size() == 4);
  CHECK(!readHttp("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nhell", 9).finished());
  for (const char *bad : {"HTP/1.1 200 OK\r\n", "HTTP/1.1 2x0 OK\r\n", "HTTP/1.1 200 OK\r\n\r\n", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n",
                          "HTTP/1.1 200 OK\r\nContent-Length: 5\r\nContent-Length: 6\r\n", "HTTP/1.1 200 OK\r\nContent-Length: 99999999999\r\n"})
    CHECK(readHttp(bad, 9).finished() && !readHttp(bad, 9).valid());
  const std::string lineTooLong = "HTTP/1.1 200 OK\r\nX: " + std::string(900, 'a') + "\r\nContent-Length: 2\r\n\r\nok";
  CHECK(readHttp(lineTooLong.c_str(), 9).valid());
}
static void delivery() {
  CHECK(EsgDeliveryPolicy::retryDelay(1) == 150UL && EsgDeliveryPolicy::retryDelay(2) == 1000UL);
  using namespace EsgDeliveryPolicy;
  CHECK(decide(Kind::None, Kind::Test) == Decision::Start);
  CHECK(decide(Kind::Test, Kind::Intrusion) == Decision::Start);   // a real alarm replaces a test
  CHECK(decide(Kind::Test, Kind::Panic) == Decision::Start);
  CHECK(decide(Kind::Intrusion, Kind::Panic) == Decision::Start);
  CHECK(decide(Kind::Stop, Kind::Panic) == Decision::Start);       // panic is never lost
  CHECK(decide(Kind::Stop, Kind::Intrusion) == Decision::Queue);   // nor is an intrusion during STOP
  CHECK(decide(Kind::Panic, Kind::Intrusion) == Decision::Merge);
  CHECK(decide(Kind::Intrusion, Kind::Test) == Decision::Merge);
  for (Kind k : {Kind::None, Kind::Test, Kind::Intrusion, Kind::Panic, Kind::Stop}) CHECK(decide(k, Kind::Stop) == Decision::Start);
  CHECK(preserveDuration(1000, 10000, 5000) == 9000 && preserveDuration(9000, 10000, 5000) == 5000);
}

struct Value { char text[40]; uint32_t number; };
static void storagePowerLoss() {
  using Record = Esg18::AtomicRecord<Value, 0x11223344UL>;
  const Value first{"old settings", 1}, second{"new settings", 2};
  // Lose power at every possible step of a save. One good copy must remain.
  for (int steps = 0; steps < 12; ++steps) {
    LittleFS = FakeFs();
    Record r("/a", "/a.tmp", "/a.bak");
    CHECK(r.commit(Value{"oldest", 0}) && r.commit(first));
    LittleFS.stepsLeft = steps;
    bool finished = false;
    try { finished = r.commit(second); } catch (FakeFs::PowerLost &) {}
    LittleFS.stepsLeft = -1;
    Value v{};
    CHECK(r.read(v) == Esg18::ReadResult::Valid);
    CHECK(v.number == 1 || v.number == 2);
    if (finished) CHECK(v.number == 2);
    CHECK(r.commit(Value{"after", 3}) && r.read(v) == Esg18::ReadResult::Valid && v.number == 3);
  }
  LittleFS = FakeFs();
  Record r("/a", "/a.tmp", "/a.bak");
  r.commit(first); r.commit(second);
  LittleFS.files["/a"][20] ^= 0x55;                 // damaged main copy
  Value v{};
  CHECK(r.read(v) == Esg18::ReadResult::Valid && v.number == 1);
  CHECK(r.commit(second) && r.read(v) == Esg18::ReadResult::Valid && v.number == 2); // and it heals
  LittleFS.files["/a"][20] ^= 0x55; LittleFS.files["/a.bak"][20] ^= 0x55; LittleFS.files.erase("/a.tmp");
  CHECK(r.read(v) == Esg18::ReadResult::Corrupt);
  Record plain("/b", "/b.tmp");                     // no backup for revocable secrets
  plain.commit(first); plain.commit(second);
  CHECK(LittleFS.files.count("/b") == 1 && LittleFS.files.size() <= 4);
  LittleFS.available = false;
  CHECK(!r.commit(first) && r.read(v) == Esg18::ReadResult::Unavailable);
}

// One power cycle that keeps the device on for `ms`.
static EsgBoot::Action powerCycle(uint32_t ms, uint32_t reason = REASON_DEFAULT_RST) {
  ESP.reset.reason = reason;
  fakeMillis = 1;
  const auto action = EsgBoot::begin();
  for (; fakeMillis < ms; fakeMillis += 100) EsgBoot::tick();
  return action;
}
static void bootPattern() {
  using EsgBoot::Action;
  LittleFS = FakeFs();
  for (int i = 0; i < 3; ++i) CHECK(powerCycle(5000) == Action::None);
  CHECK(powerCycle(60000) == Action::Recovery);
  CHECK(powerCycle(5000) == Action::None);          // staying on clears the count
  powerCycle(60000);
  for (int i = 0; i < 30; ++i) CHECK(powerCycle(800) == Action::None);   // mains flicker
  for (int i = 0; i < 30; ++i) CHECK(powerCycle(5000, REASON_EXCEPTION_RST) == Action::None); // crash loop
  for (int i = 0; i < 30; ++i) CHECK(powerCycle(5000, REASON_SOFT_RESTART) == Action::None);
  for (int i = 0; i < 2; ++i) powerCycle(5000);
  powerCycle(800);                                  // a flicker in between starts over
  for (int i = 0; i < 3; ++i) CHECK(powerCycle(5000) == Action::None);
  for (int i = 0; i < 3; ++i) CHECK(powerCycle(5000) == Action::Recovery);
  CHECK(powerCycle(60000) == Action::Erase);
  CHECK(powerCycle(60000) == Action::None);
}
static void erase() {
  // A power cut during the erase must not leave the old owner in place.
  for (int steps = 0; steps < 14; ++steps) {
    LittleFS = FakeFs();
    for (const char *n : {"/esg-prov20.bin", "/esg-config19.bin", "/esg-config19.bak", "/esg-family-grants", "/esg-wifi-backup2", "/esg-access", "/esg-access-lock"}) LittleFS.files[n] = {1};
    LittleFS.files["/esg-setup-code"] = {1}; LittleFS.files["/esg-ota-floor"] = {1};
    CHECK(EsgErase::request());
    LittleFS.stepsLeft = steps;
    try { EsgErase::runIfRequested(); } catch (FakeFs::PowerLost &) {}
    LittleFS.stepsLeft = -1;
    CHECK(EsgErase::runIfRequested());
    CHECK(LittleFS.files.size() == 2 && LittleFS.files.count("/esg-setup-code") && LittleFS.files.count("/esg-ota-floor"));
    CHECK(EEPROM.bytes[0] == 0xff && EEPROM.bytes[1023] == 0xff);
  }
}
static void safeMode() {
  LittleFS = FakeFs();
  auto boot = [](uint32_t reason) { EsgHealth::state() = EsgHealth::State(); ESP.reset.reason = reason; EsgHealth::begin(); return EsgHealth::safeMode(); };
  for (int i = 0; i < 3; ++i) CHECK(!boot(REASON_EXCEPTION_RST));
  CHECK(boot(REASON_EXCEPTION_RST));
  EsgHealth::markUpdateInstalled();                 // a repaired image starts normally
  CHECK(!boot(REASON_SOFT_RESTART));
  fakeMillis = EsgHealth::HealthyAfterMs + 1; EsgHealth::tick();
  CHECK(!strcmp(EsgHealth::updateState(), "confirmed") && !LittleFS.exists("/esg-update-check"));
  for (int i = 0; i < 3; ++i) boot(REASON_SOFT_WDT_RST);
  fakeMillis = EsgHealth::HealthyAfterMs + 1; EsgHealth::tick(); // one minute without a crash
  CHECK(!boot(REASON_SOFT_WDT_RST));
}
static void identityRecord() {
  uint8_t junk[200];
  EsgProvisionRecord::View v;
  for (int i = 0; i < 20000; ++i) { for (auto &b : junk) b = uint8_t(rand()); if (i % 2) memcpy(junk, "ESP2", 4); CHECK(!EsgProvisionRecord::parse(junk, rand() % sizeof(junk), 1, 1, v)); }
}

// ---- Sensor to Buzzer packets -----------------------------------------------------
static std::vector<uint8_t> bytes(const char *hex) {
  std::vector<uint8_t> out;
  for (; *hex; hex += 2) { unsigned v = 0; sscanf(hex, "%2x", &v); out.push_back(uint8_t(v)); }
  return out;
}
static void oscoreVectors() {
  // RFC 8613, appendix C.1 (keys), C.4 (request) and C.7 (answer).
  using namespace EsgOscore;
  const auto secret = bytes("0102030405060708090a0b0c0d0e0f10"), salt = bytes("9e7ca92223786340");
  const uint8_t server[] = {1}, none[1] = {};
  uint8_t sender[KeySize], recipient[KeySize], iv[IvSize], nonce[IvSize];
  expand(secret.data(), secret.size(), salt.data(), salt.size(), none, 0, nullptr, 0, true, sender);
  expand(secret.data(), secret.size(), salt.data(), salt.size(), server, 1, nullptr, 0, true, recipient);
  expand(secret.data(), secret.size(), salt.data(), salt.size(), none, 0, nullptr, 0, false, iv);
  CHECK(!memcmp(sender, bytes("f0910ed7295e6ad4b54fc793154302ff").data(), KeySize));
  CHECK(!memcmp(recipient, bytes("ffb14e093c94c9cac9471648b4f98710").data(), KeySize));
  CHECK(!memcmp(iv, bytes("4622d4dd6d944168eefb54987c").data(), IvSize));
  uint8_t piv[4]; const size_t n = encodePiv(20, piv);
  nonceFor(iv, none, 0, piv, n, nonce);
  auto request = bytes("01b3747631"); request.resize(5 + TagSize);
  CHECK(crypt(true, sender, nonce, none, 0, piv, n, request.data(), 5));
  CHECK(request == bytes("612f1092f1776f1c1668b3825e"));
  auto answer = bytes("45ff48656c6c6f20576f726c6421"); answer.resize(14 + TagSize);
  CHECK(crypt(true, recipient, nonce, none, 0, piv, n, answer.data(), 14));
  CHECK(answer == bytes("dbaad1e9a7e7b2a813d3c31524378303cdafae119106"));
  CHECK(crypt(false, recipient, nonce, none, 0, piv, n, answer.data(), 14) && answer[0] == 0x45);
}
static void oscoreCommands() {
  using namespace EsgOscore;
  uint8_t pair[32], other[32], boot1[ContextSize], boot2[ContextSize];
  for (int i = 0; i < 32; ++i) { pair[i] = uint8_t(i + 1); other[i] = uint8_t(i + 2); }
  memset(boot1, 1, sizeof(boot1)); memset(boot2, 2, sizeof(boot2));
  struct Wire { uint8_t data[MaxPacket]; size_t size = 0; };
  uint32_t now = 1000;
  int carriedOut = 0;
  // Hands a copy to the Buzzer and returns its answer, if any.
  auto buzzer = [&](Session &s, const Wire &in, const uint8_t *key, const char *expectPath = "trigger") {
    Wire copy = in, out; String path, query;
    const auto r = s.receive(key, copy.data, copy.size, now, path, query, out.data, out.size);
    if (r == Session::Result::Command) { ++carriedOut; CHECK(path == expectPath && query == "duration=5000&event=intrusion"); out.size = s.finish(Changed, "online", out.data); CHECK(out.size); }
    return out;
  };
  uint8_t echo[EchoSize], code = 0; char text[16] = "";
  auto sensor = [&](Client &c, Wire reply) { return c.receive(reply.data, reply.size, echo, code, text, sizeof(text)); };
  auto build = [&](Client &c, const uint8_t *e) { Wire w; w.size = c.build("trigger", "duration=5000&event=intrusion", e, w.data, sizeof(w.data)); CHECK(w.size); return w; };

  Client c; c.begin(pair, boot1);
  Session s;
  const Wire first = build(c, nullptr);
  CHECK(Session::addressedTo(pair, first.data, first.size) && !Session::addressedTo(other, first.data, first.size));
  CHECK(std::string(reinterpret_cast<const char *>(first.data), first.size).find("intrusion") == std::string::npos);
  // A Sensor the Buzzer has not heard since its start must prove that it is live.
  const Wire challenge = buzzer(s, first, pair);
  CHECK(carriedOut == 0 && sensor(c, challenge) == Client::Result::Resend);
  const Wire second = build(c, echo);
  const Wire answer = buzzer(s, second, pair);
  CHECK(carriedOut == 1 && sensor(c, answer) == Client::Result::Done && code == Changed && !strcmp(text, "online"));
  // The answer was lost: the same packet gets the same answer and does nothing new.
  const Wire again = buzzer(s, second, pair);
  CHECK(carriedOut == 1 && again.size == answer.size && !memcmp(again.data, answer.data, answer.size));
  // From now on one packet is enough.
  const Wire third = build(c, nullptr);
  CHECK(sensor(c, buzzer(s, third, pair)) == Client::Result::Done && carriedOut == 2);
  // Recorded packets do nothing later.
  CHECK(!buzzer(s, second, pair).size && carriedOut == 2);
  CHECK(sensor(c, answer) == Client::Result::Ignore);
  // Nor after the Buzzer has restarted, with or without the old Echo value.
  Session restarted;
  for (const Wire &w : {first, second, third}) CHECK(buzzer(restarted, w, pair).size && carriedOut == 2);
  const Wire fourth = build(c, nullptr);
  CHECK(sensor(c, buzzer(restarted, fourth, pair)) == Client::Result::Resend);
  CHECK(sensor(c, buzzer(restarted, build(c, echo), pair)) == Client::Result::Done && carriedOut == 3);
  CHECK(buzzer(restarted, third, pair).size == 0 && carriedOut == 3);
  // A restarted Sensor uses new keys; its old packets stay worthless.
  Client reborn; reborn.begin(pair, boot2);
  CHECK(sensor(reborn, buzzer(restarted, build(reborn, nullptr), pair)) == Client::Result::Resend);
  const Wire late = build(reborn, echo);
  now += EchoLifeMs;                                  // too late: a new value is needed
  CHECK(sensor(reborn, buzzer(restarted, late, pair)) == Client::Result::Resend && carriedOut == 3);
  CHECK(sensor(reborn, buzzer(restarted, build(reborn, echo), pair)) == Client::Result::Done && carriedOut == 4);
  CHECK(buzzer(restarted, fourth, pair).size && carriedOut == 4); // only a challenge
  // Every changed byte is noticed, on both sides.
  const Wire good = build(reborn, nullptr);
  for (size_t i = 0; i < good.size; ++i) {
    Wire bad = good; bad.data[i] ^= 1;
    Session probe = restarted;
    const int before = carriedOut;
    buzzer(probe, bad, pair);
    CHECK(carriedOut == before || (i >= 2 && i < 8));   // message ID and token only match answers
    carriedOut = before;
  }
  const Wire proof = buzzer(restarted, good, pair);
  CHECK(carriedOut == 5);
  for (size_t i = 0; i < proof.size; ++i) { if (i == 1) continue; Wire bad = proof; bad.data[i] ^= 1; CHECK(sensor(reborn, bad) != Client::Result::Done); }
  CHECK(sensor(reborn, proof) == Client::Result::Done);
  // Another pair key, noise and cut packets.
  Session stranger;
  CHECK(!buzzer(stranger, good, other).size);
  for (size_t n = 0; n < good.size; ++n) { Wire cut = good; cut.size = n; Session probe = stranger; buzzer(probe, cut, pair); }
  for (int i = 0; i < 20000; ++i) {
    Wire noise = good; noise.size = size_t(rand()) % 80;
    for (int k = 0; k < 4; ++k) noise.data[rand() % 80] = uint8_t(rand());
    Wire copy = noise; buzzer(stranger, noise, pair); sensor(reborn, copy);
  }
  CHECK(carriedOut == 5);
  // The longest names still fit.
  String query("duration=300000&pattern=4&sensorName="); query.append(96, 'x'); query += "&sensorId="; query.append(72, 'x'); query += "&event=intrusion&eid=ffffff-ffffffff-4294967295";
  Wire big; CHECK(reborn.build("trigger", query.c_str(), echo, big.data, sizeof(big.data)) > 0);
}

// The unit's side of the PIN check. The curve itself is BearSSL; here it is
// replaced by the points of the first example in RFC 9382.
static const char *const SpakeW = "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f",
  *const SpakePA = "04a56fa807caaa53a4d28dbb9853b9815c61a411118a6fe516a8798434751470f9010153ac33d0d5f2047ffdb1a3e42c9b4e6be662766e1eeb4116988ede5f912c",
  *const SpakePB = "0406557e482bd03097ad0cbaa5df82115460d951e3451962f1eaf4367a420676d09857ccbc522686c83d1852abfa8ed6e4a1155cf8f1543ceca528afb591a1e0b7",
  *const SpakeK = "0412af7e89717850671913e6b469ace67bd90a4df8ce45c2af19010175e37eed69f75897996d539356e2fa6a406d528501f907e04d97515fbe83db277b715d3325";
namespace EsgRuntime {
uint8_t identityKey[32];
bool ready() { return true; }
const char *roleName() { return "sensor"; }
const char *certificateFingerprint() { return "0000000000000000000000000000000000000000000000000000000000000000"; }
bool curveSum(uint8_t *a, const uint8_t *b, const uint8_t *, size_t, const uint8_t *) {
  uint8_t pA[65];
  EsgIdentity::fromHex(SpakePA, pA, 65);
  if (b && memcmp(a, pA, 65)) return false; // not a point of this example
  return EsgIdentity::fromHex(b ? SpakeK : SpakePB, a, 65);
}
}
static void homeAccess() {
  using namespace EsgAccess;
  uint8_t pA[65], pB[65], k[65], w[32], phone[32], unit[32];
  EsgIdentity::fromHex(SpakePA, pA, 65); EsgIdentity::fromHex(SpakePB, pB, 65); EsgIdentity::fromHex(SpakeK, k, 65); EsgIdentity::fromHex(SpakeW, w, 32);
  Transcript rfc;
  rfc.put("server", 6); rfc.put("client", 6); rfc.put(pA, 65); rfc.put(pB, 65); rfc.put(k, 65); rfc.put(w, 32);
  CHECK(confirmations(rfc, phone, unit));
  CHECK(EsgIdentity::toHex(phone, 32) == "58ad4aa88e0b60d5061eb6b5dd93e80d9c4f00d127c65b3b35b1b5281fee38f0");
  CHECK(EsgIdentity::toHex(unit, 32) == "d3e2e547f1ae04f2dbdbf0fc4b79f8ecff2dff314b5d32fe9fcef2fb26dc459b");

  LittleFS = FakeFs();
  char user[20] = "admin", login[24] = "login-from-settings";
  state() = State();
  begin(user, login);
  CHECK(state().version == 0 && !state().hasHome && !strcmp(login, "login-from-settings")); // updated from 1.5
  Record r{};
  r.version = 100; strcpy(r.user, "admin"); strcpy(r.login, "first-shared-login"); r.key[0] = 1; r.home[0] = 7; memcpy(r.w, w, 32);
  CHECK(save(r) && state().hasHome && !strcmp(login, "first-shared-login") && EsgRuntime::identityKey[0] == 1);

  // A power cut while the access changes leaves the old or the new login, never a mix.
  Record next = r;
  next.version = 200; strcpy(next.login, "second-shared-login"); next.key[0] = 2;
  const FakeFs before = LittleFS;
  bool sawOld = false, sawNew = false;
  for (int steps = 0; steps < 12; ++steps) {
    LittleFS = before; LittleFS.stepsLeft = steps;
    try { save(next); } catch (FakeFs::PowerLost &) {}
    LittleFS.stepsLeft = -1;
    strcpy(login, "login-from-settings"); state() = State(); begin(user, login);
    const bool old = state().version == 100 && !strcmp(login, "first-shared-login") && EsgRuntime::identityKey[0] == 1;
    const bool fresh = state().version == 200 && !strcmp(login, "second-shared-login") && EsgRuntime::identityKey[0] == 2;
    CHECK(old || fresh); sawOld |= old; sawNew |= fresh;
  }
  CHECK(sawOld && sawNew);
  // A damaged record must not bring the login from the settings back.
  LittleFS.files["/esg-access"][20] ^= 1;
  strcpy(login, "login-from-settings"); state() = State(); begin(user, login);
  CHECK(!login[0]);

  // One proof for each exchange, and only in time.
  LittleFS = before; state() = State(); begin(user, login);
  const String self = String("esg:sensor:") + EsgRuntime::certificateFingerprint();
  Transcript t; t.put("", 0); t.put(self.c_str(), self.length()); t.put(pA, 65); t.put(pB, 65); t.put(k, 65); t.put(w, 32);
  uint8_t proof[32], expected[32], answer[32];
  CHECK(confirmations(t, proof, expected));
  CHECK(openExchange(r) && finishExchange(r, pA, proof, answer) == Result::Ok && !memcmp(answer, expected, 32));
  CHECK(finishExchange(r, pA, proof, answer) == Result::Expired);
  uint8_t bad[32]; memcpy(bad, proof, 32); bad[31] ^= 1;
  CHECK(openExchange(r) && finishExchange(r, pA, bad, answer) == Result::Wrong);
  CHECK(openExchange(r) && finishExchange(r, pB, proof, answer) == Result::Wrong);
  CHECK(finishExchange(r, pA, proof, answer) == Result::Expired);
  CHECK(openExchange(r)); fakeMillis += SessionMs + 1;
  CHECK(finishExchange(r, pA, proof, answer) == Result::Expired);

  // Wrong PINs: the wait grows, survives a restart and ends.
  for (uint8_t i = 1; i < FreeTries; ++i) { setFails(i); CHECK(waitSeconds() == 0); }
  setFails(FreeTries); CHECK(waitSeconds() == 900);
  fakeMillis += 600000; CHECK(waitSeconds() == 300);
  state() = State(); begin(user, login); CHECK(waitSeconds() == 900);
  fakeMillis += 900000; CHECK(waitSeconds() == 0);
  CHECK(lockMs(6) == 1800000 && lockMs(250) == 4UL * 3600000UL);
  setFails(0); state() = State(); begin(user, login); CHECK(waitSeconds() == 0);
}

// Mode sync between linked units: order, stale commands, ties, storage.
static void modeSync() {
  using namespace EsgMode;
  char text[14];
  Stamp a; a.mode = 'a'; a.rev = 1700000000UL; a.origin = 0x1234;
  encode(a, text);
  Stamp b; CHECK(decode(text, strlen(text), b) && b.rev == a.rev && b.origin == a.origin && b.mode == 'a');
  CHECK(!decode("x00000001aaaa", 13, b) && !decode("a0000000Gaaaa", 13, b) && !decode("a00000000aaaa", 13, b) && !decode("a1", 2, b));
  Stamp later = a; later.rev++; CHECK(newer(later, a) && !newer(a, later));
  Stamp tie = a; tie.origin = 0x2000; tie.mode = 'o'; CHECK(newer(tie, a) && !newer(a, tie)); // same time: one fixed winner
  CHECK(!newer(Stamp{}, a));
  current() = Stamp{};
  begin("home", "ESG-B1"); CHECK(current().mode == 'h' && current().rev == 1);
  CHECK(stampLocal("red_alert", 0, "ESG-B1") && current().mode == 'a' && current().rev >= 1600000000UL); // clock time
  const uint32_t r = current().rev;
  CHECK(stampLocal("off", 0, "ESG-B1") && current().rev == r + 1);   // never backwards, even within a second
  CHECK(!stampLocal("home", r, "ESG-B1") && current().mode == 'o');  // a repeated older command is refused
  CHECK(!stampLocal("home", 0xffffffffUL, "ESG-B1"));                // far future is not believed
  Stamp peer = current(); peer.rev += 5; peer.mode = 't'; peer.origin = 7;
  CHECK(adoptFromPeer(peer) && current().mode == 't');
  CHECK(!adoptFromPeer(peer));                                       // the same change twice: nothing to do
  Stamp old = peer; old.rev -= 10; CHECK(!adoptFromPeer(old) && current().rev == peer.rev);
  current() = Stamp{}; begin("off", "ESG-B1");                       // after a restart the stored stamp is back
  CHECK(current().mode == 't' && current().rev == peer.rev);
}

static void echoPolicy() {
  using namespace EsgEcho;
  float cm = 0;
  CHECK(classify(CodeNoRise, 58, 20, 450, cm) == Ping::NoResponse && cm < 0);
  CHECK(classify(CodeOpen, 58, 20, 450, cm) == Ping::Open && classify(CodeStuck, 58, 20, 450, cm) == Ping::Stuck);
  CHECK(classify(58 * 15, 58, 20, 450, cm) == Ping::Blind && classify(58 * 460, 58, 20, 450, cm) == Ping::Far);
  CHECK(classify(58 * 200, 58, 20, 450, cm) == Ping::Valid && cm > 199.9f && cm < 200.1f);
  CHECK(modeOf(0) == Mode::Wall && modeOf(1) == Mode::Open && modeOf(2) == Mode::Mixed && modeOf(9) == Mode::Wall);

  auto run = [](float *v, int n, uint16_t valid, uint16_t open, uint16_t none, uint16_t stuck, uint16_t blind) {
    uint16_t c[PingKinds] = {};
    c[uint8_t(Ping::Valid)] = valid; c[uint8_t(Ping::Open)] = open; c[uint8_t(Ping::NoResponse)] = none;
    c[uint8_t(Ping::Stuck)] = stuck; c[uint8_t(Ping::Blind)] = blind;
    return survey(v, n, c);
  };
  float v[100];
  for (int i = 0; i < 95; ++i) v[i] = 300 + (i % 5);              // a wall at 3 m, a few dropouts
  Survey s = run(v, 95, 95, 5, 0, 0, 0);
  CHECK(s.outcome == Outcome::Ok && s.mode == Mode::Wall && s.background > 299 && s.background < 305);
  s = run(v, 0, 0, 100, 0, 0, 0);                                   // open field: no failure any more
  CHECK(s.outcome == Outcome::Ok && s.mode == Mode::Open && s.background == 0);
  s = run(v, 0, 0, 0, 100, 0, 0);                                   // no response is a fault, never an open area
  CHECK(s.outcome == Outcome::NoResponse);
  for (int i = 0; i < 5; ++i) v[i] = 150;                          // a few old echoes do not make silence an open area
  s = run(v, 5, 5, 0, 95, 0, 0);
  CHECK(s.outcome == Outcome::NoResponse);
  CHECK(run(v, 0, 0, 0, 0, 100, 0).outcome == Outcome::Stuck && run(v, 0, 0, 60, 0, 0, 40).outcome == Outcome::Blind);
  for (int i = 0; i < 40; ++i) v[i] = 180 + (i % 3);                // a bin at 1.8 m in 40 %, the wall in 50 %
  for (int i = 40; i < 90; ++i) v[i] = 320 + (i % 4);
  s = run(v, 90, 90, 10, 0, 0, 0);
  CHECK(s.outcome == Outcome::Ok && s.mode == Mode::Mixed && s.background > 179 && s.background < 183);
  for (int i = 0; i < 30; ++i) v[i] = 100 + i * 9.0f;               // scattered leaves, no group
  s = run(v, 30, 30, 70, 0, 0, 0);
  CHECK(s.outcome == Outcome::Ok && s.mode == Mode::Mixed && s.background <= 130);

  Quality q;
  for (int i = 0; i < 64; ++i) q.add(Ping::Open);
  CHECK(faultOf(q, Mode::Open) == Fault::None);           // open area: healthy
  CHECK(faultOf(q, Mode::Wall) == Fault::NoBackground);   // the wall stopped answering
  for (int i = 0; i < 64; ++i) q.add(Ping::NoResponse);
  CHECK(q.pct(Ping::NoResponse) == 100 && q.pct(Ping::Open) == 0);
  CHECK(faultOf(q, Mode::Open) == Fault::NoResponse && faultOf(q, Mode::Mixed) == Fault::NoResponse); // a disconnected Sensor is never healthy
  q.reset();                                              // a walk test, then the wire comes off: old echoes prove nothing
  for (int i = 0; i < 20; ++i) q.add(Ping::Valid);
  for (int i = 0; i < 64; ++i) q.add(Ping::NoResponse);
  CHECK(faultOf(q, Mode::Open) == Fault::NoResponse);
  for (int i = 0; i < 64; ++i) q.add(Ping::Stuck);
  CHECK(faultOf(q, Mode::Open) == Fault::Stuck && hardFault(Fault::Stuck));
  q.reset(); for (int i = 0; i < 10; ++i) q.add(Ping::NoResponse);
  CHECK(faultOf(q, Mode::Open) == Fault::None);           // too few pings to judge yet
  CHECK(healthyWithoutEcho(Ping::Open, Mode::Open) && !healthyWithoutEcho(Ping::Open, Mode::Wall));
  CHECK(!healthyWithoutEcho(Ping::NoResponse, Mode::Open) && !healthyWithoutEcho(Ping::NoResponse, Mode::Mixed));

  WallTracker t; t.reset(300);
  for (int i = 0; i < 2000; ++i) t.sample(291, true);               // 3 % closer: warmer air
  CHECK(t.scale() < 0.975f && t.scale() > 0.965f);
  for (int i = 0; i < 2000; ++i) t.sample(150, true);               // a person in front of the wall is ignored
  CHECK(t.scale() > 0.965f);
  for (int i = 0; i < 2000; ++i) t.sample(320, false);              // not while something happens
  CHECK(t.scale() < 0.975f);
  for (int i = 0; i < 4000; ++i) t.sample(317, true);
  CHECK(t.scale() <= 1.05f && t.scale() > 1.04f);
  for (float wall = 60; wall <= 440; wall += 20) {                  // compensated, the line still has its margin at 10 to 40 C
    const float trigger = wall - Esg15::safetyMargin(wall);
    const float warm = wall * (331.3f + 0.606f * 10) / (331.3f + 0.606f * 40);
    WallTracker w; w.reset(wall);
    for (int i = 0; i < 4000; ++i) w.sample(warm, true);
    CHECK(warm > trigger * w.scale() + 5);
  }
  CHECK(Esg15::releaseDistance(200, 0) == 210);                     // open area: a 10 cm band
}

int main() {
  homeAccess();
  detection(); distances(); nightSchedule(); delivery(); routerReturn(); http(); storagePowerLoss(); bootPattern(); erase(); safeMode(); identityRecord(); oscoreVectors(); oscoreCommands(); modeSync(); echoPolicy();
  printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
