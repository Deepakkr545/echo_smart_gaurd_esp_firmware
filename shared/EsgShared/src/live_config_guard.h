#pragma once
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

namespace Esg17 {
// Scope-limited live configuration rollback without partial struct mutation.
template<class T> class LiveConfigGuard {
  static_assert(std::is_trivially_copyable<T>::value, "Configuration must be POD-like");
  T &live;
  std::unique_ptr<T> before;
  bool accepted = false;
public:
  explicit LiveConfigGuard(T &value) : live(value), before(new(std::nothrow) T) {
    if (before) std::memcpy(before.get(), &live, sizeof(T));
  }
  LiveConfigGuard(const LiveConfigGuard &) = delete;
  LiveConfigGuard &operator=(const LiveConfigGuard &) = delete;
  bool ready() const { return bool(before); }
  void commit() { accepted = true; }
  ~LiveConfigGuard() {
    if (!before) return;
    if (!accepted) std::memcpy(&live, before.get(), sizeof(T));
    volatile unsigned char *p = reinterpret_cast<volatile unsigned char *>(before.get());
    for (size_t i = 0; i < sizeof(T); ++i) p[i] = 0;
  }
};
template<class S> bool cleanText(const S &s) {
  for (size_t i = 0; i < s.length(); ++i) {
    const unsigned char c = s[i];
    if (c < 32 || c == 127) return false;
  }
  return true;
}
} // namespace Esg17
