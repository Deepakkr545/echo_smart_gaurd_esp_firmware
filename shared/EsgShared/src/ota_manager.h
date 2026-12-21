#pragma once
#include <Arduino.h>
#include <Updater.h>
#include <bearssl/bearssl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "storage_atomic.h"
#include "device_health.h"

namespace Esg09 {
inline bool version(const char *s, uint32_t (&out)[3]) {
  if (!s) return false;
  for (unsigned p = 0; p < 3; p++) {
    if (*s < '0' || *s > '9') return false;
    if (*s == '0' && s[1] >= '0' && s[1] <= '9') return false;
    unsigned digits = 0; uint32_t n = 0;
    while (*s >= '0' && *s <= '9') { if (++digits > 6) return false; n = n * 10 + (*s++ - '0'); }
    out[p] = n;
    if (p < 2) { if (*s != '.') return false; ++s; } else if (*s) return false;
  }
  return true;
}
inline bool newer(const char *candidate, const char *current) {
  uint32_t a[3] = {}, b[3] = {};
  if (!version(candidate, a) || !version(current, b)) return false;
  for (unsigned i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i];
  return false;
}
class MarkerScan {
  char marker[64] = {}; size_t length = 0, matched = 0, limit = 0, seen = 0; unsigned matches = 0;
public:
  bool begin(const char *expected, size_t rawSize) {
    length = strlen(expected); matched = seen = matches = 0; limit = rawSize;
    if (!length || length >= sizeof(marker) || rawSize < length || expected[0] != '[' || strchr(expected + 1, '[')) { length = 0; return false; }
    memcpy(marker, expected, length + 1); return true;
  }
  void feed(const uint8_t *data, size_t size) {
    if (!length) return;
    for (size_t i = 0; i < size && seen < limit; i++, seen++) {
      char c = static_cast<char>(data[i]);
      if (c == marker[matched]) { if (++matched == length) { if (matches < 2) ++matches; matched = 0; } }
      else matched = c == marker[0] ? 1 : 0;
    }
  }
  bool valid() const { return length && seen == limit && matches == 1; }
};
inline bool rsa2048Trailer(const uint8_t *tail) { return tail[0] == 0 && tail[1] == 1 && tail[2] == 0 && tail[3] == 0; }
} // namespace Esg09

namespace EsgMaintenance {
static const char imageIdentity[] PROGMEM = "[ESG09_IMAGE:" ESG_MAINTENANCE_ROLE ":" FIRMWARE_VERSION ":END]";
static Esg09::MarkerScan markerScan;
static String expectedHash, expectedVersion;
static size_t expectedSize = 0, written = 0;
static unsigned long opened = 0, started = 0;
static bool armed = false, active = false, complete = false, failed = false, staged = false;
static br_sha256_context digest;
static constexpr size_t tailSize = 4;
static uint8_t imageTail[tailSize];
struct VersionFloor { char text[24]; };
static Esg18::AtomicRecord<VersionFloor, 0x45534656UL> versionFloor(
    "/esg-ota-floor", "/esg-ota-floor-stage");

// True from the approval until the upload has ended.
static bool uploadExpected() { return armed || active; }
static bool hex64(const String &s) {
  if (s.length() != 64) return false;
  for (unsigned i = 0; i < 64; i++) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return false;
  return true;
}
static bool authorize(const String &line, const char *version, bool safe) {
  if (active || staged || !line.startsWith("OTAARM:")) return false;
  armed = false;
  if (!safe) return false;
  int first = line.indexOf(':', 7), second = line.indexOf(':', first + 1);
  if (first < 0 || second < 0) return false;
  String hash = line.substring(7, first), sizeText = line.substring(first + 1, second), target = line.substring(second + 1);
  if (!hex64(hash) || sizeText.length() == 0 || sizeText.length() > 7 || !Esg09::newer(target.c_str(), version)) return false;
  for (unsigned i = 0; i < sizeText.length(); i++) if (sizeText[i] < '0' || sizeText[i] > '9') return false;
  unsigned long size = sizeText.toInt();
  if (size < 1024 || size > 2097152UL || size > ESP.getFreeSketchSpace()) return false;
  VersionFloor floor{};
  const auto status = versionFloor.read(floor);
  if (status == Esg18::ReadResult::Valid) {
    if (!memchr(floor.text, 0, sizeof(floor.text)) ||
        !Esg09::newer(target.c_str(), floor.text)) return false;
  } else if (status != Esg18::ReadResult::Missing) {
    return false;
  }
  if (status == Esg18::ReadResult::Missing || Esg09::newer(version, floor.text)) {
    if (strlen(version) >= sizeof(floor.text)) return false;
    floor = VersionFloor{};
    strcpy(floor.text, version);
    if (!versionFloor.commit(floor)) return false;
  }
  expectedHash = hash; expectedVersion = target; expectedSize = size; opened = millis(); armed = true; return true;
}
static void abortUpload() {
  if (active && Update.isRunning() && !Update.isFinished()) { (void)Update.end(false); }
  active = false; complete = false; failed = true;
}
static String hashHex() {
  uint8_t bytes[32]; br_sha256_out(&digest, bytes); String result; result.reserve(64);
  const char *hex = "0123456789abcdef";
  for (int i = 0; i < 32; i++) { result += hex[bytes[i] >> 4]; result += hex[bytes[i] & 15]; }
  return result;
}
template<class Server, class Safe, class Auth>
static void registerRoute(Server &server, Safe safe, Auth auth) {
  server.on(F("/esg/maintenance/approval"), HTTP_POST, [&server, safe, auth]() {
    if (!auth() || !safe() || server.args() != 3 || !server.hasArg("sha256") || !server.hasArg("size") || !server.hasArg("version")) { server.send(403, F("text/plain"), F("Maintenance unavailable")); return; }
    const String command = String(F("OTAARM:")) + server.arg("sha256") + ":" + server.arg("size") + ":" + server.arg("version");
    if (!authorize(command, FIRMWARE_VERSION, true)) { server.send(400, F("text/plain"), F("Image approval rejected")); return; }
    server.send(200, F("text/plain"), F("OTA_ARMED"));
  });
  server.on(F("/esg/maintenance/reboot"), HTTP_POST, [&server, safe, auth]() {
    if (!auth() || !safe() || !staged) { server.send(403, F("text/plain"), F("Reboot unavailable")); return; }
    server.send(200, F("text/plain"), F("SIGNED_IMAGE_REBOOTING")); delay(150); EsgHealth::restart("firmware update");
  });
  server.on(F("/esg/maintenance/approval"), HTTP_GET, [&server, safe, auth]() {
    if (!auth() || !safe() || !armed || active || staged || millis() - opened > 120000UL ||
        server.arg("sha256") != expectedHash || server.arg("size") != String(expectedSize)) {
      server.send(403, F("text/plain"), F("Wireless approval required")); return;
    }
    server.send(200, F("text/plain"), F("OTA_ARMED"));
  });
  server.on(F("/esg/maintenance/update"), HTTP_POST, [&server, safe, auth]() {
    if (!auth() || !safe() || !active || !complete || failed || written != expectedSize ||
        millis() - started > 180000UL || hashHex() != expectedHash ||
        !markerScan.valid() || !Esg09::rsa2048Trailer(imageTail)) {
      abortUpload(); server.send(403, F("text/plain"), F("Maintenance upload rejected")); return;
    }
    if (Update.write(imageTail, tailSize) != tailSize) {
      abortUpload(); server.send(422, F("text/plain"), F("Final image write failed")); return;
    }
    active = false; complete = false;
    if (!Update.end(false)) { failed = true; server.send(422, F("text/plain"), F("Signed image verification failed")); return; }
    staged = true;
    EsgHealth::markUpdateInstalled();
    VersionFloor accepted{};
    if (expectedVersion.length() >= sizeof(accepted.text)) {
      server.send(500, F("text/plain"), F("Image staged; version record invalid")); return;
    }
    expectedVersion.toCharArray(accepted.text, sizeof(accepted.text));
    if (!versionFloor.commit(accepted)) {
      server.send(500, F("text/plain"), F("Image staged; version record could not be persisted")); return;
    }
    server.send(200, F("text/plain"), F("SIGNED_IMAGE_STAGED_REBOOT_REQUIRED"));
  }, [&server, safe, auth]() {
    auto &upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      if (active) { abortUpload(); return; }
      complete = false; failed = true;
      if (!armed || staged || millis() - opened > 120000UL || !safe() || !auth() || upload.name != "image") return;
      armed = false; written = 0; started = millis(); br_sha256_init(&digest);
      const String marker = String(F("[ESG09_IMAGE:" ESG_MAINTENANCE_ROLE ":")) + expectedVersion + F(":END]");
      if (expectedSize <= 260 || !markerScan.begin(marker.c_str(), expectedSize - 260)) return;
      if (!Update.begin(expectedSize, U_FLASH)) return;
      active = true; failed = false;
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      if (!active || failed) return;
      if (!safe() || millis() - started > 180000UL || upload.currentSize > expectedSize - written) { abortUpload(); return; }
      br_sha256_update(&digest, upload.buf, upload.currentSize);
      markerScan.feed(upload.buf, upload.currentSize);
      const size_t bodyLimit = expectedSize - tailSize;
      const size_t bodyRemaining = written < bodyLimit ? bodyLimit - written : 0;
      const size_t bodyCount = upload.currentSize < bodyRemaining ? upload.currentSize : bodyRemaining;
      if (bodyCount && Update.write(upload.buf, bodyCount) != bodyCount) { abortUpload(); return; }
      const size_t tailCount = upload.currentSize - bodyCount;
      if (tailCount) {
        const size_t tailOffset = written + bodyCount - bodyLimit;
        if (tailOffset >= tailSize || tailCount > tailSize - tailOffset) { abortUpload(); return; }
        memcpy(imageTail + tailOffset, upload.buf + bodyCount, tailCount);
      }
      written += upload.currentSize; yield();
    } else if (upload.status == UPLOAD_FILE_END) {
      if (active && !failed && written == expectedSize) complete = true; else abortUpload();
    } else if (upload.status == UPLOAD_FILE_ABORTED) { abortUpload(); }
  });
}
static void tick(bool safe) {
  static bool recorded = false;
  static uint32_t floorAttemptedAt = 0;
  const uint32_t now = millis();
  if (safe && !recorded && now >= 12000UL &&
      (!floorAttemptedAt || uint32_t(now - floorAttemptedAt) >= 60000UL)) {
    floorAttemptedAt = now;
    VersionFloor floor{};
    const auto state = versionFloor.read(floor);
    if (state == Esg18::ReadResult::Missing ||
        (state == Esg18::ReadResult::Valid && memchr(floor.text, 0, sizeof(floor.text)))) {
      if (state == Esg18::ReadResult::Valid && !Esg09::newer(FIRMWARE_VERSION, floor.text)) {
        recorded = true;
      } else if (strlen(FIRMWARE_VERSION) < sizeof(floor.text)) {
        floor = VersionFloor{};
        strcpy(floor.text, FIRMWARE_VERSION);
        recorded = versionFloor.commit(floor);
        if (!recorded) Serial.println(F("[OTA] Could not persist running version floor"));
      }
    }
  }
  if (armed && (!safe || millis() - opened > 120000UL)) armed = false;
  if (active && (!safe || millis() - started > 180000UL)) abortUpload();
}
} // namespace EsgMaintenance
