#pragma once
#include <Arduino.h>
#include <ESP8266WebServer.h>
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
// Content-free LAN wake-up messages. They never carry commands, names or secrets.
inline void udpHint(const char *text, uint16_t port) {
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (WiFi.status() != WL_CONNECTED || !addr || !netmask || netmask == 0xffffffffUL || ESP.getFreeHeap() < 9500UL) return;
  WiFiUDP udp;
  if (udp.beginPacket(IPAddress(addr | ~netmask), port)) {
    udp.write(reinterpret_cast<const uint8_t *>(text), strlen(text));
    udp.endPacket();
  }
  udp.stop();
}
// Sent on every state change so phones refresh at once.
inline void broadcastStateHint() {
  static uint32_t lastSent = 0;
  if (lastSent && uint32_t(millis() - lastSent) < 150UL) return;
  lastSent = millis() | 1U;
  udpHint("ESG-STATE-HINT", 42175);
}
// Sent regularly so a phone finds the device after an address change.
inline void announceOnLan() {
  static uint32_t lastSent = 0;
  if (uint32_t(millis() - lastSent) < 1500UL) return;
  lastSent = millis();
  udpHint("ESG-LAN-HINT", 42174);
}
} // namespace Esg06

// Slows password guessing. Only the address that guessed wrong has to wait,
// so the owner's phone can always send STOP.
namespace EsgAuth {
struct Slot { uint32_t ip = 0, lockedAt = 0, lockMs = 0; uint8_t fails = 0; };
inline Slot *slotFor(uint32_t ip, bool create) {
  static Slot slots[4];
  Slot *oldest = &slots[0];
  for (auto &s : slots) {
    if (s.ip == ip) return &s;
    if (!s.ip) oldest = &s;
    else if (oldest->ip && uint32_t(millis() - s.lockedAt) > uint32_t(millis() - oldest->lockedAt)) oldest = &s;
  }
  if (!create) return nullptr;
  *oldest = Slot(); oldest->ip = ip; oldest->lockedAt = millis();
  return oldest;
}
inline bool blocked(uint32_t ip) {
  const Slot *s = slotFor(ip, false);
  return s && s->lockMs && uint32_t(millis() - s->lockedAt) < s->lockMs;
}
inline void failed(uint32_t ip) {
  Slot *s = slotFor(ip, true);
  if (s->fails < 255) ++s->fails;
  s->lockedAt = millis();
  const uint8_t step = s->fails < 6 ? 0 : uint8_t(s->fails - 5);
  s->lockMs = !step ? 0 : step > 5 ? 60000UL : 2000UL << (step - 1);
}
inline void passed(uint32_t ip) { if (Slot *s = slotFor(ip, false)) *s = Slot(); }

// Answers the request itself when access is refused.
template<class Server, class Check> bool require(Server &server, Check valid) {
  const uint32_t ip = static_cast<uint32_t>(server.client().remoteIP());
  if (blocked(ip)) {
    const bool emergency = server.method() == HTTP_POST &&
        (server.uri() == "/stop" || server.uri() == "/estop/on");
    if (emergency && valid()) { passed(ip); return true; }
    server.sendHeader(F("Retry-After"), F("60"));
    server.send(429, F("text/plain"), F("Too many wrong logins; wait and try again"));
    return false;
  }
  if (valid()) { passed(ip); return true; }
  if (server.hasHeader("Authorization")) failed(ip);
  server.requestAuthentication();
  return false;
}
} // namespace EsgAuth
