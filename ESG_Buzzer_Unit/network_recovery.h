#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <bearssl/bearssl.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace Esg07 {
inline uint32_t elapsed(uint32_t now, uint32_t then) { return now - then; }
inline bool retryDue(uint32_t now, uint32_t attempted, bool associated,
                     uint32_t associatedAt, bool dhcpFailed, bool scanning,
                     uint32_t scanAt) {
  if (scanning && elapsed(now, scanAt) < 15000UL) return false;
  if (associated && !dhcpFailed && elapsed(now, associatedAt) < 60000UL) return false;
  return elapsed(now, attempted) >= 30000UL;
}
inline bool onLink(uint32_t source, uint32_t own, uint32_t mask) {
  if (!mask || mask == 0xffffffffUL || !own || !source || source == own) return false;
  const uint32_t host = source & ~mask;
  return (source & mask) == (own & mask) && host != 0 && host != ~mask;
}
inline bool replyWindow(bool active, bool accepted, uint32_t now, uint32_t askedAt) {
  return active && !accepted && elapsed(now, askedAt) <= 10000UL;
}
inline bool cacheFresh(bool valid, uint32_t now, uint32_t learned) {
  return valid && elapsed(now, learned) < 60000UL;
}
} // namespace Esg07

namespace Esg14Policy {
constexpr uint32_t outageMs = 8000UL, directRetryMs = 12000UL, routerProbeMs = 60000UL, probeWindowMs = 12000UL, stableMs = 15000UL;
inline bool elapsed(uint32_t now, uint32_t then, uint32_t duration) { return uint32_t(now - then) >= duration; }
struct Loss {
  bool observing = false; uint32_t since = 0;
  bool due(uint32_t now, bool lease) {
    if (lease) { observing = false; return false; }
    if (!observing) { observing = true; since = now; return false; }
    return elapsed(now, since, outageMs);
  }
};
inline bool probeAllowed(bool directLinked, bool safe, uint32_t now, uint32_t since) {
  return (!directLinked || safe) && elapsed(now, since, routerProbeMs);
}
inline bool stationRequest(bool direct, bool lease, bool stationMatch, bool apMatch) {
  return !direct || (lease && stationMatch && !apMatch);
}
inline bool canDropAP(bool stable, bool busy, unsigned clients) {
  return stable && !busy && clients == 0;
}
} // namespace Esg14Policy

namespace EsgConnectivity {
struct State {
  WiFiEventHandler connected, disconnected, gotIp, dhcpTimeout;
  bool installed = false, scanning = false, haveScan = false, ssidSeen = false, associated = false, dhcpFailed = false;
  unsigned reason = 0;
  unsigned long attemptAt = 0, lastScan = 0, associatedAt = 0;
  char target[33] = {};
};
inline State &state() { static State s; return s; }
inline bool hasLease() {
  return WiFi.status() == WL_CONNECTED && static_cast<uint32_t>(WiFi.localIP()) != 0;
}
inline void prepare(const char *ssid) {
  State &s = state();
  if (!s.installed) {
    s.connected = WiFi.onStationModeConnected([](const WiFiEventStationModeConnected &e) {
      State &t = state(); t.associated = true; t.associatedAt = millis(); t.reason = 0; t.dhcpFailed = false;
      Serial.printf("[ESG-CONNECT] Associated ch=%u\n", static_cast<unsigned>(e.channel));
    });
    s.disconnected = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected &e) {
      State &t = state(); t.associated = false; t.reason = static_cast<unsigned>(e.reason);
      Serial.printf("[ESG-CONNECT] Disconnected reason=%u\n", t.reason);
    });
    s.gotIp = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP &e) {
      State &t = state(); t.dhcpFailed = false; t.reason = 0;
      Serial.printf("[ESG-CONNECT] IP=%s gw=%s\n", e.ip.toString().c_str(), e.gw.toString().c_str());
    });
    s.dhcpTimeout = WiFi.onStationModeDHCPTimeout([]() {
      state().dhcpFailed = true;
      Serial.println(F("[ESG-CONNECT] DHCP timed out"));
    });
    s.installed = true;
  }
  const char *next = ssid ? ssid : "";
  if (strncmp(s.target, next, sizeof(s.target)) != 0) {
    strncpy(s.target, next, sizeof(s.target) - 1);
    s.target[sizeof(s.target) - 1] = '\0';
    s.haveScan = false; s.ssidSeen = false; s.lastScan = 0;
  }
  s.associated = false; s.dhcpFailed = false;
  s.attemptAt = millis();
}
inline bool shouldRetryStation() {
  const State &s = state();
  return s.installed && !hasLease() && Esg07::retryDue(millis(), s.attemptAt, s.associated, s.associatedAt, s.dhcpFailed, s.scanning, s.lastScan);
}
inline void poll(bool apMode) {
  State &s = state();
  if (!s.installed) return;
  if (s.scanning) {
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) return;
    s.scanning = false;
    if (n >= 0) {
      s.haveScan = true; s.ssidSeen = false;
      for (int i = 0; i < n; ++i) {
        if (WiFi.SSID(i) == s.target) { s.ssidSeen = true; break; }
      }
    }
    WiFi.scanDelete();
    return;
  }
  if (apMode || hasLease() || s.associated || WiFi.getMode() != WIFI_STA || !s.target[0]) return;
  if (WiFi.status() != WL_NO_SSID_AVAIL) return;
  const unsigned long now = millis();
  if (now - s.attemptAt < 2000UL || now - s.attemptAt > 18000UL) return;
  if (s.lastScan && now - s.lastScan < 60000UL) return;
  if (ESP.getFreeHeap() < 16000UL || ESP.getMaxFreeBlockSize() < 10000UL) return;
  if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return;
  s.lastScan = now ? now : 1;
  const int result = WiFi.scanNetworks(true, true);
  s.scanning = result == WIFI_SCAN_RUNNING || result >= 0;
}
struct RecoveryState {
  bool requested = false, running = false, ready = false;
  unsigned long scanAt = 0, finishedAt = 0;
  String result;
};
inline RecoveryState &recovery() { static RecoveryState r; return r; }
inline bool requestSetupScan() {
  RecoveryState &r = recovery();
  if (r.ready && millis() - r.finishedAt < 45000UL) return true;
  if (!r.running) { r.ready = false; r.requested = true; }
  return false;
}
inline String setupScanText() { return recovery().result; }
inline void pollSetupScan(bool ap) {
  RecoveryState &r = recovery();
  if (!ap) { r.requested = false; r.ready = false; r.result = ""; return; }
  if (r.running) {
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING && millis() - r.scanAt < 12000UL) return;
    r.running = false;
    r.result = "ESGSCAN1\n";
    if (n >= 0) {
      static const char digits[] = "0123456789abcdef";
      unsigned emitted = 0;
      for (int i = 0; i < n && emitted < 24; ++i) {
        const String ssid = WiFi.SSID(i);
        if (!ssid.length() || ssid.length() > 32) continue;
        String row; row.reserve(ssid.length() * 2 + 1);
        for (unsigned j = 0; j < ssid.length(); ++j) {
          const uint8_t c = static_cast<uint8_t>(ssid[j]);
          row += digits[c >> 4]; row += digits[c & 15];
        }
        row += '\n';
        if (r.result.indexOf(String("\n") + row) >= 0) continue;
        r.result += row; ++emitted;
      }
    } else { r.result = "ESGSCAN1\nERROR\n"; }
    WiFi.scanDelete();
    WiFi.mode(WIFI_AP);
    r.finishedAt = millis(); r.ready = true;
    return;
  }
  if (!r.requested || state().scanning) return;
  r.requested = false;
  if (ESP.getFreeHeap() < 14000UL || ESP.getMaxFreeBlockSize() < 8000UL) {
    r.result = "ESGSCAN1\nERROR\n"; r.ready = true; r.finishedAt = millis(); return;
  }
  WiFi.setAutoReconnect(false);
  WiFi.mode(WIFI_AP_STA);
  WiFi.disconnect(false);
  r.scanAt = millis();
  const int n = WiFi.scanNetworks(true, false);
  r.running = n == WIFI_SCAN_RUNNING || n >= 0;
  if (!r.running) { WiFi.mode(WIFI_AP); r.result = "ESGSCAN1\nERROR\n"; r.ready = true; r.finishedAt = millis(); }
}
} // namespace EsgConnectivity

#define ESG13_DIRECT_BENCH 0
namespace Esg13 {
inline bool directPair(size_t count, size_t maxCount) {
  return count > 0 && count <= maxCount && count <= 1;
}
inline bool remaining(uint32_t now, uint32_t started, uint32_t budget) {
  return uint32_t(now - started) < budget;
}
} // namespace Esg13
namespace Esg13Direct {
inline bool enabled() { return ESG13_DIRECT_BENCH != 0; }
inline String derive(const uint8_t *secret, const char *domain, size_t count) {
  if (!secret || count > 64 || count % 2) return String();
  uint8_t nonzero = 0; for (size_t i = 0; i < 32; ++i) nonzero |= secret[i];
  if (!nonzero) return String();
  br_hmac_key_context key; br_hmac_context ctx; uint8_t digest[32];
  br_hmac_key_init(&key, &br_sha256_vtable, secret, 32);
  br_hmac_init(&ctx, &key, sizeof(digest)); br_hmac_update(&ctx, domain, strlen(domain)); br_hmac_out(&ctx, digest);
  String out; if (!out.reserve(count)) return String(); const char hex[] = "0123456789abcdef";
  for (size_t i = 0; i < count / 2; ++i) { out += hex[digest[i] >> 4]; out += hex[digest[i] & 15]; }
  return out;
}
inline String ssid(const uint8_t *key) {
  const String suffix = derive(key, "ESG13/direct/ssid/v1", 20);
  return suffix.length() == 20 ? String("ESG-Peer-") + suffix : String();
}
inline String passphrase(const uint8_t *key) { return derive(key, "ESG13/direct/wpa2/v1", 48); }
inline bool linked(const uint8_t *key) {
  if (!key || WiFi.status() != WL_CONNECTED) return false;
  static const uint8_t *cachedKey = nullptr; static String expected;
  if (cachedKey != key || expected.length() != 29) { expected = ssid(key); cachedKey = key; }
  return expected.length() == 29 && WiFi.SSID() == expected &&
    static_cast<uint32_t>(WiFi.localIP()) != 0 && static_cast<uint32_t>(WiFi.gatewayIP()) != 0 &&
    static_cast<uint32_t>(WiFi.gatewayIP()) != static_cast<uint32_t>(WiFi.localIP());
}
inline bool station(const uint8_t *key) {
  const String name = ssid(key), password = passphrase(key);
  if (name.length() != 29 || password.length() != 48) return false;
  WiFi.persistent(false); WiFi.mode(WIFI_STA);
  if (!WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0))) return false;
  WiFi.setSleepMode(WIFI_NONE_SLEEP); WiFi.setAutoReconnect(true);
  WiFi.begin(name.c_str(), password.c_str(), 6); return true;
}
inline bool accessPoint(const uint8_t *key) {
  const String name = ssid(key), password = passphrase(key);
  if (name.length() != 29 || password.length() != 48) return false;
  WiFi.persistent(false); WiFi.mode(WIFI_AP);
  return WiFi.softAP(name.c_str(), password.c_str(), 6, false, 1);
}
} // namespace Esg13Direct

namespace Esg14 {
inline bool &active() { static bool value = false; return value; }
inline bool &probing() { static bool value = false; return value; }
inline bool eligible(const uint8_t *key) {
  static const uint8_t *last = nullptr; static bool valid = false;
  if (last != key) { last = key; valid = key && Esg13Direct::ssid(key).length() == 29; }
  return valid;
}
inline bool directStation(const uint8_t *key) {
  const String name = Esg13Direct::ssid(key), pw = Esg13Direct::passphrase(key);
  if (name.length() != 29 || pw.length() != 48) return false;
  WiFi.persistent(false); WiFi.setAutoReconnect(false); WiFi.mode(WIFI_STA);
  if (!WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0))) return false;
  WiFi.setSleepMode(WIFI_NONE_SLEEP); WiFi.begin(name.c_str(), pw.c_str());
  return true;
}
inline bool startAP(const uint8_t *key) {
  const String name = Esg13Direct::ssid(key), pw = Esg13Direct::passphrase(key);
  if (name.length() != 29 || pw.length() != 48) return false;
  WiFi.persistent(false); WiFi.setAutoReconnect(false);
  if (!WiFi.mode(WIFI_AP_STA)) return false;
  const IPAddress ip(172, 31, 253, 1), mask(255, 255, 255, 0);
  if (!WiFi.softAPConfig(ip, ip, mask)) { WiFi.softAPdisconnect(true); return false; }
  if (!WiFi.softAP(name.c_str(), pw.c_str(), 6, false, 1)) { WiFi.softAPdisconnect(true); return false; }
  return true;
}
inline bool stationRequest(IPAddress local) {
  return Esg14Policy::stationRequest(active(), WiFi.status() == WL_CONNECTED && static_cast<uint32_t>(WiFi.localIP()) != 0,
    local == WiFi.localIP(), local == WiFi.softAPIP());
}
} // namespace Esg14
