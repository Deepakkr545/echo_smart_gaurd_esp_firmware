#include "esg_connectivity.h"
/*
  =====================================================================
  wifi.cpp — WiFi Module (implementation)
  =====================================================================
  See wifi.h for the behavior change rationale (no more auto-fallback
  to Access Point on a failed connection — keeps retrying forever).
  =====================================================================
*/

#include "wifi.h"
#include "esg_setup_code.h"
#include "config.h"
#include <ESP8266WiFi.h>

namespace WiFiManager {

static Mode currentMode = MODE_CONNECTING;
static unsigned long lastRetryMillis = 0;

// How often to retry the saved network while disconnected. Deliberately
// not too aggressive — this device may sit disconnected for hours during
// a real power cut (running on an inverter while the router itself is
// down), so there's no benefit to hammering WiFi.begin() every few
// seconds; it just wastes power and floods the log.
#define WIFI_RETRY_INTERVAL_MS 30000UL

static void attemptConnect(const Settings &settings, bool waitAtBoot = false) {
  Serial.print(F("[WIFI] Attempting to connect to saved network: "));
  Serial.println(settings.wifiSSID);

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  const bool esgDhcpEnabled = WiFi.config(IPAddress(0,0,0,0), IPAddress(0,0,0,0), IPAddress(0,0,0,0));
  Serial.printf("[ESG-NET] DHCP configuration: %s\n", esgDhcpEnabled ? "OK" : "FAILED");
  // Disables the ESP8266's WiFi modem-sleep power-saving mode. With it
  // left at its default, the radio periodically powers its receiver down
  // between a router's DTIM beacons to save power — on some routers
  // (heavy traffic shaping, 2.4/5GHz band-steering, or just a busy
  // network), the ESP can miss enough beacons that it briefly believes
  // the router disconnected, even though nothing is actually wrong. This
  // is the most common real cause of a device flapping "unreachable" for
  // under a minute and then recovering on its own. WIFI_NONE_SLEEP trades
  // a small amount of extra power draw for a meaningfully more stable
  // connection — worth it for a security device that's mains-powered
  // anyway.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  EsgConnectivity::prepare(settings.wifiSSID);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.wifiSSID, settings.wifiPassword);

  unsigned long startAttempt = millis();
  while (waitAtBoot && WiFi.status() != WL_CONNECTED &&
         (millis() - startAttempt) < WIFI_CONNECT_TIMEOUT_MS) {
    delay(300);
    Serial.print(F("."));
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    currentMode = MODE_STATION;
    Serial.print(F("[WIFI] Connected. IP address: "));
    Serial.println(WiFi.localIP());
  } else {
    currentMode = MODE_CONNECTING;
    Serial.println(F("[WIFI] Not connected yet — will keep retrying in the background (no auto-AP-mode)."));
  }
  lastRetryMillis = millis();
}

void begin(const Settings &settings) {
  bool hasSavedCreds = (strlen(settings.wifiSSID) > 0);

  if (!hasSavedCreds) {
    // Truly nothing to retry with — this is the legitimate "brand new
    // device" case, so Access Point mode here is correct and expected.
    Serial.println(F("[WIFI] No saved SSID — going straight to Access Point mode."));
    forceAccessPoint();
    return;
  }

  attemptConnect(settings, true);
}

void retry(const Settings &settings) {
  if (currentMode == MODE_ACCESS_POINT) return; // manual override — never auto-leave this

  if (currentMode == MODE_STATION && WiFi.status() != WL_CONNECTED) {
    // Was connected, just dropped — fall through to retry logic below
    // rather than waiting a full retry interval to notice.
    currentMode = MODE_CONNECTING;
    Serial.println(F("[WIFI] Connection dropped — will retry."));
  }

  if (WiFi.status() == WL_CONNECTED) {
    currentMode = MODE_STATION;
    return;
  }
  if (currentMode == MODE_STATION) return; // still connected, nothing to do

  if (strlen(settings.wifiSSID) == 0) return; // nothing to retry with

  if (millis() - lastRetryMillis < WIFI_RETRY_INTERVAL_MS) return;

  Serial.println(F("[WIFI] Retrying connection..."));
  attemptConnect(settings);
}

void forceAccessPoint() {
  Serial.println(F("[WIFI] Manual override — starting Access Point mode."));
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  const String setupSsid = String(WIFI_AP_SSID) + "-" + String(ESP.getChipId(), HEX);
  bool apOk = WiFi.softAP(setupSsid.c_str(), WIFI_AP_PASSWORD);
  if (apOk) EsgSetupCode::begin();

  currentMode = apOk ? MODE_ACCESS_POINT : MODE_CONNECTING;

  if (apOk) {
#if __has_include("esg_identity_secret_local.h") && __has_include("esg_tls_secret_local.h")
    Serial.println(F("[SETUP] Private TLS build; OLED pairing code active (10 min, 5 attempts)"));
#else
    Serial.println(F("[SETUP] Public build: private sketch required for pairing"));
#endif
    Serial.print(F("[WIFI] Access Point started. SSID: "));
    Serial.print(setupSsid);
    Serial.println();
    Serial.print(F("[WIFI] Connect to it, then browse to: "));
    Serial.println(WiFi.softAPIP());
  } else {
    Serial.println(F("[WIFI] ERROR: Failed to start Access Point. Device is unreachable over WiFi."));
  }
}

bool isConnected() {
  return (currentMode == MODE_STATION) && (WiFi.status() == WL_CONNECTED);
}

Mode getMode() {
  return currentMode;
}

String getIPAddress() {
  if (currentMode == MODE_STATION) {
    return WiFi.localIP().toString();
  } else if (currentMode == MODE_ACCESS_POINT) {
    return WiFi.softAPIP().toString();
  }
  return ""; // MODE_CONNECTING — nothing to show yet
}

int getRSSI() {
  if (currentMode == MODE_STATION) {
    return WiFi.RSSI();
  }
  return 0;
}

String getMacAddress() { return WiFi.macAddress(); }
int getChannel() { return WiFi.channel(); }

} // namespace WiFiManager
