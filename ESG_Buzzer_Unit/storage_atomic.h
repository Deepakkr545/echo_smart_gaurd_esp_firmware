#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <cstring>
#include <math.h>
#include <memory>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace Esg06 {
inline uint32_t journalCrc32(const void *data, size_t size, uint32_t crc = 0xffffffffUL) {
  const uint8_t *p = static_cast<const uint8_t *>(data);
  while (size--) { crc ^= *p++; for (unsigned i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xedb88320UL & (0U - (crc & 1U))); }
  return crc;
}
inline bool newerGeneration(uint32_t a, uint32_t b) { return a != b && uint32_t(a - b) < 0x80000000UL; }
template<size_t N> inline bool legacyText(const char (&v)[N]) { return memchr(v, 0, N) != nullptr; }
template<size_t N, size_t M> inline bool legacyText(const char (&v)[N][M]) {
  for (size_t i = 0; i < N; ++i) if (!legacyText(v[i])) return false;
  return true;
}
inline bool legacyFlag(const bool &v) { return *reinterpret_cast<const uint8_t *>(&v) <= 1; }
inline bool legacyDistance(float v) { return isfinite(v) && v >= 2.0f && v <= 450.0f; }
inline bool legacyMagic(const char (&v)[4], const char *expected) {
  return expected && strlen(expected) == 4 && memcmp(v, expected, 4) == 0;
}
inline bool legacyMode(const char *v) {
  return strcmp(v, "off") == 0 || strcmp(v, "home") == 0 || strcmp(v, "red_alert") == 0 || strcmp(v, "test") == 0;
}

template<class T, uint32_t Magic> class Journal {
  struct Header { uint32_t magic, size, generation, crc; };
  bool unavailable = false;
  const char *path(int slot) const { return slot == 0 ? "/esg-p06-a.bin" : "/esg-p06-b.bin"; }
  bool mount() {
    if (unavailable) return false;
    if (ESP.getFlashChipRealSize() != ESP.getFlashChipSize() || ESP.getFlashChipSize() < 4UL * 1024UL * 1024UL) {
      unavailable = true; return false;
    }
    LittleFSConfig config; config.setAutoFormat(false);
    if (!LittleFS.setConfig(config) || !LittleFS.begin()) { unavailable = true; return false; }
    return true;
  }
  uint32_t digest(const Header &h, const T &v) const {
    return journalCrc32(&v, sizeof(v), journalCrc32(&h, offsetof(Header, crc))) ^ 0xffffffffUL;
  }
  bool readSlot(int slot, T &v, Header &h) {
    File f = LittleFS.open(path(slot), "r");
    if (!f || f.size() != sizeof(h) + sizeof(v)) return false;
    if (f.read(reinterpret_cast<uint8_t *>(&h), sizeof(h)) != sizeof(h) || h.magic != Magic || h.size != sizeof(T)) return false;
    if (f.read(reinterpret_cast<uint8_t *>(&v), sizeof(v)) != sizeof(v)) return false;
    return h.crc == digest(h, v);
  }
  int latest(T &v, Header &h) {
    Header a{}, b{}; bool va = readSlot(0, v, a);
    std::unique_ptr<T> other(new(std::nothrow) T{});
    if (!other) return -2;
    bool vb = readSlot(1, *other, b);
    if (vb && (!va || newerGeneration(b.generation, a.generation))) { v = *other; h = b; return 1; }
    if (va) { h = a; return 0; }
    return -1;
  }
public:
  bool recover(T &v) {
    if (!mount()) return false;
    Header h{}; int slot = latest(v, h); LittleFS.end(); return slot >= 0;
  }
};
} // namespace Esg06

namespace Esg18 {
enum class ReadResult { Valid, Missing, Unavailable, Corrupt };
template<class T, uint32_t Magic> class AtomicRecord {
  struct Header { uint32_t magic, size, generation, crc; };
  const char *committed;
  const char *stage;
  struct Mount {
    bool ok = false;
    Mount() {
      if (ESP.getFlashChipRealSize() != ESP.getFlashChipSize() || ESP.getFlashChipSize() < 4UL * 1024UL * 1024UL) return;
      LittleFSConfig cfg; cfg.setAutoFormat(false);
      ok = LittleFS.setConfig(cfg) && LittleFS.begin();
    }
    ~Mount() { if (ok) LittleFS.end(); }
  };
  static uint32_t digest(const Header &h, const T &v) {
    return Esg06::journalCrc32(&v, sizeof(T), Esg06::journalCrc32(&h, offsetof(Header, crc))) ^ 0xffffffffUL;
  }
  static ReadResult readFile(const char *name, T &v, Header &h) {
    if (!LittleFS.exists(name)) return ReadResult::Missing;
    File f = LittleFS.open(name, "r");
    if (!f) return ReadResult::Unavailable;
    if (f.size() != sizeof(h) + sizeof(v) || f.read(reinterpret_cast<uint8_t *>(&h), sizeof(h)) != sizeof(h) ||
        h.magic != Magic || h.size != sizeof(T) || f.read(reinterpret_cast<uint8_t *>(&v), sizeof(v)) != sizeof(v) || h.crc != digest(h, v))
      return ReadResult::Corrupt;
    return ReadResult::Valid;
  }
public:
  AtomicRecord(const char *name, const char *tmp) : committed(name), stage(tmp) {}
  ReadResult read(T &v) { Mount m; if (!m.ok) return ReadResult::Unavailable; Header h{}; return readFile(committed, v, h); }
  bool commit(const T &v) {
    Mount m; if (!m.ok) return false;
    std::unique_ptr<T> scratch(new(std::nothrow) T{}); if (!scratch) return false;
    Header previous{}; const auto status = readFile(committed, *scratch, previous);
    if (status != ReadResult::Valid && status != ReadResult::Missing) return false;
    if (status == ReadResult::Valid && memcmp(scratch.get(), &v, sizeof(T)) == 0) return true;
    Header h{Magic, static_cast<uint32_t>(sizeof(T)), status == ReadResult::Valid ? previous.generation + 1U : 1U, 0};
    h.crc = digest(h, v);
    File f = LittleFS.open(stage, "w");
    if (!f) return false;
    const bool written = f.write(reinterpret_cast<const uint8_t *>(&h), sizeof(h)) == sizeof(h) &&
                         f.write(reinterpret_cast<const uint8_t *>(&v), sizeof(v)) == sizeof(v);
    f.flush(); f.close();
    Header checked{};
    if (!written || readFile(stage, *scratch, checked) != ReadResult::Valid || checked.generation != h.generation ||
        memcmp(scratch.get(), &v, sizeof(T)) != 0) return false;
    return LittleFS.rename(stage, committed);
  }
};

struct FsMount {
  bool ok = false;
  FsMount() {
    if (ESP.getFlashChipRealSize() != ESP.getFlashChipSize() || ESP.getFlashChipSize() < 4UL * 1024UL * 1024UL) return;
    LittleFSConfig cfg; cfg.setAutoFormat(false);
    ok = LittleFS.setConfig(cfg) && LittleFS.begin();
  }
  ~FsMount() { if (ok) LittleFS.end(); }
};

inline bool flagExists(const char *path) {
  FsMount m; return m.ok && LittleFS.exists(path);
}
inline bool flagSet(const char *path) {
  FsMount m;
  if (!m.ok) return false;
  File f = LittleFS.open(path, "w");
  if (!f) return false;
  const bool written = f.write((uint8_t)1) == 1;
  f.flush();
  f.close();
  File checked = LittleFS.open(path, "r");
  return written && checked && checked.size() == 1 && checked.read() == 1;
}
inline void flagClear(const char *path) {
  FsMount m; if (m.ok && LittleFS.exists(path)) LittleFS.remove(path);
}
struct WifiBackup { char ssid[32], password[64]; };
inline AtomicRecord<WifiBackup, 0x45535742UL> &wifiBackupStore() {
  static AtomicRecord<WifiBackup, 0x45535742UL> record(
      "/esg-wifi-backup", "/esg-wifi-backup-stage");
  return record;
}
inline bool stageWifi(const char *previousSsid, const char *previousPassword) {
  WifiBackup backup{};
  strncpy(backup.ssid, previousSsid, sizeof(backup.ssid) - 1);
  strncpy(backup.password, previousPassword, sizeof(backup.password) - 1);
  return wifiBackupStore().commit(backup) && flagSet("/esg-wifi-pending");
}
inline bool readWifiBackup(WifiBackup &backup) {
  return wifiBackupStore().read(backup) == ReadResult::Valid &&
      backup.ssid[0] && memchr(backup.ssid, 0, sizeof(backup.ssid)) &&
      memchr(backup.password, 0, sizeof(backup.password));
}
inline bool clearWifiBackup() {
  return wifiBackupStore().commit(WifiBackup{});
}

inline bool checkBootStreak(const char *path = "/esg-boot-streak") {
  FsMount m; if (!m.ok) return false;
  uint8_t streak = 0;
  if (LittleFS.exists(path)) {
    File f = LittleFS.open(path, "r");
    if (f) { streak = (uint8_t)f.read(); f.close(); }
  }
  if (streak >= 2) {
    LittleFS.remove(path);
    return true;
  }
  File f = LittleFS.open(path, "w");
  if (f) { f.write((uint8_t)(streak + 1)); f.close(); }
  return false;
}
} // namespace Esg18
