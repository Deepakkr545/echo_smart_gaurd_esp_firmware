#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>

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
    path == "/buzzer/on" || path == "/buzzer/off";
}
inline const char *token() {
  static char value[33] = {0};
  if (!value[0]) {
    uint8_t raw[16]; ESP.random(raw, sizeof(raw));
    const char h[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(raw); ++i) { value[2 * i] = h[raw[i] >> 4]; value[2 * i + 1] = h[raw[i] & 15]; }
  }
  return value;
}
} // namespace EsgFamily
