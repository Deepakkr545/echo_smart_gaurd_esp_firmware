#include "event_log.h"
#include "storage_atomic.h"
#include <time.h>

namespace EventLog {
struct Log { uint8_t next, count, reserved[2]; Entry entries[Capacity]; };
static Esg18::AtomicRecord<Log, 0x45534556UL> record("/esg-events", "/esg-events-stage");
static Log stored{};
static bool changed = false;
static uint32_t changedAt = 0, waitMs = 3000UL, unreported = 0;

const __FlashStringHelper *name(uint8_t kind) {
  switch (static_cast<Kind>(kind)) {
    case Kind::Intrusion: return F("intrusion");
    case Kind::Sustained: return F("sustained");
    case Kind::Panic: return F("panic");
    case Kind::Test: return F("test");
    default: return F("unknown");
  }
}
void begin() {
  if (record.read(stored) != Esg18::ReadResult::Valid || stored.next >= Capacity || stored.count > Capacity) stored = Log{};
  Entry last;
  if (get(0, last) && !last.notified && last.epoch && last.kind != uint8_t(Kind::Test)) unreported = last.epoch;
}
bool get(uint8_t n, Entry &entry) {
  if (n >= stored.count) return false;
  entry = stored.entries[(stored.next + Capacity - 1 - n) % Capacity];
  return true;
}
uint32_t unreportedSince() { return unreported; }
void add(Kind kind) {
  const time_t now = time(nullptr);
  stored.entries[stored.next] = Entry{now > 100000 ? uint32_t(now) : 0, uint8_t(kind), 0, {0, 0}};
  stored.next = (stored.next + 1) % Capacity;
  if (stored.count < Capacity) ++stored.count;
  if (!changed) changedAt = millis();
  changed = true;
}
void markNotified() {
  unreported = 0;
  for (auto &e : stored.entries) if (!e.notified) { e.notified = 1; if (!changed) changedAt = millis(); changed = true; }
}
void service(bool idle) {
  // A short wait groups the event with its delivery result into one write.
  if (!changed || !idle || uint32_t(millis() - changedAt) < waitMs) return;
  changed = !record.commit(stored);
  changedAt = millis();
  waitMs = changed ? 30000UL : 3000UL;
}
} // namespace EventLog
