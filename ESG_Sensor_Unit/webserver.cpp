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
static BearSSL::ServerSessions sessions(6);

static const char SETUP_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the Echo Smart Guard app and choose Add device. This page does not accept passwords.</p></body></html>)HTML";
static const char EMERGENCY_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>ESG Sensor</title><style>body{font:16px system-ui;margin:0;padding:20px;background:#0b1412;color:#e3eeeb}main{max-width:460px;margin:auto}h1{font-size:22px;color:#34d399}p,span{color:#b3c7c1}div{display:flex;justify-content:space-between;padding:10px 0;border-bottom:1px solid #1c2e2a}button{width:100%;min-height:48px;margin-top:12px;border:0;border-radius:10px;font:700 16px system-ui;background:#1f2f2c;color:#e3eeeb}.s{background:#dc2626;color:#fff}</style></head><body><main><h1>Sensor</h1><p>For emergencies. Use the Echo Smart Guard app for everything else.</p><div><span>State</span><b id="s">--</b></div><div><span>Distance</span><b id="d">--</b></div><button class="s" onclick="a('/stop')">Silence siren</button><button class="s" onclick="a('/estop/on')">Emergency Stop</button><button onclick="a('/estop/off')">End Emergency Stop</button><button onclick="a('/restart')">Restart</button></main><script>const h={'X-ESG-Intent':'1'},g=i=>document.getElementById(i);function r(){fetch('/status',{headers:h}).then(x=>x.json()).then(d=>{g('s').textContent=d.estopActive?'Emergency Stop':d.alarmActive?'ALARM':d.armed?'Armed':'Disarmed';g('d').textContent=d.distanceValid?d.distanceCm.toFixed(1)+' cm':'--'}).catch(()=>{g('s').textContent='No connection'})}function a(u){fetch(u,{method:'POST',headers:h}).then(()=>setTimeout(r,400)).catch(r)}r();setInterval(r,5000)</script></body></html>)HTML";

void reply(int code, const __FlashStringHelper *text) { server.send(code, F("text/plain"), text); }

static bool originAllowed() {
  const bool read = server.method() == HTTP_GET;
  if (read || Esg06::mutationAllowed(server, server.client().localIP().toString())) return true;
  reply(403, F("Request blocked"));
  return false;
}
bool isOwner() {
  return settings.dashboardUsername[0] && settings.dashboardPassword[0] &&
      server.authenticate(settings.dashboardUsername, settings.dashboardPassword);
}
static bool isMember() {
  return !WiFiManager::inSetupMode() && !EsgDirect::active() && EsgFamily::allowed(server.uri()) &&
      EsgFamily::homeLan(server) && EsgFamily::authenticated(server);
}
bool ownerAllowed() { return originAllowed() && EsgAuth::require(server, isOwner); }
bool memberAllowed() { return originAllowed() && EsgAuth::require(server, []() { return isOwner() || isMember(); }); }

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
  if (WiFiManager::inSetupMode() || WiFiManager::isSetupRequest(server.client().localIP())) {
    server.send_P(200, PSTR("text/html; charset=utf-8"), SETUP_HTML); return;
  }
  if (!memberAllowed()) return;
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

static bool saveOwner(const String &ssid, const String &wifiPassword, const String &user, const String &login, const String &name) {
  if (!WiFiManager::markWifiPending(settings.extra.claimed ? settings.extra.wifiSSID : "", settings.extra.claimed ? settings.wifiPassword : "")) return false;
  Esg17::LiveConfigGuard<Settings> guard(settings);
  if (!guard.ready()) return false;
  ssid.toCharArray(settings.extra.wifiSSID, sizeof(settings.extra.wifiSSID));
  wifiPassword.toCharArray(settings.wifiPassword, sizeof(settings.wifiPassword));
  user.toCharArray(settings.dashboardUsername, sizeof(settings.dashboardUsername));
  login.toCharArray(settings.dashboardPassword, sizeof(settings.dashboardPassword));
  name.toCharArray(settings.deviceName, sizeof(settings.deviceName));
  settings.extra.claimed = 1;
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
  host.setupRequest = []() { return WiFiManager::isSetupRequest(server.client().localIP()); };
  host.claimed = []() { return settings.extra.claimed != 0 || Storage::needsRecovery(); };
  host.saveOwner = saveOwner;
  host.nameCapacity = sizeof(settings.deviceName);
  host.ownerAuthorized = ownerAllowed;
  host.linkingAllowed = []() { return quiet() && WiFiManager::isConnected() && !EsgDirect::active(); };
  host.unlinkingAllowed = quiet;
  host.peerRemoved = peerRemoved;
  host.alarmActive = Alarm::reportableActive;
  host.alarmCount = Alarm::reportedAlarmCount;
  EsgPairing::registerRoutes(server, host);
  EsgMaintenance::registerRoute(server, maintenanceAllowed, []() {
    return (server.method() == HTTP_GET || Esg06::mutationAllowed(server, server.client().localIP().toString())) && isOwner();
  });
  server.onNotFound(route); // one dispatcher uses far less memory than a handler object per route
  server.collectHeaders("Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
  EsgPairing::startTls(server, sessions);
  Serial.printf("[WEB] Secure server ready, heap %lu\n", static_cast<unsigned long>(ESP.getFreeHeap()));
}

void handleClient() {
  const bool setupOpen = WiFiManager::inSetupMode() || WiFiManager::recoveryOpen();
  EsgPairing::rebindOnChange(Web::server,
      EsgConnectivity::hasLease() ? static_cast<uint32_t>(WiFi.localIP()) : 0,
      setupOpen ? static_cast<uint32_t>(WiFi.softAPIP()) : 0);
  EsgConnectivity::poll(setupOpen);
  EsgConnectivity::pollSetupScan(setupOpen);
  Web::server.handleClient();
  if (!EsgDirect::active()) Esg06::announceOnLan();
  EsgMaintenance::tick(Web::maintenanceAllowed());
}

void printImageIdentity() { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); }
} // namespace DashboardServer
