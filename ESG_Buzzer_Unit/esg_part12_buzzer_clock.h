#define ESG12_BENCH_ACTIVE_TELEGRAM 0
#pragma once
#include <Arduino.h>
#include <esp8266_peri.h>
#include "esg_part12_pattern.h"
// One hardware timer, GPIO-only interrupt; no Wi-Fi, String, logging or flash.
namespace Esg12Buzzer {
static Esg12::PatternClock clock;
static bool installed=false;
static uint32_t mask=0;
static void IRAM_ATTR service() {
  if(clock.tick(micros())) GPOS=mask; else GPOC=mask;
}
static void begin(uint8_t pin) {
  if(installed || pin>=16) return;
  mask=1UL<<pin; GPOC=mask;
  timer1_attachInterrupt(service);
  timer1_enable(TIM_DIV16,TIM_EDGE,TIM_LOOP);
  timer1_write(25000U); // 5 ms at 80 MHz peripheral clock / 16
  installed=true;
}
static void start(uint8_t pattern,uint32_t duration,bool muted) {
  noInterrupts();clock.start(micros(),pattern,duration,muted);if(clock.high) GPOS=mask;else GPOC=mask;interrupts();
}
static void stop() {
  noInterrupts();clock.stop();GPOC=mask;interrupts();
}
static void extend(uint32_t remaining) {
  noInterrupts();clock.extend(micros(),remaining);interrupts();
}
static void mute(bool value) {
  if (clock.muted == value) return;
  noInterrupts();clock.muted=value;service();interrupts();
}
static bool running() {
  noInterrupts();const bool active=clock.active;interrupts();return active;
}
}
