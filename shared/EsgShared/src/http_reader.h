#pragma once
#include <memory>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// Reads one HTTP answer byte by byte, as it arrives. A body that is larger than
// the limit is read to its end, so the connection stays usable, but only its
// start is kept.
namespace EsgHttp {
inline char lower(char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; }
class Reader {
public:
  enum class State : uint8_t { Status, Headers, Body, Done, Bad };
  void begin(size_t keep) { *this = Reader(); cap = keep; }
  void feed(char c) {
    if (state == State::Done || state == State::Bad) return;
    if (state == State::Body) {
      if (got < cap) { body[got] = c; body[got + 1] = 0; }
      if (++got == length) state = State::Done;
      return;
    }
    if (++meta > 8192) { state = State::Bad; return; }
    if (c == '\n') { if (used && line[used - 1] == '\r') --used; line[used] = 0; finishLine(); used = 0; return; }
    if (used < sizeof(line) - 1) line[used++] = c; // the headers that matter are short
  }
  bool finished() const { return state == State::Done || state == State::Bad; }
  bool valid() const { return state == State::Done; }
  bool truncated() const { return length > cap; }
  bool closing() const { return close; }       // the server ends the connection
  uint16_t status() const { return code; }
  const char *text() const { return body ? body.get() : ""; }
  size_t size() const { return got < cap ? got : cap; }
private:
  static bool digit(char c) { return c >= '0' && c <= '9'; }
  // The value when the line is this header, otherwise null. name is in lower case.
  const char *header(const char *name) const {
    size_t i = 0;
    for (; name[i]; ++i) if (lower(line[i]) != name[i]) return nullptr;
    if (line[i] != ':') return nullptr;
    const char *v = line + i + 1;
    while (*v == ' ' || *v == '\t') ++v;
    return v;
  }
  void finishLine() {
    if (state == State::Status) {
      if ((strncmp(line, "HTTP/1.1 ", 9) && strncmp(line, "HTTP/1.0 ", 9)) || !digit(line[9]) || !digit(line[10]) || !digit(line[11]) || digit(line[12])) { state = State::Bad; return; }
      code = uint16_t((line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0'));
      close = line[7] == '0';
      state = State::Headers;
      return;
    }
    if (!line[0]) {
      if (!haveLength) { state = State::Bad; return; }
      if (!length) { state = State::Done; return; }
      const size_t keep = length < cap ? length : cap;
      body.reset(new (std::nothrow) char[keep + 1]);
      if (!body) { state = State::Bad; return; }
      body[0] = 0; state = State::Body;
      return;
    }
    if (header("transfer-encoding")) { state = State::Bad; return; } // not used by the Bot API
    if (const char *v = header("connection")) { if (lower(*v) == 'c') close = true; return; }
    if (const char *v = header("content-length")) {
      if (haveLength || !digit(*v)) { state = State::Bad; return; }
      for (; digit(*v); ++v) { length = length * 10 + size_t(*v - '0'); if (length > 200000UL) { state = State::Bad; return; } }
      if (*v && *v != ' ') { state = State::Bad; return; }
      haveLength = true;
    }
  }
  State state = State::Status;
  bool close = false, haveLength = false;
  uint16_t code = 0;
  uint8_t used = 0;
  char line[64] = {};
  size_t meta = 0, length = 0, got = 0, cap = 0;
  std::unique_ptr<char[]> body;
};
} // namespace EsgHttp
