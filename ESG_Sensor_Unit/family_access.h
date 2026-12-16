#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include "storage_atomic.h"

namespace EsgFamily {
template<class Server> bool homeLan(Server &server) {
  if (WiFi.status() != WL_CONNECTED) return false;
  const IPAddress local = WiFi.localIP(), remote = server.client().remoteIP();
  const uint32_t l = static_cast<uint32_t>(local), r = static_cast<uint32_t>(remote), m = static_cast<uint32_t>(WiFi.subnetMask());
  return l && r && m && r != l && remote != WiFi.gatewayIP() && (l & m) == (r & m) && server.client().localIP() == local;
}
inline bool allowed(const String &path) {
  return path == "/" || path == "/status" || path == "/systemsettings" ||
    path == "/arm" || path == "/disarm" || path == "/test" || path == "/stop" ||
    path == "/panic" || path == "/applymode" || path == "/setmode" ||
    path == "/mute" || path == "/unmute" || path == "/estop/toggle" ||
    path == "/nightmode/on" || path == "/nightmode/off" ||
    path == "/testmode/on" || path == "/testmode/off" ||
    path == "/buzzer/on" || path == "/buzzer/off" ||
    path == "/info" || path == "/pause" || path == "/resume";
}
constexpr uint8_t maxGrants = 5;
struct Grants { char keys[maxGrants][33]; };
static Esg18::AtomicRecord<Grants, 0x45534641UL> grantStore(
    "/esg-family-grants", "/esg-family-grants-stage");
static Grants grants{};
static bool loaded = false;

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

inline bool clearGrants() {
  const Grants empty{};
  if (!grantStore.commit(empty)) return false;
  grants = empty;
  loaded = true;
  return true;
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
