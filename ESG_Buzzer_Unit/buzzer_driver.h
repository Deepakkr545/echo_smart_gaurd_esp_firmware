#define ESG12_BENCH_ACTIVE_TELEGRAM 0
#pragma once
#include <Arduino.h>
#include <esp8266_peri.h>
#include <stdint.h>

namespace Esg12 {
struct PatternClock {
  volatile bool active = false, muted = false, high = false;
  volatile uint8_t pattern = 1, step = 0;
  volatile uint32_t deadline = 0, nextEdge = 0;
  __attribute__((always_inline)) static inline bool due(uint32_t now, uint32_t at) { return int32_t(now - at) >= 0; }
  __attribute__((always_inline)) static inline uint32_t span(uint8_t p, uint8_t i) {
    if (p == 2) return 600000U;
    if (p == 3) return 120000U;
    if (p == 4) return i == 3 ? 600000U : 150000U;
    return 0;
  }
  inline void start(uint32_t now, uint8_t p, uint32_t ms, bool mute) {
    pattern = p >= 1 && p <= 4 ? p : 1; step = 0; muted = mute;
    const uint32_t bounded = ms > 300000U ? 300000U : ms;
    deadline = now + bounded * 1000U; nextEdge = now + span(pattern, 0); active = bounded != 0; high = active && !muted;
  }
  inline void stop() { active = false; high = false; }
  inline void extend(uint32_t now, uint32_t ms) {
    if (!active || due(now, deadline)) return;
    const uint32_t bounded = ms > 300000U ? 300000U : ms;
    const uint32_t target = now + bounded * 1000U;
    if (int32_t(target - deadline) > 0) deadline = target;
  }
  __attribute__((always_inline)) inline bool tick(uint32_t now) {
    if (!active || due(now, deadline)) { active = false; high = false; return false; }
    if (pattern != 1 && due(now, nextEdge)) {
      const uint8_t limit = pattern == 4 ? 4 : 2;
      step = uint8_t(step + 1); if (step >= limit) step = 0;
      nextEdge = now + span(pattern, step);
    }
    high = !muted && (step & 1U) == 0; return high;
  }
};
} // namespace Esg12

namespace Esg12Buzzer {
static Esg12::PatternClock clock;
static bool installed = false;
static uint32_t mask = 0, setupButtonMask = 0;
static uint16_t setupButtonTicks = 0;
static volatile bool setupRequested = false;
static void IRAM_ATTR service() {
  if (setupButtonMask && !(GPI & setupButtonMask)) {
    if (setupButtonTicks < 1000 && ++setupButtonTicks == 1000) setupRequested = true;
  } else {
    setupButtonTicks = 0;
  }
  if (setupRequested) { clock.active = false; clock.high = false; }
  if (clock.tick(micros())) GPOS = mask; else GPOC = mask;
}
static void begin(uint8_t pin, uint8_t setupButtonPin) {
  if (installed || pin >= 16 || setupButtonPin >= 16) return;
  setupButtonMask = 1UL << setupButtonPin;
  mask = 1UL << pin; GPOC = mask;
  timer1_attachInterrupt(service);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_LOOP);
  timer1_write(25000U); // 5 ms at 80 MHz peripheral clock / 16
  installed = true;
}
static void start(uint8_t pattern, uint32_t duration, bool muted) {
  noInterrupts();
  if (!setupRequested) clock.start(micros(), pattern, duration, muted);
  if (clock.high) GPOS = mask; else GPOC = mask;
  interrupts();
}
static void stop() { noInterrupts(); clock.stop(); GPOC = mask; interrupts(); }
static void extend(uint32_t remaining) { noInterrupts(); clock.extend(micros(), remaining); interrupts(); }
static void mute(bool value) {
  if (clock.muted == value) return;
  noInterrupts(); clock.muted = value;
  if (clock.tick(micros())) GPOS = mask; else GPOC = mask;
  interrupts();
}
static bool takeSetupRequest() {
  noInterrupts(); const bool requested = setupRequested; setupRequested = false; interrupts();
  return requested;
}
static bool running() { noInterrupts(); const bool active = clock.active; interrupts(); return active; }
} // namespace Esg12Buzzer
