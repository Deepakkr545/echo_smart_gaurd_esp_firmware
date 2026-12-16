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

// The siren output and the button are handled by a 5 ms hardware timer, so a
// slow network call can never delay silence or keep the siren on too long.
//
// Button:  short press          silence the siren now
//          hold 5 s, release    open setup for the owner
//          hold 15 s            erase the Buzzer for a new owner
namespace Esg12Buzzer {
enum class Button : uint8_t { None, Silence, Setup, Erase };
static constexpr uint16_t DebounceTicks = 6, ShortTicks = 400, SetupTicks = 1000, EraseTicks = 3000;

static Esg12::PatternClock clock;
static bool installed = false;
static uint32_t mask = 0, buttonMask = 0;
static volatile uint16_t held = 0;
static volatile Button pressed = Button::None;

static void IRAM_ATTR service() {
  if (buttonMask && !(GPI & buttonMask)) {
    if (held < EraseTicks && ++held == EraseTicks) pressed = Button::Erase;
    if (held == DebounceTicks) { clock.active = false; clock.high = false; } // silence on the press itself
  } else if (held) {
    if (held >= SetupTicks && held < EraseTicks) pressed = Button::Setup;
    else if (held >= DebounceTicks && held < ShortTicks) pressed = Button::Silence;
    held = 0;
  }
  if (clock.tick(micros())) GPOS = mask; else GPOC = mask;
}
static void begin(uint8_t pin, uint8_t buttonPin) {
  if (installed || pin >= 16 || buttonPin >= 16) return;
  buttonMask = 1UL << buttonPin;
  mask = 1UL << pin; GPOC = mask;
  timer1_attachInterrupt(service);
  timer1_enable(TIM_DIV16, TIM_EDGE, TIM_LOOP);
  timer1_write(25000U); // 5 ms at 80 MHz / 16
  installed = true;
}
static void start(uint8_t pattern, uint32_t duration, bool muted) {
  noInterrupts();
  clock.start(micros(), pattern, duration, muted);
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
static Button takeButton() { noInterrupts(); const Button b = pressed; pressed = Button::None; interrupts(); return b; }
// The LED shows that the button has been held long enough for setup.
static bool setupHold() { return held >= SetupTicks; }
static bool running() { noInterrupts(); const bool on = clock.active; interrupts(); return on; }
} // namespace Esg12Buzzer
