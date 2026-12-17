#include "sensor.h"
#include "config.h"
#include <esp8266_peri.h>

namespace Sensor {
// ---- Interrupt side: no heap, no I/O, no waiting. Everything is in IRAM. ----
static constexpr uint8_t TicksPerPing = SENSOR_PING_MS / 10, QuickA = SENSOR_QUICK_PING_A_MS / 10, QuickB = SENSOR_QUICK_PING_B_MS / 10;
static constexpr uint16_t QuickFlag = 0x8000; // in the stored width: this ping came early
static constexpr uint8_t StoreSize = 128; // about 7 seconds of pings
static constexpr uint32_t TrigMask = 1UL << PIN_SENSOR_TRIG, EchoMask = 1UL << PIN_SENSOR_ECHO;
static_assert(PIN_SENSOR_ECHO < 16 && PIN_SENSOR_TRIG < 16, "Sensor pins must be GPIO0..15");
static_assert(SENSOR_TIMEOUT_US < SENSOR_QUICK_PING_A_MS * 1000UL, "An echo must end before the next ping");
static_assert(SENSOR_TIMEOUT_US < 32768UL, "Echo width is stored in 15 bits");

enum Phase : uint8_t { Idle, WaitRise, WaitFall, LineStuck };
static volatile uint8_t phase = Idle, ticks = 0, wait = TicksPerPing, quickLeft = 0, head = 0, tail = 0;
static constexpr uint32_t MinWidth = SENSOR_MIN_RANGE_CM * SENSOR_US_PER_CM;
static volatile uint16_t store[StoreSize], storeAt[StoreSize];
static volatile bool quick = false; // the current ping came early
static volatile uint32_t pingAt = 0, riseAt = 0, dropped = 0;
static volatile uint32_t nearWidth = 0; // echoes shorter than this are inside the zone; 0 = no quick pings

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
  if (phase == WaitRise && high) { riseAt = now; phase = WaitFall; }
  else if (phase == WaitFall && !high) {
    const uint32_t width = now - riseAt;
    const bool good = now - pingAt < SENSOR_TIMEOUT_US;
    push(good ? width : 0);
    phase = Idle;
    if (!good || width >= nearWidth) quickLeft = 2;
    else if (width >= MinWidth && quickLeft) wait = quickLeft-- == 2 ? QuickA : QuickB;
  }
}
static void IRAM_ATTR onTimer() {
  if (++ticks < wait) return;
  ticks = 0;
  if (phase != Idle) { push(0); quickLeft = 2; } // no complete echo for the previous ping
  quick = wait != TicksPerPing;
  wait = TicksPerPing;
  pingAt = micros();
  if (GPI & EchoMask) { phase = LineStuck; return; } // never time a line that is already high
  phase = WaitRise;
  GPOS = TrigMask;
  while (micros() - pingAt < 12U) { }
  GPOC = TrigMask;
}

// ---- Main loop side --------------------------------------------------------
static ReadingKind latestKind = ReadingKind::Unknown;
static float samples[3];
static uint8_t sampleCount = 0;

void begin() {
  pinMode(PIN_SENSOR_TRIG, OUTPUT);
  digitalWrite(PIN_SENSOR_TRIG, LOW);
  pinMode(PIN_SENSOR_ECHO, INPUT);
  attachInterrupt(digitalPinToInterrupt(PIN_SENSOR_ECHO), onEcho, CHANGE);
  timer1_attachInterrupt(onTimer);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_LOOP);
  timer1_write(50000U); // 10 ms at 80 MHz / 16
  Serial.println(F("[SENSOR] Timer-driven sensing started"));
}

ReadingKind lastReadingKind() { return latestKind; }

uint32_t droppedSamples() { noInterrupts(); const uint32_t n = dropped; interrupts(); return n; }

void discardPartial() {
  noInterrupts(); tail = head; interrupts();
  sampleCount = 0;
  latestKind = ReadingKind::Unknown;
}

// Negative values name the reason: -1 no echo, -2 too close, -3 too far.
static float distanceFromPulse(uint16_t width) {
  if (width == 0) return -1.0f;
  const float cm = float(width) / float(SENSOR_US_PER_CM);
  return cm < SENSOR_MIN_RANGE_CM ? -2.0f : cm > SENSOR_MAX_RANGE_CM ? -3.0f : cm;
}

// Median of three pings. Two usable pings give their midpoint; fewer give no reading.
static float filtered(const float (&s)[3]) {
  uint8_t usable = 0, blind = 0, far = 0, timeout = 0;
  float sum = 0, low = 1e9f, high = 0;
  for (const float v : s) {
    if (v > 0) { ++usable; sum += v; if (v < low) low = v; if (v > high) high = v; }
    else if (v == -2.0f) ++blind;
    else if (v == -3.0f) ++far;
    else ++timeout;
  }
  if (usable < 2) {
    latestKind = blind >= 2 ? ReadingKind::BlindZone : far >= 2 ? ReadingKind::OutOfRange :
        timeout >= 2 ? ReadingKind::Timeout : ReadingKind::Unknown;
    return -1.0f;
  }
  latestKind = ReadingKind::Valid;
  return usable == 2 ? sum * 0.5f : sum - low - high;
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
  cm = distanceFromPulse(width & ~QuickFlag);
  return true;
}
bool addToReading(float ping, float &distanceCm) {
  samples[sampleCount++] = ping;
  if (sampleCount < 3) return false;
  sampleCount = 0;
  distanceCm = filtered(samples);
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
    const float d = distanceFromPulse(store[i] & ~QuickFlag);
    if (d > 0 && d < cm) return true;
  }
  return false;
}
} // namespace Sensor
