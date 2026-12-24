#include "sensor.h"
#include "config.h"
#include "echo_policy.h"
#include <esp8266_peri.h>

namespace Sensor {
using EsgEcho::Ping;

// ---- Interrupt side: no heap, no I/O, no waiting. Everything is in IRAM. ----
// The timer ticks every millisecond. Each ping interval is varied a little at
// random, so a late echo of an earlier ping (sound that bounced around a room)
// lands at a different distance every time and the "pings must agree" rule
// rejects it instead of taking it for a person.
static constexpr uint32_t TrigMask = 1UL << PIN_SENSOR_TRIG, EchoMask = 1UL << PIN_SENSOR_ECHO;
static constexpr uint16_t QuickFlag = 0x8000; // in the stored width: this ping came early
static constexpr uint8_t StoreSize = 128;     // about 7 seconds of pings
static constexpr uint8_t StuckPings = 6;      // the line was high at this many pings in a row
static_assert(PIN_SENSOR_ECHO < 16 && PIN_SENSOR_TRIG < 16, "Sensor pins must be GPIO0..15");
static_assert(SENSOR_TIMEOUT_US < SENSOR_QUICK_PING_A_MS * 1000UL, "An echo must end before the next ping");
static_assert(SENSOR_QUICK_PING_A_MS <= SENSOR_QUICK_PING_B_MS && SENSOR_QUICK_PING_B_MS + 3 < SENSOR_PING_MS - SENSOR_PING_JITTER_MS, "Quick pings come sooner than normal ones");
static_assert(SENSOR_PING_MS + SENSOR_PING_JITTER_MS < 256 && SENSOR_PING_JITTER_MS < SENSOR_PING_MS, "Ping interval in timer ticks");
static_assert(SENSOR_TIMEOUT_US < 32768UL, "Echo width is stored in 15 bits");

enum Phase : uint8_t { Idle, WaitRise, WaitFall };
static volatile uint8_t phase = Idle, ticks = 0, wait = SENSOR_PING_MS, quickLeft = 0, head = 0, tail = 0, highRun = 0;
static constexpr uint32_t MinWidth = SENSOR_MIN_RANGE_CM * SENSOR_US_PER_CM;
static volatile uint16_t store[StoreSize], storeAt[StoreSize];
static volatile bool quick = false; // the current ping came early
static volatile uint32_t pingAt = 0, riseAt = 0, lastRise = 0, dropped = 0;
static volatile uint32_t nearWidth = 0; // echoes shorter than this are inside the zone; 0 = no quick pings
static volatile uint32_t riseLatency = 0, noEchoHigh = 0; // bench evidence, see config.h
static volatile uint16_t lfsr = 0xACE1;

static inline __attribute__((always_inline)) uint8_t jitter(uint8_t span) {
  lfsr = uint16_t((lfsr >> 1) ^ (-(lfsr & 1u) & 0xB400u));
  return uint8_t(lfsr % (span + 1));
}
static inline __attribute__((always_inline)) void push(uint32_t width) {
  const uint8_t next = (head + 1) % StoreSize;
  if (next == tail) { tail = (tail + 1) % StoreSize; ++dropped; } // keep the newest
  store[head] = uint16_t(width) | (quick ? QuickFlag : 0);
  storeAt[head] = uint16_t(pingAt >> 10);
  head = next;
}
static void IRAM_ATTR onEcho() {
  const uint32_t now = micros();
  const bool high = (GPI & EchoMask) != 0;
  if (high) lastRise = now;
  else if (now - lastRise > SENSOR_TIMEOUT_US) noEchoHigh = now - lastRise; // the module's own no-echo pulse
  if (phase == WaitRise && high) { riseAt = now; riseLatency = now - pingAt; phase = WaitFall; }
  else if (phase == WaitFall && !high) {
    const uint32_t width = now - riseAt;
    const bool good = now - pingAt < SENSOR_TIMEOUT_US;
    push(good ? (width < EsgEcho::MinWidth ? EsgEcho::MinWidth : width) : EsgEcho::CodeOpen);
    phase = Idle;
    if (!good || width >= nearWidth) quickLeft = 2;
    else if (width >= MinWidth && quickLeft) wait = quickLeft-- == 2 ? SENSOR_QUICK_PING_A_MS + jitter(3) : SENSOR_QUICK_PING_B_MS + jitter(3);
  }
}
static void IRAM_ATTR onTimer() {
  if (++ticks < wait) return;
  ticks = 0;
  // The previous ping got no complete echo.
  if (phase == WaitRise) { push(EsgEcho::CodeNoRise); quickLeft = 2; }
  else if (phase == WaitFall) { push(EsgEcho::CodeOpen); quickLeft = 2; }
  quick = wait < SENSOR_PING_MS - SENSOR_PING_JITTER_MS;
  wait = SENSOR_PING_MS - SENSOR_PING_JITTER_MS + jitter(2 * SENSOR_PING_JITTER_MS);
  pingAt = micros();
  if (GPI & EchoMask) { // never time a line that is already high
    if (highRun < 255) ++highRun;
    push(highRun >= StuckPings ? EsgEcho::CodeStuck : EsgEcho::CodeOpen); // a long no-echo pulse is still alive
    phase = Idle; quickLeft = 2;
    return;
  }
  highRun = 0;
  phase = WaitRise;
  GPOS = TrigMask;
  while (micros() - pingAt < 12U) { }
  GPOC = TrigMask;
}

// ---- Main loop side --------------------------------------------------------
static ReadingKind latestKind = ReadingKind::Unknown;
static Ping latestPing = Ping::NoResponse;
static float samples[3];
static Ping sampleKinds[3];
static uint8_t sampleCount = 0;
static EsgEcho::Quality pingQuality;
static uint32_t lastValidAt = 0;
static bool seenValid = false;

void begin() {
  pinMode(PIN_SENSOR_TRIG, OUTPUT);
  digitalWrite(PIN_SENSOR_TRIG, LOW);
  pinMode(PIN_SENSOR_ECHO, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIN_SENSOR_ECHO), onEcho, CHANGE);
  timer1_attachInterrupt(onTimer);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_LOOP);
  timer1_write(5000U); // 1 ms at 80 MHz / 16
  Serial.println(F("[SENSOR] Timer-driven sensing started"));
}
ReadingKind lastReadingKind() { return latestKind; }
Ping lastPingKind() { return latestPing; }
const EsgEcho::Quality &quality() { return pingQuality; }
uint32_t lastEchoAgeMs() { return seenValid ? millis() - lastValidAt : UINT32_MAX; }
uint32_t riseLatencyUs() { noInterrupts(); const uint32_t v = riseLatency; interrupts(); return v; }
uint32_t noEchoPulseUs() { noInterrupts(); const uint32_t v = noEchoHigh; interrupts(); return v; }
uint32_t droppedSamples() { noInterrupts(); const uint32_t n = dropped; interrupts(); return n; }
void discardPartial() {
  noInterrupts(); tail = head; interrupts();
  sampleCount = 0;
  latestKind = ReadingKind::Unknown;
}
// Negative values name the reason (see sensor.h).
static float toDistance(Ping p, float cm) {
  switch (p) {
    case Ping::Valid: return cm;
    case Ping::Blind: return -2.0f;
    case Ping::Far: return -3.0f;
    case Ping::Open: return -4.0f;
    case Ping::Stuck: return -5.0f;
    default: return -1.0f;
  }
}
static Ping decode(uint16_t width, float &cm) {
  float d = -1;
  const Ping p = EsgEcho::classify(width, float(SENSOR_US_PER_CM), float(SENSOR_MIN_RANGE_CM), float(SENSOR_MAX_RANGE_CM), d);
  cm = toDistance(p, d);
  return p;
}
// Median of three pings. Two usable pings give their midpoint; fewer give no
// reading, and the kind most of the pings had.
static float filtered() {
  uint8_t usable = 0, n[EsgEcho::PingKinds] = {};
  float sum = 0, low = 1e9f, high = 0;
  for (uint8_t i = 0; i < 3; ++i) {
    const float v = samples[i];
    ++n[uint8_t(sampleKinds[i])];
    if (v > 0) { ++usable; sum += v; if (v < low) low = v; if (v > high) high = v; }
  }
  if (usable >= 2) { latestKind = ReadingKind::Valid; return usable == 2 ? sum * 0.5f : sum - low - high; }
  latestKind = n[uint8_t(Ping::Stuck)] >= 2 ? ReadingKind::Stuck
             : n[uint8_t(Ping::Blind)] >= 2 ? ReadingKind::BlindZone
             : n[uint8_t(Ping::NoResponse)] >= 2 ? ReadingKind::Timeout
             : n[uint8_t(Ping::Open)] + n[uint8_t(Ping::Far)] >= 2 ? ReadingKind::Open
             : ReadingKind::Unknown;
  return -1.0f;
}
void watchZone(float cm) { nearWidth = cm > 0 ? uint32_t(cm * SENSOR_US_PER_CM) : 0; }
uint16_t pingClock() { return uint16_t(micros() >> 10); }
bool pollPing(float &cm, uint16_t &sentAt, bool &early) {
  noInterrupts();
  if (tail == head) { interrupts(); return false; }
  const uint16_t width = store[tail];
  sentAt = storeAt[tail];
  tail = (tail + 1) % StoreSize;
  interrupts();
  early = (width & QuickFlag) != 0;
  latestPing = decode(width & ~QuickFlag, cm);
  pingQuality.add(latestPing);
  if (latestPing == Ping::Valid) { lastValidAt = millis(); seenValid = true; }
  return true;
}
bool addToReading(float ping, float &distanceCm) {
  samples[sampleCount] = ping;
  sampleKinds[sampleCount] = latestPing;
  if (++sampleCount < 3) return false;
  sampleCount = 0;
  distanceCm = filtered();
  return true;
}
bool pollDistanceCM(float &distanceCm) {
  float ping; uint16_t sentAt; bool early;
  while (pollPing(ping, sentAt, early)) if (addToReading(ping, distanceCm)) return true;
  return false;
}
bool closerPending(float cm) {
  const uint8_t end = head;
  for (uint8_t i = tail; i != end; i = (i + 1) % StoreSize) {
    float d = -1;
    if (decode(store[i] & ~QuickFlag, d) == Ping::Valid && d < cm) return true;
  }
  return false;
}
} // namespace Sensor
