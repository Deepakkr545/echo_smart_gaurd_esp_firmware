/*
  =====================================================================
  sensor.cpp — Ultrasonic Sensor Module (implementation)
  =====================================================================
  REVERTED: median-of-5 -> median-of-3. Median-of-5 gave slightly better
  single-spike rejection, but each reading took ~300-350ms (4 gaps of
  60ms + ping/echo time), and 3 CONSECUTIVE confirmed readings are
  required before an alarm fires (see INTRUSION_CONFIRM_READINGS in
  config.h) — meaning an intruder had to stay in the zone for ~1 full
  second before detection could ever fire. A person moving quickly
  through a narrow zone could cross it faster than that and never get
  detected at all — a real miss, not just a delay. Median-of-3 halves
  the per-reading time (~150-200ms), bringing total confirm time down
  to ~450-600ms, while still rejecting a single-frame noise spike (it
  just needs 2-of-3 samples to agree, same idea as before, less margin
  against a rare double-spike but a worthwhile trade for a security
  system where missing a fast-moving intruder is the bigger risk).
  =====================================================================
*/

#include "sensor.h"
#include "config.h"
#include <esp8266_peri.h>

namespace Sensor {

// ISR-facing echo pulse capture: no heap, no I/O, no blocking.
struct EchoCapture {
  volatile uint8_t phase = 0;
  volatile uint32_t started = 0, rise = 0, ended = 0, width = 0;
  inline void reset() { phase = 0; width = 0; }
  inline void begin(uint32_t now) { started = now; width = 0; phase = 1; }
  __attribute__((always_inline)) inline void edge(uint32_t now, bool high, uint32_t timeout) {
    if (phase == 1 && high && uint32_t(now - started) < timeout) { rise = now; phase = 2; }
    else if (phase == 2 && !high) {
      width = uint32_t(now - rise); ended = now;
      if (uint32_t(now - started) >= timeout || width == 0) width = 0;
      phase = 3;
    }
  }
  inline bool take(uint32_t now, uint32_t timeout, uint32_t stale, uint32_t &out) {
    if (phase == 0) return false;
    if (phase == 3) { out = uint32_t(now - ended) > stale ? 0 : width; reset(); return true; }
    if (uint32_t(now - started) >= timeout) { out = 0; reset(); return true; }
    return false;
  }
};

static EchoCapture echoCapture;
static void IRAM_ATTR echoEdge() {
  echoCapture.edge(micros(),(GPI & (1UL<<PIN_SENSOR_ECHO))!=0,SENSOR_TIMEOUT_US);
}

// -----------------------------------------------------------------------
// Sorts exactly 3 floats ascending (tiny fixed-size sort — no need for a
// general sorting algorithm for 3 elements).
// -----------------------------------------------------------------------
static void sort3(float &a, float &b, float &c) {
  if (a > b) { float t = a; a = b; b = t; }
  if (b > c) { float t = b; b = c; c = t; }
  if (a > b) { float t = a; a = b; b = t; }
}

void begin() {
  pinMode(PIN_SENSOR_TRIG, OUTPUT);
  pinMode(PIN_SENSOR_ECHO, INPUT);
  digitalWrite(PIN_SENSOR_TRIG, LOW);
  static_assert(PIN_SENSOR_ECHO<16,"Echo pin must support GPIO interrupt");
  attachInterrupt(digitalPinToInterrupt(PIN_SENSOR_ECHO),echoEdge,CHANGE);
  Serial.println(F("[SENSOR] Interrupt echo capture initialized."));
}

static ReadingKind latestKind = ReadingKind::Unknown;
ReadingKind lastReadingKind() { return latestKind; }
static float filteredMedian(float s1, float s2, float s3) {
  const uint8_t blind=(s1==-2.0f)+(s2==-2.0f)+(s3==-2.0f);
  const uint8_t far=(s1==-3.0f)+(s2==-3.0f)+(s3==-3.0f);
  const uint8_t timeout=(s1==-1.0f)+(s2==-1.0f)+(s3==-1.0f);
  latestKind=blind>=2?ReadingKind::BlindZone:far>=2?ReadingKind::OutOfRange:
      timeout>=2?ReadingKind::Timeout:ReadingKind::Unknown;
  // Count how many samples were valid. We need at least 2 valid samples
  // to trust a median — if only 0 or 1 samples are valid, the sensor is
  // either genuinely seeing nothing in range or something's wrong, and
  // we should say so honestly rather than guess.
  int validCount = 0;
  if (s1 > 0) validCount++;
  if (s2 > 0) validCount++;
  if (s3 > 0) validCount++;

  if (validCount < 2) {
    return -1.0;
  }

  latestKind=ReadingKind::Valid;
  // The median of exactly two valid observations is their midpoint.
  // Previously duplicating the first valid observation made the result
  // depend on the order of the invalid echo. Keep the three-valid median.
  if (validCount == 2) {
    return ((s1 > 0 ? s1 : 0.0f) + (s2 > 0 ? s2 : 0.0f) +
            (s3 > 0 ? s3 : 0.0f)) * 0.5f;
  }

  sort3(s1, s2, s3);
  return s2; // median
}

// Normal sensing is edge-captured; calibration waits cooperatively on the same
// engine. No pulseIn() and no inter-ping sleep in the operational loop.
static float pendingSamples[3];
static uint8_t pendingCount = 0;
static uint32_t lastPingFinished = 0;
static bool hasPing = false;
static bool inFlight = false;
void discardPartial() {
  noInterrupts(); echoCapture.reset(); interrupts();
  if(inFlight) { lastPingFinished=millis();hasPing=true; }
  inFlight=false;pendingCount=0;latestKind=ReadingKind::Unknown;
}
static void startPing() {
  // Do not accept a line already stuck HIGH as the start of a valid echo.
  noInterrupts();echoCapture.begin(micros());
  if(GPI & (1UL<<PIN_SENSOR_ECHO)) echoCapture.phase=4; // stale HIGH: ignore edges until timeout
  const bool low=echoCapture.phase==1;
  interrupts();
  inFlight=true;
  if(!low) return;
  digitalWrite(PIN_SENSOR_TRIG,LOW);delayMicroseconds(4);
  digitalWrite(PIN_SENSOR_TRIG,HIGH);delayMicroseconds(10);
  digitalWrite(PIN_SENSOR_TRIG,LOW);
}
static float distanceFromPulse(uint32_t width) {
  if(width==0 || width>=SENSOR_TIMEOUT_US) return -1.0f;
  const float cm=float(width)/float(SENSOR_US_PER_CM);
  if(cm<SENSOR_MIN_RANGE_CM) return -2.0f;
  if(cm>SENSOR_MAX_RANGE_CM) return -3.0f;
  return cm;
}
bool pollDistanceCM(float &distanceCm) {
  if(inFlight) {
    uint32_t width=0;
    noInterrupts();const bool ready=echoCapture.take(micros(),SENSOR_TIMEOUT_US,250000UL,width);interrupts();
    if(!ready)return false;
    inFlight=false;
    if(pendingCount && millis()-lastPingFinished>500UL)pendingCount=0;
    lastPingFinished=millis();hasPing=true;
    pendingSamples[pendingCount++]=distanceFromPulse(width);
    if(pendingCount<3)return false;
    distanceCm=filteredMedian(pendingSamples[0],pendingSamples[1],pendingSamples[2]);
    pendingCount=0;return true;
  }
  const uint32_t elapsed=millis()-lastPingFinished;
  if(pendingCount && elapsed>500UL)pendingCount=0;
  if(hasPing && elapsed<SENSOR_SAMPLE_GAP_MS)return false;
  startPing();return false;
}

} // namespace Sensor
