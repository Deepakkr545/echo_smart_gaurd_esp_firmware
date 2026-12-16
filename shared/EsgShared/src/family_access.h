#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include "storage_atomic.h"
#include "esg_identity_protocol.h"

namespace EsgFamily {
template<class Server> bool homeLan(Server &server) {
  if (WiFi.status() != WL_CONNECTED) return false;
  const IPAddress local = WiFi.localIP(), remote = server.client().remoteIP();
  const uint32_t l = static_cast<uint32_t>(local), r = static_cast<uint32_t>(remote), m = static_cast<uint32_t>(WiFi.subnetMask());
  return l && r && m && r != l && remote != WiFi.gatewayIP() && (l & m) == (r & m) && server.client().localIP() == local;
}
// Everyday controls. Setup, login, linking, reset and updates stay owner-only.
// A path that a unit does not serve is answered "not found" anyway.
inline bool allowed(const String &path) {
  static const char paths[] PROGMEM =
    "|/|/status|/info|/systemsettings|/arm|/disarm|/test|/stop|/panic|/applymode|/setmode"
    "|/mute|/unmute|/estop/on|/estop/off|/nightmode/on|/nightmode/off|/testmode/on|/testmode/off"
    "|/buzzer/on|/buzzer/off|/pause|/resume|";
  const String key = String('|') + path + '|';
  return path.indexOf('|') < 0 && strstr_P(paths, key.c_str()) != nullptr;
}
constexpr uint8_t maxGrants = 5;
struct Grants { char keys[maxGrants][33]; };
inline Esg18::AtomicRecord<Grants, 0x45534641UL> grantStore(
    "/esg-family-grants", "/esg-family-grants-stage");
inline Grants grants{};
inline bool loaded = false;

inline bool load() {
  if (loaded) return true;
  const auto result = grantStore.read(grants);
  loaded = result == Esg18::ReadResult::Valid || result == Esg18::ReadResult::Missing;
  return loaded;
}

template<class Server> bool authenticated(Server &server) {
  if (!load()) return false;
  for (const auto &key : grants.keys) {
    if (key[0] && key[32] == 0 && server.authenticate("esg-family", key)) return true;
  }
  return false;
}

// A family phone may read the alarm state in the background. Its key comes
// from its own grant, so revoking the grant ends this too.
inline bool alarmSigner(const String &query, const String &proof, uint8_t (&key)[32]) {
  if (!load()) return false;
  for (const auto &grant : grants.keys) {
    if (!grant[0] || grant[32]) continue;
    const String seed = String("esg-family-alarm-v1:") + grant;
    br_sha256_context ctx; br_sha256_init(&ctx); br_sha256_update(&ctx, seed.c_str(), seed.length()); br_sha256_out(&ctx, key);
    if (EsgIdentity::equalMac(proof, EsgIdentity::signWith(key, sizeof(key), query))) return true;
  }
  return false;
}

template<class Server> void manage(Server &server) {
  if (!load()) { server.send(503, "text/plain", "Family storage unavailable"); return; }
  const String slotText = server.arg("slot");
  if (server.args() != 1 || slotText.length() != 1 ||
      slotText[0] < '1' || slotText[0] > '0' + maxGrants) {
    server.send(400, "text/plain", "Choose a slot from 1 to 5"); return;
  }
  const uint8_t slot = slotText[0] - '1';
  Grants next = grants;
  auto &key = next.keys[slot];
  memset(key, 0, sizeof(key));
  const bool issue = server.uri() == "/pair/family/issue";
  if (issue) {
    uint8_t raw[16]; ESP.random(raw, sizeof(raw));
    const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(raw); ++i) {
      key[2 * i] = hex[raw[i] >> 4];
      key[2 * i + 1] = hex[raw[i] & 15];
    }
  }
  if (!grantStore.commit(next)) { server.send(503, "text/plain", "Family update not persisted"); return; }
  grants = next;
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "text/plain", issue ? String(key) : String("REVOKED"));
}
} // namespace EsgFamily
