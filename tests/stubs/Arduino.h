#pragma once
// Just enough of the ESP8266 core to run the firmware's own logic on a PC.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <strings.h>
#define PROGMEM
#define F(x) x
#define PSTR(x) x
#define FPSTR(x) x
#define IRAM_ATTR
typedef const char *PGM_P;
class __FlashStringHelper;
#define HEX 16
#define LOW 0
#define HIGH 1
#define OUTPUT 1
inline uint32_t fakeMillis = 1;
inline uint32_t millis() { return fakeMillis; }
inline void delay(uint32_t ms) { fakeMillis += ms; }
inline void yield() {}
inline void pinMode(int, int) {}
inline void digitalWrite(int, int) {}
#define strstr_P strstr
struct String : std::string {
  using std::string::string;
  String() {}
  String(const std::string &s) : std::string(s) {}
  String(char c) : std::string(1, c) {}
  explicit String(int v) : std::string(std::to_string(v)) {}
  explicit String(unsigned long v) : std::string(std::to_string(v)) {}
  bool reserve(size_t n) { std::string::reserve(n); return true; }
  int indexOf(char c, int from = 0) const { const auto p = find(c, from); return p == npos ? -1 : int(p); }
  String substring(size_t a) const { return a > size() ? String() : String(substr(a)); }
  String substring(size_t a, size_t b) const { return a > size() ? String() : String(substr(a, b - a)); }
  bool startsWith(const String &s) const { return compare(0, s.size(), s) == 0; }
};
struct FakeSerial { template<class... A> void printf(const char *, A...) {} template<class... A> void printf_P(const char *, A...) {} template<class T> void println(T) {} template<class T> void print(T) {} };
inline FakeSerial Serial;
struct rst_info { uint32_t reason, exccause = 0, epc1 = 0, epc2 = 0, epc3 = 0, excvaddr = 0, depc = 0; };
#define snprintf_P snprintf
inline uint8_t fakeRtc[512];
inline bool system_rtc_mem_read(uint8_t block, void *p, uint16_t n) { memcpy(p, fakeRtc + (block - 64) * 4, n); return true; }
inline bool system_rtc_mem_write(uint8_t block, const void *p, uint16_t n) { memcpy(fakeRtc + (block - 64) * 4, p, n); return true; }
enum { REASON_DEFAULT_RST = 0, REASON_WDT_RST, REASON_EXCEPTION_RST, REASON_SOFT_WDT_RST, REASON_SOFT_RESTART, REASON_DEEP_SLEEP_AWAKE, REASON_EXT_SYS_RST };
struct FakeEsp {
  rst_info reset{0};
  uint32_t getFlashChipRealSize() { return 4UL << 20; }
  uint32_t getFlashChipSize() { return 4UL << 20; }
  uint32_t getFreeHeap() { return 30000; }
  uint32_t getMaxFreeBlockSize() { return 20000; }
  const rst_info *getResetInfoPtr() { return &reset; }
  void random(uint8_t *p, size_t n) { while (n--) *p++ = uint8_t(rand()); }
  void restart() {}
};
inline FakeEsp ESP;
