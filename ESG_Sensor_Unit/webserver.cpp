#include "webserver.h"
#include "device_health.h"
#include "network_recovery.h"
#include "pairing_routes.h"
#include "web_internal.h"
#include "esg_ota_public_key.h"
#define ESG_MAINTENANCE_ROLE "sensor"
#include "ota_manager.h"
#include <time.h>

namespace Web {
BearSSL::ESP8266WebServerSecure server(443);
static BearSSL::ServerSessions sessions(4); // two phones, each with the app and its background check

#define ESG_EMERGENCY_STATUS "/status"
#include "emergency_dashboard.h"
#undef ESG_EMERGENCY_STATUS

void reply(int code, const __FlashStringHelper *text) { server.send(code, F("text/plain"), text); }

static bool originAllowed() {
  const bool read = server.method() == HTTP_GET;
  if (read || Esg06::mutationAllowed(server, server.client().localIP().toString())) return true;
  reply(403, F("Request blocked"));
  return false;
}
bool loginValid() {
  return settings.dashboardUsername[0] && settings.dashboardPassword[0] &&
      server.authenticate(settings.dashboardUsername, settings.dashboardPassword);
}
bool allowed() { return originAllowed() && EsgAuth::require(server, loginValid); }

bool onlyArgs(std::initializer_list<const char *> names, size_t required) {
  for (int i = 0; i < server.args(); ++i) {
    bool known = false;
    for (const char *name : names) known = known || server.argName(i) == name;
    for (int j = 0; j < i; ++j) known = known && server.argName(j) != server.argName(i);
    if (!known) { reply(400, F("Unexpected field")); return false; }
  }
  size_t n = 0;
  for (const char *name : names) {
    if (n++ >= required) break;
    if (!server.hasArg(name)) { reply(400, F("Missing field")); return false; }
  }
  return true;
}
bool numberArg(const char *name, unsigned minimum, unsigned maximum, unsigned &value) {
  if (Esg15::unsignedField(server.arg(name).c_str(), maximum, value) && value >= minimum) return true;
  reply(400, F("Value out of range"));
  return false;
}
bool textArg(const char *name, size_t minimum, size_t capacity, String &value) {
  value = server.arg(name);
  if (Esg17::cleanText(value) && value.length() >= minimum && value.length() < capacity) return true;
  reply(400, F("Text is empty or too long"));
  return false;
}
void saveShutdownTime() {
  const time_t now = time(nullptr);
  if (now <= 100000 || !settings.sessionStartEpoch) return;
  settings.lastAliveEpoch = uint32_t(now);
  Storage::save(settings);
}

static void handleRoot() {
  if (WiFiManager::inSetupMode()) {
    server.send_P(200, PSTR("text/html; charset=utf-8"), SETUP_HTML); return;
  }
  if (!allowed()) return;
  server.sendHeader(F("X-Frame-Options"), F("DENY"));
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send_P(200, PSTR("text/html; charset=utf-8"), EMERGENCY_HTML);
}
static void route() {
  const String &path = server.uri();
  if (server.method() == HTTP_GET) {
    if (path == "/") { handleRoot(); return; }
    if (path == "/status") { handleStatus(); return; }
  } else if (server.method() == HTTP_POST) {
    if (handleControl(path) || handleSettings(path)) return;
  }
  reply(404, F("Not found"));
}

static bool maintenanceAllowed() {
  // In safe mode nothing else runs, so the arm state must not block a repair.
  return (EsgHealth::safeMode() || !device.armed) && !Alarm::isActive() && !Alarm::deliveryPending() &&
      WiFi.status() == WL_CONNECTED && !EsgDirect::active() && !WiFiManager::inSetupMode();
}
static bool quiet() { return !device.armed && !Alarm::isActive() && !Alarm::deliveryPending() && !Calibration::isRunning(); }

static bool saveSetup(const String &ssid, const String &wifiPassword, const String &user, const String &login, const String &name) {
  const bool configured = settings.extra.configured != 0, wifi = ssid.length() > 0;
  if (wifi && !WiFiManager::markWifiPending(configured ? settings.extra.wifiSSID : "", configured ? settings.wifiPassword : "")) return false;
  Esg17::LiveConfigGuard<Settings> guard(settings);
  if (!guard.ready()) return false;
  if (wifi) {
    ssid.toCharArray(settings.extra.wifiSSID, sizeof(settings.extra.wifiSSID));
    wifiPassword.toCharArray(settings.wifiPassword, sizeof(settings.wifiPassword));
  }
  user.toCharArray(settings.dashboardUsername, sizeof(settings.dashboardUsername));
  login.toCharArray(settings.dashboardPassword, sizeof(settings.dashboardPassword));
  name.toCharArray(settings.deviceName, sizeof(settings.deviceName));
  settings.extra.configured = 1;
  if (!Storage::saveRecovered(settings)) return false;
  guard.commit();
  return true;
}
// Labels are positions in the stored peer list, so later ones move down by one.
static void peerRemoved(size_t removed) {
  int kept = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) {
    const String label(settings.buzzerIps[i]);
    if (!label.startsWith("192.0.2.")) continue;
    size_t position = size_t(label.substring(8).toInt() - 1);
    if (position == removed) continue;
    if (position > removed) --position;
    snprintf(settings.buzzerIps[kept++], sizeof(settings.buzzerIps[0]), "192.0.2.%u", unsigned(position + 1));
  }
  for (; kept < MAX_BUZZER_UNITS; ++kept) memset(settings.buzzerIps[kept], 0, sizeof(settings.buzzerIps[0]));
  Storage::save(settings);
}
} // namespace Web

namespace DashboardServer {
void begin() {
  using namespace Web;
  EsgPairing::Host host{};
  host.pairingOpen = WiFiManager::pairingOpen;
  host.hasWifi = []() { return settings.extra.wifiSSID[0] != 0; };
  host.saveSetup = saveSetup;
  host.nameCapacity = sizeof(settings.deviceName);
  host.authorized = allowed;
  host.linkingAllowed = []() { return quiet() && WiFiManager::isConnected() && !EsgDirect::active(); };
  host.unlinkingAllowed = quiet;
  host.peerRemoved = peerRemoved;
  host.alarmActive = Alarm::reportableActive;
  host.busy = []() { return !quiet(); };
  host.alarmCount = Alarm::reportedAlarmCount;
  EsgPairing::registerRoutes(server, host);
  EsgMaintenance::registerRoute(server, maintenanceAllowed, []() {
    return (server.method() == HTTP_GET || Esg06::mutationAllowed(server, server.client().localIP().toString())) && loginValid();
  });
  server.onNotFound(route); // one dispatcher uses far less memory than a handler object per route
  server.collectHeaders("Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
  EsgPairing::startTls(server, sessions);
  Serial.printf_P(PSTR("[WEB] Secure server ready, heap %lu\n"), static_cast<unsigned long>(ESP.getFreeHeap()));
}

bool clientWaiting() { return Web::server.getServer().hasClient(); }
void handleClient() {
  const bool setupOpen = WiFiManager::inSetupMode() || WiFiManager::recoveryOpen();
  EsgPairing::rebindOnChange(Web::server,
      EsgConnectivity::hasLease() ? static_cast<uint32_t>(WiFi.localIP()) : 0,
      setupOpen ? static_cast<uint32_t>(WiFi.softAPIP()) : 0);
  EsgConnectivity::poll(setupOpen);
  EsgPairing::sizeBuffers(Web::server, EsgMaintenance::uploadExpected());
  // A phone goes before Telegram when there is not enough memory for both.
  if (clientWaiting() && ESP.getFreeHeap() < PHONE_HEAP_BYTES) Notify::releaseMemory();
  Web::server.handleClient();
  if (!EsgDirect::active()) Esg06::announceOnLan();
  EsgMaintenance::tick(Web::maintenanceAllowed());
}

void printImageIdentity() { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); }
} // namespace DashboardServer
