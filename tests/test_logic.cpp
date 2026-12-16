// Runs on a PC:  sh tests/run.sh
#include "alarm_policy.h"
#include "device_health.h"
#include "esg_identity_record.h"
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

int main() {
  detection(); distances(); delivery(); storagePowerLoss(); bootPattern(); erase(); safeMode(); identityRecord();
  printf("%d checks, %d failed\n", checks, failures);
  return failures ? 1 : 0;
}
