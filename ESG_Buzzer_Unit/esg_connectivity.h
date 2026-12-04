#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <string.h>
#include "esg_network_policy.h"

// Diagnostic state only: no credential persistence, no fixed addresses,
// no new network endpoints, no changes to existing secure pairing.
namespace EsgConnectivity {
struct State {
  WiFiEventHandler connected, disconnected, gotIp, dhcpTimeout;
  bool installed = false;
  bool scanning = false;
  bool haveScan = false;
  bool ssidSeen = false;
  bool associated = false;
  bool dhcpFailed = false;
  unsigned reason = 0;
  unsigned long attemptAt = 0;
  unsigned long lastScan = 0;
  unsigned long associatedAt = 0;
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
      Serial.printf("[ESG-CONNECT] Associated on channel %u; waiting for DHCP\n", static_cast<unsigned>(e.channel));
    });
    s.disconnected = WiFi.onStationModeDisconnected([](const WiFiEventStationModeDisconnected &e) {
      State &t = state(); t.associated = false; t.reason = static_cast<unsigned>(e.reason);
      Serial.printf("[ESG-CONNECT] Disconnected; SDK reason=%u\n", t.reason);
    });
    s.gotIp = WiFi.onStationModeGotIP([](const WiFiEventStationModeGotIP &e) {
      State &t = state(); t.dhcpFailed = false; t.reason = 0;
      Serial.printf("[ESG-CONNECT] DHCP lease IP=%s mask=%s gateway=%s\n", e.ip.toString().c_str(), e.mask.toString().c_str(), e.gw.toString().c_str());
    });
    s.dhcpTimeout = WiFi.onStationModeDHCPTimeout([]() {
      state().dhcpFailed = true;
      Serial.println(F("[ESG-CONNECT] DHCP timed out; existing station retry will recover. No static fallback."));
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
  const State &s=state();
  return s.installed && !hasLease() && Esg07::retryDue(millis(),s.attemptAt,s.associated,s.associatedAt,s.dhcpFailed,s.scanning,s.lastScan);
}
inline const char *statusText() {
  const State &s = state();
  if (hasLease()) return "IP READY";
  if (s.dhcpFailed) return "DHCP TIMEOUT";
  if (s.associated) return "WAITING DHCP";
  if (s.reason == 202 || s.reason == 204) return "WI-FI AUTH FAIL";
  if (s.scanning) return "SCANNING 2.4G";
  if (s.haveScan && !s.ssidSeen) return "SSID NOT SEEN";
  if (s.reason == 201 || WiFi.status() == WL_NO_SSID_AVAIL) return "SSID NOT FOUND";
  return "CONNECTING";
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
      int best = -127, channel = 0;
      for (int i = 0; i < n; ++i) {
        if (WiFi.SSID(i) == s.target) {
          s.ssidSeen = true;
          const int rssi = WiFi.RSSI(i);
          if (rssi > best) { best = rssi; channel = WiFi.channel(i); }
        }
      }
      Serial.printf("[ESG-CONNECT] 2.4GHz scan count=%d targetSeen=%s bestRSSI=%d channel=%d\n", n, s.ssidSeen ? "YES" : "NO", best, channel);
    } else {
      Serial.println(F("[ESG-CONNECT] Scan unavailable; existing retry continues."));
    }
    WiFi.scanDelete();
    return;
  }
  // Do not scan during a live lease, setup AP, association/DHCP, or arbitrary disconnect.
  // Only diagnose a reported missing AP in a bounded window after the existing retry.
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
  if (!s.scanning) Serial.println(F("[ESG-CONNECT] Scan start failed; existing retry continues."));
}
// Recovery is only for a boot which has NEVER acquired a lease. Do not
// reopen enrollment automatically after a working device loses its router.
struct RecoveryState {
  bool observed = false, everLease = false, attempted = false;
  unsigned long first = 0;
  bool requested = false, running = false, ready = false;
  unsigned long scanAt = 0, finishedAt = 0;
  String result;
};
inline RecoveryState &recovery() { static RecoveryState r; return r; }
inline bool shouldRecover(bool ap) {
  RecoveryState &r = recovery();
  if (ap) return false;
  if (hasLease()) { r.everLease = true; return false; }
  if (!state().installed || !state().target[0] || r.everLease || r.attempted) return false;
  if (!r.observed) { r.observed = true; r.first = millis(); return false; }
  if (millis() - r.first < 90000UL || state().scanning) return false;
  r.attempted = true;
  // Stop SDK station retries before using the existing AP setup routine.
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(false);
  return true;
}
inline void enteredSetup() {
  RecoveryState &r = recovery();
  r.requested = r.running = r.ready = false;
  r.result = "";
}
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
      // Hex encodes raw SSID bytes: no JSON escaping, no credentials.
      static const char digits[] = "0123456789abcdef";
      unsigned emitted = 0;
      for (int i = 0; i < n && emitted < 24; ++i) {
        const String ssid = WiFi.SSID(i);
        if (!ssid.length() || ssid.length() > 32) continue;
        String row;
        row.reserve(ssid.length()*2+1);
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
    // No association is needed for scanning; restore AP-only mode.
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