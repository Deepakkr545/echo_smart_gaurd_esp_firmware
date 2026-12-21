#pragma once
#include "Arduino.h"
#include <map>
#include <memory>
#include <vector>
// An in-memory file system that can lose power after any write or rename.
struct LittleFSConfig { void setAutoFormat(bool) {} };
struct FakeFs {
  std::map<std::string, std::vector<uint8_t>> files;
  int stepsLeft = -1; // -1 = never fails
  bool available = true;
  struct PowerLost {};
  void step() { if (stepsLeft == 0) throw PowerLost{}; if (stepsLeft > 0) --stepsLeft; }
  bool setConfig(const LittleFSConfig &) { return true; }
  bool begin() { return available; }
  void end() {}
  bool exists(const char *n) { return files.count(n); }
  bool remove(const char *n) { step(); return files.erase(n) > 0; }
  bool rename(const char *a, const char *b) { step(); if (!files.count(a)) return false; files[b] = files[a]; files.erase(a); return true; }
  struct File open(const char *name, const char *mode);
};
inline FakeFs LittleFS;
struct File {
  std::string name; size_t at = 0; bool good = false;
  explicit operator bool() const { return good; }
  std::vector<uint8_t> &data() { return LittleFS.files[name]; }
  size_t size() { return data().size(); }
  size_t read(uint8_t *p, size_t n) { n = std::min(n, size() - at); memcpy(p, data().data() + at, n); at += n; return n; }
  int read() { uint8_t b; return read(&b, 1) == 1 ? b : -1; }
  size_t write(const uint8_t *p, size_t n) { LittleFS.step(); data().insert(data().end(), p, p + n); return n; }
  size_t write(uint8_t b) { return write(&b, 1); }
  size_t print(const std::string &t) { return write(reinterpret_cast<const uint8_t *>(t.data()), t.size()); }
  String readString() { std::string t(data().begin() + at, data().end()); at = size(); return String(t); }
  void flush() {}
  void close() {}
};
inline File FakeFs::open(const char *name, const char *mode) {
  File f; f.name = name;
  if (*mode == 'w') { step(); files[name].clear(); f.good = true; } else f.good = files.count(name);
  return f;
}
