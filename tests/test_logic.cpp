// Runs on a PC:  sh tests/run.sh
#include "alarm_policy.h"
#include "device_health.h"
#include "esg_identity_record.h"
#include "esg_oscore.h"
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
  CHECK(!d.sample(true, Zone::Clear, 2) && d.latched);          // one stray clear reading is ignored
  d.sample(true, Zone::Inside, 2);
  CHECK(d.latched);
  d.sample(true, Zone::Clear, 2); d.sample(true, Zone::Clear, 2);
  CHECK(!d.latched);
  d.sample(true, Zone::Inside, 2);
  CHECK(d.sample(true, Zone::Inside, 2));                       // the next visitor is a new alarm
  d.reset();
  d.sample(true, Zone::Inside, 2); d.sample(true, Zone::Invalid, 2);
  CHECK(d.sample(true, Zone::Inside, 2));                       // one lost echo does not hide a person
  d.reset();
  d.sample(true, Zone::Inside, 2); d.sample(true, Zone::Invalid, 2); d.sample(true, Zone::Invalid, 2);
  CHECK(!d.sample(true, Zone::Inside, 2));
  CHECK(!d.sample(false, Zone::Inside, 1));                     // disarmed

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
static void delivery() {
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
    for (const char *n : {"/esg-prov20.bin", "/esg-config19.bin", "/esg-config19.bak", "/esg-family-grants", "/esg-wifi-backup2"}) LittleFS.files[n] = {1};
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

int main() {
  detection(); distances(); delivery(); storagePowerLoss(); bootPattern(); erase(); safeMode(); identityRecord(); oscoreVectors(); oscoreCommands();
  printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
