#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <EEPROM.h>
#include "storage_atomic.h"
extern "C" {
#include <user_interface.h>
}

// Recovery by switching the power, without a button or USB.
//   3 short power cycles, then leave on: open pairing for 5 minutes.
//   6 short power cycles, then leave on: erase the device.
// A cycle counts only when the device was on for 3 to 12 seconds, so mains
// flicker, crashes and software restarts are never mistaken for a request.
namespace EsgBoot {
enum class Action : uint8_t { None, Recovery, Erase };
constexpr uint32_t CountAfterMs = 3000UL, CancelAfterMs = 12000UL;
constexpr uint8_t RecoveryCycles = 3, EraseCycles = 6;
constexpr uint8_t LedPin = 2; // module LED, active low
struct Pattern { uint8_t count, open; };

struct Policy {
  static Action next(Pattern &p) {
    if (p.open || p.count > EraseCycles) p.count = 0; // previous boot was too short to count
    p.open = 1;
    return p.count >= EraseCycles ? Action::Erase : p.count >= RecoveryCycles ? Action::Recovery : Action::None;
  }
};
inline const char *path() { return "/esg-boot-pattern"; }
inline Pattern &current() { static Pattern p{0, 0}; return p; }
inline uint8_t &stage() { static uint8_t s = 2; return s; }
inline void store(const Pattern &p) {
  Esg18::FsMount m; if (!m.ok) return;
  File f = LittleFS.open(path(), "w");
  if (f) { f.write(reinterpret_cast<const uint8_t *>(&p), sizeof(p)); f.close(); }
}
inline void clear() { Esg18::flagClear(path()); stage() = 2; }
inline Action begin() {
  const rst_info *info = ESP.getResetInfoPtr();
  if (!info || info->reason != REASON_DEFAULT_RST) { clear(); return Action::None; }
  Pattern p{0, 0};
  {
    Esg18::FsMount m; if (!m.ok) return Action::None;
    File f = LittleFS.open(path(), "r");
    if (f && (f.size() != sizeof(p) || f.read(reinterpret_cast<uint8_t *>(&p), sizeof(p)) != sizeof(p))) p = Pattern{0, 0};
  }
  const Action action = Policy::next(p);
  if (action == Action::Erase) { clear(); return action; }
  store(p); current() = p; stage() = 0;
  return action;
}
// The LED lights while switching off counts as one cycle.
inline void tick() {
  if (stage() >= 2) return;
  const uint32_t now = millis();
  if (stage() == 0 && now >= CountAfterMs) {
    stage() = 1;
    current().open = 0; ++current().count; store(current());
    pinMode(LedPin, OUTPUT); digitalWrite(LedPin, LOW);
  } else if (now >= CancelAfterMs) {
    digitalWrite(LedPin, HIGH); clear();
  }
}
} // namespace EsgBoot

// Removes everything that was set up. The request is stored first
// and finished at the next start, so a power cut cannot leave half a reset.
// The setup label code and the update version floor stay.
namespace EsgErase {
inline const char *flag() { return "/esg-erase"; }
inline bool request() { return Esg18::flagSet(flag()); }
inline bool runIfRequested() {
  if (!Esg18::flagExists(flag())) return true;
  static const char *const files[] = {
    "/esg-prov20.bin", "/esg-prov20.tmp",
    "/esg-config19.bin", "/esg-config19.tmp", "/esg-config19.bak", // both units
    "/esg-access", "/esg-access-stage", "/esg-access-lock", "/esg-access-lock-stage",
    "/esg-family-grants", "/esg-family-grants-stage",
    "/esg-wifi-backup", "/esg-wifi-backup-stage", "/esg-wifi-backup2", "/esg-wifi-backup2-stage", "/esg-wifi-pending",
    "/esg-events", "/esg-events-stage", "/esg-p06-a.bin", "/esg-p06-b.bin", "/esg-boot-streak",
    "/esg-mode-sync", "/esg-mode-sync-stage", "/esg-mode-sync-bak",
  };
  // Settings from before LittleFS must not come back after an erase.
  EEPROM.begin(1024);
  for (int i = 0; i < 1024; ++i) EEPROM.write(i, 0xff);
  const bool eeprom = EEPROM.end();
  Esg18::FsMount m;
  if (!m.ok || !eeprom) return false;
  for (const char *name : files) if (LittleFS.exists(name) && !LittleFS.remove(name)) return false;
  return LittleFS.remove(flag());
}
} // namespace EsgErase

// Counts crashes soon after starting. After four in a row the unit starts in
// safe mode: only Wi-Fi, the secure server and signed updates run, so a bad
// release can be replaced without USB. Also keeps the lowest memory readings.
namespace EsgHealth {
constexpr uint8_t SafeModeCrashes = 4;
constexpr uint32_t HealthyAfterMs = 60000UL;
struct State { uint8_t crashes = 0; bool safe = false, healthy = false, updated = false; uint32_t minHeap = 0xffffffffUL, minBlock = 0xffffffffUL; };
inline State &state() { static State s; return s; }
inline const char *crashPath() { return "/esg-crashes"; }
inline const char *updatePath() { return "/esg-update-check"; }
inline bool safeMode() { return state().safe; }

// Restart evidence. RTC memory survives restarts but not a power cut; the
// last crash text is also kept in flash. Block 160 stays clear of the area
// the core uses for update commands.
struct RtcLog { uint32_t magic, restarts, uptimeSec; char why[28]; };
constexpr uint32_t RtcBlock = 160, RtcMagic = 0xE5C0B007UL;
inline RtcLog &rtc() { static RtcLog r{}; return r; }
inline String &lastCrash() { static String s; return s; }
inline const char *crashTextPath() { return "/esg-last-crash"; }
inline void saveRtc() { system_rtc_mem_write(RtcBlock, &rtc(), sizeof(RtcLog)); }
inline String ranFor(uint32_t sec) {
  char b[24];
  if (sec >= 3600) snprintf_P(b, sizeof(b), PSTR("%luh %lum"), (unsigned long)(sec / 3600), (unsigned long)(sec % 3600 / 60));
  else snprintf_P(b, sizeof(b), PSTR("%lum %lus"), (unsigned long)(sec / 60), (unsigned long)(sec % 60));
  return String(b);
}
// Use instead of ESP.restart(), so the next start can say why it happened.
inline void restart(const char *why) {
  RtcLog &r = rtc();
  r.magic = RtcMagic; r.uptimeSec = millis() / 1000UL;
  strncpy(r.why, why, sizeof(r.why) - 1); r.why[sizeof(r.why) - 1] = 0;
  saveRtc();
  ESP.restart();
}
// Reads what ended the previous run. Call once, early in setup().
inline void recordRestart(const rst_info *info) {
  RtcLog &r = rtc();
  RtcLog old{};
  system_rtc_mem_read(RtcBlock, &old, sizeof(RtcLog));
  const uint32_t reason = info ? info->reason : uint32_t(REASON_DEFAULT_RST);
  const bool known = old.magic == RtcMagic && reason != REASON_DEFAULT_RST;
  r = known ? old : RtcLog{};
  r.magic = RtcMagic;
  if (known) ++r.restarts;
  const String after = known ? String(String(F(", after ")) + ranFor(old.uptimeSec)) : String();
  char b[96]; b[0] = 0;
  switch (reason) {
    case REASON_EXCEPTION_RST:
      snprintf_P(b, sizeof(b), PSTR("Exception %lu at 0x%08lx, address 0x%08lx"), (unsigned long)info->exccause,
                 (unsigned long)info->epc1, (unsigned long)info->excvaddr); break;
    case REASON_WDT_RST: snprintf_P(b, sizeof(b), PSTR("Hardware watchdog at 0x%08lx"), (unsigned long)info->epc1); break;
    case REASON_SOFT_WDT_RST: snprintf_P(b, sizeof(b), PSTR("Software watchdog at 0x%08lx"), (unsigned long)info->epc1); break;
    case REASON_SOFT_RESTART: snprintf_P(b, sizeof(b), PSTR("Restart by firmware: %s"), known && old.why[0] ? old.why : "reason not recorded"); break;
    case REASON_EXT_SYS_RST: snprintf_P(b, sizeof(b), PSTR("Reset pin (button, programmer or supply dip)")); break;
    default: break; // power on: nothing ended in a fault
  }
  r.why[0] = 0;
  saveRtc();
  Esg18::FsMount m; if (!m.ok) return;
  if (b[0]) {
    lastCrash() = String(b) + after;
    File f = LittleFS.open(crashTextPath(), "w"); if (f) { f.print(lastCrash()); f.close(); }
  } else if (LittleFS.exists(crashTextPath())) {
    File f = LittleFS.open(crashTextPath(), "r"); if (f) { lastCrash() = f.readString(); f.close(); }
  }
  if (lastCrash().length()) { Serial.print(F("[HEALTH] Last restart: ")); Serial.println(lastCrash()); }
}
inline uint32_t restartsSincePowerOn() { return rtc().restarts; }
inline void markUpdateInstalled() { Esg18::flagSet(updatePath()); Esg18::flagClear(crashPath()); }
inline void begin() {
  State &s = state();
  const rst_info *info = ESP.getResetInfoPtr();
  const uint32_t reason = info ? info->reason : uint32_t(REASON_DEFAULT_RST);
  const bool crashed = reason == REASON_WDT_RST || reason == REASON_EXCEPTION_RST || reason == REASON_SOFT_WDT_RST;
  recordRestart(info);
  Esg18::FsMount m; if (!m.ok) return;
  s.updated = LittleFS.exists(updatePath());
  if (LittleFS.exists(crashPath())) { File f = LittleFS.open(crashPath(), "r"); if (f) s.crashes = uint8_t(f.read()); }
  if (crashed) {
    if (s.crashes < 250) ++s.crashes;
    File f = LittleFS.open(crashPath(), "w"); if (f) f.write(s.crashes);
  } else if (reason != REASON_SOFT_RESTART && s.crashes) {
    s.crashes = 0; LittleFS.remove(crashPath());
  }
  s.safe = s.crashes >= SafeModeCrashes;
  if (s.safe) Serial.println(F("[HEALTH] Safe mode after repeated crashes"));
}
inline void sample() {
  State &s = state();
  const uint32_t heap = ESP.getFreeHeap(), block = ESP.getMaxFreeBlockSize();
  if (heap < s.minHeap) s.minHeap = heap;
  if (block < s.minBlock) s.minBlock = block;
}
inline void tick() {
  State &s = state();
  static uint32_t sampledAt = 0;
  if (uint32_t(millis() - sampledAt) >= 1000UL) {
    sampledAt = millis(); sample();
    static uint8_t seconds = 0;
    if (++seconds >= 10) { seconds = 0; rtc().uptimeSec = millis() / 1000UL; saveRtc(); } // time running before a crash
  }
  if (s.healthy || millis() < HealthyAfterMs) return;
  s.healthy = true;
  if (s.safe) return; // stays counted until a new image or a power cycle
  if (s.crashes) { s.crashes = 0; Esg18::flagClear(crashPath()); }
  if (s.updated) { s.updated = false; Esg18::flagClear(updatePath()); Serial.println(F("[HEALTH] New firmware confirmed healthy")); }
}
inline const char *updateState() { return state().updated ? "checking" : "confirmed"; }
} // namespace EsgHealth
