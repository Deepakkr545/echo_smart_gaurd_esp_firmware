#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <cstring>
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
template<size_t N> inline bool validText(const char (&v)[N]) { return memchr(v, 0, N) != nullptr; }
template<size_t N, size_t M> inline bool validText(const char (&v)[N][M]) {
  for (size_t i = 0; i < N; ++i) if (!validText(v[i])) return false;
  return true;
}
} // namespace Esg06

namespace Esg18 {
enum class ReadResult { Valid, Missing, Unavailable, Corrupt };

struct FsMount {
  bool ok = false;
  FsMount() {
    if (ESP.getFlashChipRealSize() != ESP.getFlashChipSize() || ESP.getFlashChipSize() < 4UL * 1024UL * 1024UL) return;
    LittleFSConfig cfg; cfg.setAutoFormat(false);
    ok = LittleFS.setConfig(cfg) && LittleFS.begin();
  }
  ~FsMount() { if (ok) LittleFS.end(); }
};

// A checksummed record that is replaced atomically. With a backup name the
// previous good copy is kept, so one damaged file never loses the settings.
// Records holding revocable secrets must not use a backup.
template<class T, uint32_t Magic> class AtomicRecord {
  struct Header { uint32_t magic, size, generation, crc; };
  const char *committed;
  const char *stage;
  const char *backup;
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
  bool tryCommit(const T &v) {
    FsMount m; if (!m.ok) return false;
    std::unique_ptr<T> scratch(new(std::nothrow) T{}); if (!scratch) return false;
    Header previous{}; const auto status = readFile(committed, *scratch, previous);
    if (status == ReadResult::Unavailable) return false;
    if (status == ReadResult::Valid && memcmp(scratch.get(), &v, sizeof(T)) == 0) return true;
    uint32_t generation = status == ReadResult::Valid ? previous.generation + 1U : 1U;
    if (status != ReadResult::Valid && backup) {
      Header older{};
      if (readFile(backup, *scratch, older) == ReadResult::Valid) generation = older.generation + 2U;
    }
    Header h{Magic, static_cast<uint32_t>(sizeof(T)), generation, 0};
    h.crc = digest(h, v);
    File f = LittleFS.open(stage, "w");
    if (!f) return false;
    const bool written = f.write(reinterpret_cast<const uint8_t *>(&h), sizeof(h)) == sizeof(h) &&
                         f.write(reinterpret_cast<const uint8_t *>(&v), sizeof(v)) == sizeof(v);
    f.flush(); f.close();
    Header checked{};
    if (!written || readFile(stage, *scratch, checked) != ReadResult::Valid || checked.generation != h.generation ||
        memcmp(scratch.get(), &v, sizeof(T)) != 0) return false;
    // If power fails between these renames, read() finds the verified stage file.
    if (backup && status == ReadResult::Valid && !LittleFS.rename(committed, backup)) return false;
    return LittleFS.rename(stage, committed);
  }
public:
  AtomicRecord(const char *name, const char *tmp, const char *previous = nullptr)
      : committed(name), stage(tmp), backup(previous) {}
  ReadResult read(T &v) {
    FsMount m; if (!m.ok) return ReadResult::Unavailable;
    Header h{};
    const ReadResult main = readFile(committed, v, h);
    if (main == ReadResult::Valid || main == ReadResult::Unavailable || !backup) return main;
    Header staged{}, older{};
    const bool stageOk = readFile(stage, v, staged) == ReadResult::Valid;
    const bool backupOk = readFile(backup, v, older) == ReadResult::Valid;
    if (stageOk && (!backupOk || int32_t(staged.generation - older.generation) > 0))
      return readFile(stage, v, staged);
    return backupOk ? ReadResult::Valid : main;
  }
  // A busy file system or a short memory dip must not become a permanent lock.
  bool commit(const T &v) {
    for (uint8_t attempt = 0; attempt < 2; ++attempt) {
      if (tryCommit(v)) return true;
      yield();
    }
    return false;
  }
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
struct WifiBackup { char ssid[33], password[64]; };
inline AtomicRecord<WifiBackup, 0x45535742UL> &wifiBackupStore() {
  static AtomicRecord<WifiBackup, 0x45535742UL> record(
      "/esg-wifi-backup2", "/esg-wifi-backup2-stage");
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

} // namespace Esg18
