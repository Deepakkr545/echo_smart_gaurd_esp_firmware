#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>

namespace Esg06 {
template<class Server> bool browserRequestAllowed(Server &s, const String &localIp) {
  const String site = s.header("Sec-Fetch-Site");
  if (site.length() && site != "same-origin") return false;
  const String origin = s.header("Origin"), ref = s.header("Referer");
  const String expected = "https://" + localIp;
  if (origin.length() && origin != expected && origin != expected + ":443") return false;
  if (ref.length() && !ref.startsWith(expected + "/") && !ref.startsWith(expected + ":443/")) return false;
  return true;
}
template<class Server> bool mutationAllowed(Server &s, const String &localIp) {
  return s.header("X-ESG-Intent") == "1" && browserRequestAllowed(s, localIp);
}
// Unprivileged state-change LAN wakeup ping (port 42175). Never carries commands or secrets.
inline void broadcastStateHint(bool ap) {
  static unsigned long lastSent = 0;
  const unsigned long now = millis();
  if (ap || WiFi.status() != WL_CONNECTED || now - lastSent < 150UL ||
      ESP.getFreeHeap() < 9500UL) return;
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask == 0xffffffffUL) return;
  lastSent = now;
  const IPAddress broadcast(addr | ~netmask);
  WiFiUDP udp;
  static const char hint[] = "ESG-STATE-HINT";
  if (udp.beginPacket(broadcast, 42175)) {
    udp.write(reinterpret_cast<const uint8_t *>(hint), sizeof(hint) - 1);
    udp.endPacket();
  }
  udp.stop();
}
} // namespace Esg06
