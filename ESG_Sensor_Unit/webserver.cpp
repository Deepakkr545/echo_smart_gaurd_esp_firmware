#include "network_recovery.h"
#include "alarm_policy.h"
#include "live_config_guard.h"
#include "web_security.h"
#include "webserver.h"
#include "setup_code.h"
#include "family_access.h"
#include "config.h"
#include "sensor.h"
#include "alarm.h"
#include "wifi.h"
#include "calibration.h"
#include "notify.h"
#include "stats.h"
#include <ESP8266WebServer.h>
#include <time.h>
#include "esg_identity_protocol.h"
#include <ESP8266WebServerSecure.h>
#include <WiFiUdp.h>
#include "esg_identity_store.h" 
static BearSSL::ESP8266WebServerSecure httpServer(443);
// Four bounded session slots (100 bytes each); reduce app/peer session eviction.
static BearSSL::ServerSessions esgLanTlsSessions(4);
static void esgLanHint(bool ap) {
  static unsigned long lastSent = 0;
  if (ap || WiFi.status() != WL_CONNECTED || millis() - lastSent < 1500UL ||
      ESP.getFreeHeap() < 9500UL) return;
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask == 0xffffffffUL) return;
  lastSent = millis();
  const IPAddress broadcast(addr | ~netmask);
  WiFiUDP udp;
  static const char hint[] = "ESG-LAN-HINT";
  if (udp.beginPacket(broadcast, 42174)) {
    udp.write(reinterpret_cast<const uint8_t*>(hint), sizeof(hint) - 1);
    udp.endPacket();
  }
  udp.stop();
}
#if __has_include("esg_ota_public_key.h")
#define ESG_MAINTENANCE_ROLE "sensor"
#include "ota_manager.h"
#endif
static Settings *gSettings = nullptr;
static bool *gArmed = nullptr;
static bool *gArmedByNightMode = nullptr;
static float *gLastDistanceCm = nullptr;
static bool *gEStopActive = nullptr;
static unsigned long *gEStopStartMillis = nullptr;
static unsigned long *gMuteStartMillis = nullptr;

static const char SETUP_HTML[] PROGMEM = R"SETUPPAGE(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the ESG Android app and choose Set up a new device. Select the device in the app and follow Wi-Fi setup. This page does not accept Wi-Fi passwords.</p></body></html>)SETUPPAGE";


static const char EMERGENCY_HTML[] PROGMEM = R"EMERG(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>ESG Sensor Emergency</title><style>body{font:15px system-ui;margin:0;padding:20px;background:#0b1412;color:#e3eeeb}.card{max-width:460px;margin:auto;background:#12201d;border:1px solid #1e3530;border-radius:14px;padding:18px}h2{margin:0 0 8px;color:#10b981}p{color:#9cb3ad;line-height:1.45}.row{display:flex;justify-content:space-between;padding:8px 0;border-bottom:1px solid #1c2e2a}.btns{display:flex;gap:10px;margin-top:16px}button{flex:1;padding:11px;border:0;border-radius:10px;font-weight:700;cursor:pointer}.stop{background:#dc2626;color:#fff}.rst{background:#1f2f2c;color:#e3eeeb}</style></head><body><div class="card"><h2>ESG Sensor Unit</h2><p>Use the <b>Echo Smart Guard</b> mobile app for full live controls and setup.</p><div class="row"><span>State</span><b id="st">--</b></div><div class="row"><span>Distance</span><b id="ds">--</b></div><div class="row"><span>Wi-Fi</span><b id="wf">--</b></div><div class="btns"><button class="stop" onclick="act('/estop/toggle')">Emergency Stop</button><button class="rst" onclick="act('/restart')">Restart</button></div></div><script>const h={'X-ESG-Intent':'1'};function r(){fetch('/status',{headers:h}).then(x=>x.json()).then(d=>{document.getElementById('st').textContent=d.estopActive?'E-STOP':(d.alarmActive?'ALARM':(d.armed?'Armed':'Disarmed'));document.getElementById('ds').textContent=d.distanceValid?(d.distanceCm.toFixed(1)+' cm'):'--';document.getElementById('wf').textContent=d.ssid||'--';}).catch(()=>{});}function act(u){fetch(u,{method:'POST',headers:h}).then(()=>setTimeout(r,300)).catch(()=>{});}r();</script></body></html>)EMERG";


// Call right before ANY intentional restart — without this, "Last
// Shutdown" in Diagnostics only updates every 5 minutes, so a quick
// restart (e.g. right after a dashboard action) would show a stale or
// missing shutdown time / session history entry.
static void recordShutdownTimestamp() {
  time_t t = time(nullptr);
  if (t > 100000 && gSettings->sessionStartEpoch > 0) {
    gSettings->lastAliveEpoch = (uint32_t)t;
    Storage::save(*gSettings);
  }
}

static bool checkAuth() {
  const bool readOnly = httpServer.method() == HTTP_GET && (httpServer.uri() == "/" || httpServer.uri() == "/status" || httpServer.uri() == "/systemsettings");
  if (!readOnly && !Esg06::mutationAllowed(httpServer, httpServer.client().localIP().toString())) {
    httpServer.send(403, "text/plain", "Cross-origin request blocked"); return false;
  }
  if (!strlen(gSettings->dashboardUsername) || !strlen(gSettings->dashboardPassword) ||
      strcmp(gSettings->dashboardPassword, DEFAULT_DASHBOARD_PASSWORD) == 0) {
    httpServer.send_P(403, PSTR("text/plain"), PSTR("Configure the device in the ESG app")); return false;
  }
  if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) && !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::allowed(httpServer.uri()) && EsgFamily::homeLan(httpServer) && httpServer.authenticate("esg-family", EsgFamily::token())) return true;
  if (httpServer.authenticate(gSettings->dashboardUsername, gSettings->dashboardPassword)) {
    return true;
  }
  httpServer.requestAuthentication();
  return false;
}

static void handleRoot() {
  if (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) {
    httpServer.send_P(200, "text/html; charset=utf-8", SETUP_HTML);
    return;
  }
  if (!checkAuth()) return;
  httpServer.sendHeader(F("X-Frame-Options"), F("DENY"));
  httpServer.sendHeader(F("Cache-Control"), F("no-store"));
  httpServer.send_P(200, "text/html; charset=utf-8", EMERGENCY_HTML);
}

static String esg06Seconds(uint64_t ms) {
  char value[24]; snprintf(value,sizeof(value),"%llu",static_cast<unsigned long long>(ms/1000ULL));
  return String(value);
}
static String systemSettingsText() {
  unsigned long muteElapsed = *gMuteStartMillis > 0 ? (millis()-*gMuteStartMillis)/1000 : 0;
  long estopRemaining = 0;
  if (*gEStopActive) {
    long elapsed = (millis()-*gEStopStartMillis)/1000;
    long total = (long)EMERGENCY_STOP_DURATION_MIN*60;
    estopRemaining = total-elapsed; if (estopRemaining<0) estopRemaining=0;
  }
  String s = "Current System Settings\n\n";
  s += "Night Mode: " + String(gSettings->nightMode ? "ON":"OFF") + "\n";
  s += "Pause Telegram Alerts: " + String(!gSettings->alarmEnabled ? "ON":"OFF");
  if (!gSettings->alarmEnabled) s += " (paused " + String(muteElapsed) + "s)";
  s += "\n";
  s += "Emergency Stop: " + String(*gEStopActive ? "ON":"OFF");
  if (*gEStopActive) s += " (resumes in " + String(estopRemaining) + "s)";
  s += "\n";
  s += "Buzzer Hardware: " + String(gSettings->buzzerMasterEnabled ? "ON":"OFF") + "\n";
  return s;
}

static void handleSystemSettings() { if (!checkAuth()) return;
  String s = systemSettingsText();
  httpServer.send(200, "text/plain", s);
}

static void handleStatusOptions() {
  // CORS preflight — browsers send this before a cross-origin request
  // with a custom Authorization header (used when another device's
  // dashboard polls THIS device's /status for the "Other Devices" card).
  // No auth check here — preflight requests never carry credentials.



  httpServer.send(204);
}

static String esgJsonEscape(const String &value) {
  String out;
  out.reserve(value.length() + 8);
  const char hex[] = "0123456789abcdef";
  for (unsigned int i = 0; i < value.length(); ++i) {
    unsigned char c = (unsigned char)value[i];
    if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
    else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
    else { out += (char)c; }
  }
  return out;
}

static void handleStatus() {

  if (!checkAuth()) return;
const bool familyViewer = !(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) &&
      !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::homeLan(httpServer) &&
      httpServer.authenticate("esg-family", EsgFamily::token()) &&
      !httpServer.authenticate(gSettings->dashboardUsername, gSettings->dashboardPassword);
  float distanceCm = (gLastDistanceCm != nullptr) ? *gLastDistanceCm : -1.0f;
  bool distanceValid = (distanceCm > 0);
  bool calibrated = Esg15::usableTrigger(gSettings->triggerDistanceCm);
  String wifiModeStr = (WiFiManager::getMode()==WiFiManager::MODE_STATION) ? "Station":"Access Point";

  unsigned long muteElapsed = *gMuteStartMillis > 0 ? (millis()-*gMuteStartMillis)/1000 : 0;
  long estopRemaining = 0;
  if (*gEStopActive) {
    long elapsed = (millis()-*gEStopStartMillis)/1000;
    long total = (long)EMERGENCY_STOP_DURATION_MIN*60;
    estopRemaining = total-elapsed; if (estopRemaining<0) estopRemaining=0;
  }

  long lastTrig = Alarm::getLastTriggerMillis()>0 ? (millis()-Alarm::getLastTriggerMillis())/1000 : -1;
  long lastAlert = Notify::getLastAlertMillis()>0 ? (millis()-Notify::getLastAlertMillis())/1000 : -1;

  String json = "{";
  json.reserve(2400);
  json += "\"firmwareName\":\"" + String(FIRMWARE_NAME) + "\",";
  json += "\"firmwareVersion\":\"" + String(FIRMWARE_VERSION) + "\",";
  json += "\"persistenceBlocked\":" + String(Storage::persistenceBlocked() ? "true" : "false") + ",";
  json += "\"buildId\":\"" + String(ESG_BUILD_ID) + "\",";
  json += "\"buildRole\":\"sensor\",";
  json += "\"cpuMHz\":" + String(ESP.getCpuFreqMHz()) + ",";
  json += "\"peerAuthMode\":\"multi-peer-hmac-candidate\",";
  json += "\"freeHeapBytes\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"uptimeSeconds\":" + String(millis() / 1000UL) + ",";
  json += "\"testMode\":" + String(Notify::isTestMode() ? "true" : "false") + ",";
  json += "\"armed\":" + String(*gArmed ? "true":"false") + ",";
  json += "\"alarmEnabled\":" + String(gSettings->alarmEnabled ? "true":"false") + ","; // Telegram mute state — despite the field's historical name, this ONLY gates Telegram alerts, not the buzzer
  json += "\"armedByNightMode\":" + String(*gArmedByNightMode ? "true":"false") + ",";
  json += "\"alarmActive\":" + String(Alarm::isActive() ? "true":"false") + ",";
  json += "\"alarmEventKind\":\"" + String(Alarm::eventKind()) + "\",";
  json += "\"alarmDeliveryPending\":" + String(Alarm::deliveryPending() ? "true" : "false") + ",";
  json += "\"alarmTargets\":" + String(Alarm::deliveryTargets()) + ",";
  json += "\"alarmAcknowledged\":" + String(Alarm::deliveryAcknowledged()) + ",";
  json += "\"distanceValid\":" + String(distanceValid ? "true":"false") + ",";
  json += "\"distanceCm\":" + String(distanceCm,4) + ",";
  json += "\"calibrated\":" + String(calibrated ? "true":"false") + ",";
  json += "\"calibrating\":" + String(Calibration::isRunning() ? "true":"false") + ",";
  json += "\"calibrationPercent\":" + String(Calibration::percent()) + ",";
  json += "\"triggerDistanceCm\":" + String(gSettings->triggerDistanceCm,1) + ",";
  json += "\"wallDistanceCm\":" + String(gSettings->wallDistanceCm,1) + ",";
  json += "\"lastCalibrationEpoch\":" + String((long)gSettings->lastCalibrationEpoch) + ",";
  json += "\"triggerCount\":" + String(Alarm::getTriggerCount()) + ",";
  json += "\"wifiMode\":\"" + wifiModeStr + "\",";
  json += "\"ipAddress\":\"" + WiFiManager::getIPAddress() + "\",";
  json += "\"ssid\":\"" + esgJsonEscape(String(gSettings->wifiSSID)) + "\",";
  json += "\"rssi\":" + String(WiFiManager::getRSSI()) + ",";
  json += "\"resetReason\":\"" + esgJsonEscape(ESP.getResetReason()) + "\",";
  json += "\"uptimeSec\":" + String(millis()/1000) + ",";
  json += "\"nightMode\":" + String(gSettings->nightMode ? "true":"false") + ",";
  json += "\"muted\":" + String(!gSettings->alarmEnabled ? "true":"false") + ",";
  json += "\"muteElapsedSec\":" + String(muteElapsed) + ",";
  json += "\"estopActive\":" + String(*gEStopActive ? "true":"false") + ",";
  json += "\"estopRemainingSec\":" + String(estopRemaining) + ",";
  json += "\"lastTriggerSecAgo\":" + String(lastTrig) + ",";
  json += "\"botConfigured\":" + String(Notify::isConfigured() ? "true":"false") + ",";
  json += "\"todayIntrusions\":" + String(Stats::getTodayIntrusions()) + ",";
  json += "\"sensorHealth\":\"" + Stats::getSensorHealth() + "\",";
  json += "\"sensorFrozen\":" + String(Stats::isSensorFrozen() ? "true":"false") + ",";
  json += "\"minDistToday\":" + String(Stats::getMinDistanceToday(),1) + ",";
  json += "\"maxDistToday\":" + String(Stats::getMaxDistanceToday(),1) + ",";
  json += "\"avgDistToday\":" + String(Stats::getAvgDistanceToday(),1) + ",";
  json += "\"sensorHz\":" + String(Stats::getSensorUpdateRateHz(),1) + ",";
  json += "\"lastAlertSecAgo\":" + String(lastAlert) + ",";
  json += "\"lastAlertEpoch\":" + String((long)Notify::getLastAlertEpoch()) + ",";
  json += "\"totalAlertsSent\":" + String(Notify::getTotalSent()) + ",";
  json += "\"telegramPending\":" + String(Notify::pendingCount()) + ",";
  json += "\"todayAlerts\":" + String(Stats::getTodayAlerts()) + ",";
  json += "\"protectionSec\":" + esg06Seconds(Stats::getProtectionTimeMs()) + ",";
  json += "\"detectionEligibleSec\":" + esg06Seconds(Stats::getDetectionEligibleTimeMs()) + ",";
  json += "\"pauseSec\":" + esg06Seconds(Stats::getPauseTimeMs()) + ",";
  json += "\"estopTotalSec\":" + esg06Seconds(Stats::getEstopTimeMs()) + ",";
  json += "\"longestArmedSec\":" + esg06Seconds(Stats::getLongestArmedMs()) + ",";
  json += "\"buzzerMasterEnabled\":" + String(gSettings->buzzerMasterEnabled ? "true":"false") + ",";
  json += "\"shortBuzzerSec\":" + String(gSettings->alarmDurationSec) + ",";
  json += "\"longBuzzerSec\":" + String(gSettings->longTermBuzzerDurationSec) + ",";
  json += "\"sustainedThresholdSec\":" + String(gSettings->sustainedThresholdSec) + ",";
  json += "\"shortBuzzerPattern\":" + String(gSettings->shortTermBuzzerPattern) + ",";
  json += "\"longBuzzerPattern\":" + String(gSettings->longTermBuzzerPattern) + ",";
  json += "\"deviceName\":\"" + esgJsonEscape(String(gSettings->deviceName)) + "\",";
  json += "\"deviceId\":\"" + esgJsonEscape(String(gSettings->deviceId)) + "\",";
  json += "\"currentMode\":\"" + esgJsonEscape(String(gSettings->currentMode)) + "\",";
  json += "\"notifyOtherEnabled\":" + String(gSettings->notifyOtherEnabled ? "true" : "false") + ",";
  json += "\"nightStartHour\":" + String(gSettings->nightStartHour) + ",";
  json += "\"nightEndHour\":" + String(gSettings->nightEndHour) + ",";
  json += "\"telegramChatId2\":\"" + (familyViewer ? String("") : esgJsonEscape(String(gSettings->telegramChatId2))) + "\",";
  json += "\"telegramChatId3\":\"" + (familyViewer ? String("") : esgJsonEscape(String(gSettings->telegramChatId3))) + "\",";
  json += "\"exitDelaySec\":" + String(gSettings->exitDelaySec) + ",";
  json += "\"entryDelaySec\":" + String(gSettings->entryDelaySec) + ",";
  json += "\"sensitivityProfile\":" + String(gSettings->sensitivityProfile) + ",";

  // --- Multi-buzzer arrays ---
  {
    String ipsArr = "[", reachArr = "[", sinceArr = "[", hist1Arr = "[", hist2Arr = "[";
    bool first = true;
    for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
      if (strlen(gSettings->buzzerIps[i]) == 0) continue;
      if (!first) { ipsArr += ","; reachArr += ","; sinceArr += ","; hist1Arr += ","; hist2Arr += ","; }
      ipsArr += "\"" + esgJsonEscape(Alarm::peerDisplayAddress(String(gSettings->buzzerIps[i]))) + "\"";
      reachArr += Alarm::isBuzzerSlotReachable(i) ? "true" : "false";
      sinceArr += String((long)Alarm::getBuzzerConnectedSince(i));

      uint32_t c1, d1, c2, d2;
      Alarm::getBuzzerHistory(i, 0, c1, d1);
      Alarm::getBuzzerHistory(i, 1, c2, d2);
      hist1Arr += "{\"c\":" + String((long)c1) + ",\"d\":" + String((long)d1) + "}";
      hist2Arr += "{\"c\":" + String((long)c2) + ",\"d\":" + String((long)d2) + "}";
      first = false;
    }
    ipsArr += "]"; reachArr += "]"; sinceArr += "]"; hist1Arr += "]"; hist2Arr += "]";
    json += "\"buzzerIps\":" + ipsArr + ",";
    json += "\"buzzerReachableList\":" + reachArr + ",";
    json += "\"buzzerConnectedSince\":" + sinceArr + ",";
    json += "\"buzzerHistory1\":" + hist1Arr + ",";
    json += "\"buzzerHistory2\":" + hist2Arr + ",";
  }

  json += "\"buzzerReachable\":" + String(Alarm::isBuzzerReachable() ? "true":"false") + ",";

  // --- Diagnostics ---
  {
    long lastShutdown = -1;
    String histStartArr = "[", histEndArr = "[";
    int count = gSettings->historyCount;
    int shown = (count < 5) ? count : 5;
    for (int n = 0; n < shown; n++) {
      int idx = ((count - 1 - n) % 5 + 5) % 5;
      if (n > 0) { histStartArr += ","; histEndArr += ","; }
      histStartArr += String(gSettings->historyStart[idx]);
      histEndArr += String(gSettings->historyEnd[idx]);
      if (n == 0) lastShutdown = gSettings->historyEnd[idx];
    }
    histStartArr += "]"; histEndArr += "]";
    json += "\"lastShutdownEpoch\":" + String(lastShutdown) + ",";
    json += "\"historyStart\":" + histStartArr + ",";
    json += "\"historyEnd\":" + histEndArr + ",";
    json += "\"sessionStartEpoch\":" + String((long)gSettings->sessionStartEpoch);
  }
  json += "}";
  httpServer.send(200, "application/json", json);
}

extern unsigned long entryGraceUntilMillis;
extern unsigned long exitGraceUntilMillis;
extern bool exitGraceConfirmPending;
extern bool nightDisarmSuppressed;
#if 1
static String esgControlNonce;
static unsigned long esgControlAt = 0;
static String esgControlAction;
static String esgControlRequestNonce;
static bool esgControlSilent = false;
static bool esgControlAuthorized = false;
static void esgControlReply(int code, const char *message) {
  if (!esgControlAuthorized) { httpServer.send(code, "text/plain", message); return; }
  const String status = String(code);
  const String proof = EsgIdentity::sign("esg-control-ack-v1:sensor:" + esgControlRequestNonce + ":" + esgControlAction + ":" + (esgControlSilent ? "1" : "0") + ":" + status);
  if (proof.length() != 64) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
  httpServer.sendHeader("Cache-Control", "no-store");
  httpServer.sendHeader("X-ESG-Control-Ack", proof);
  httpServer.send(code, "text/plain", message);
}
#else
static void esgControlReply(int code, const char *message) { httpServer.send(code, "text/plain", message); }
#endif
static bool esgControlAuth() {
#if 1
  if (esgControlAuthorized) return true;
#endif
  return checkAuth();
}
static bool esgSilentControl() {
#if 1
  if (esgControlAuthorized) return esgControlSilent;
#endif
  return httpServer.hasArg("silent");
}

static void handleArm() { if (!esgControlAuth()) return;
  if (Calibration::isRunning()) { esgControlReply(409, "Calibration in progress; wait before arming"); return; }
  bool wasArmed = *gArmed;
  const bool priorSavedArmed=gSettings->armed;
  gSettings->armed=true;
  if (!Storage::save(*gSettings)) { gSettings->armed=priorSavedArmed; esgControlReply(503, "Persistence failed; live arm state unchanged; recovery required"); return; }
  *gArmed=true; *gArmedByNightMode=false; nightDisarmSuppressed=false;
  esgControlReply(200, "OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  bool silent = esgSilentControl(); // set by the app during a mode-change, which sends its own single consolidated message instead
  if (!wasArmed) {
    if (gSettings->exitDelaySec > 0) {
      exitGraceUntilMillis = millis() + (unsigned long)gSettings->exitDelaySec * 1000UL;
      if (exitGraceUntilMillis == 0) exitGraceUntilMillis = 1;
      exitGraceConfirmPending = !silent; // only owe a confirmation later if this arm wasn't itself silent
      if (!silent) {
        Notify::sendTextMessage("🚪 Arming in " + String(gSettings->exitDelaySec) + " seconds\n\nLeave now if you're heading out. The sensor won't watch until this window closes.");
      }
    } else if (!silent) {
      Notify::sendTextMessage("🛡️ System Armed");
    }
  }
}
static void handleDisarm() { if (!esgControlAuth()) return;
  bool wasArmed = *gArmed;
  const bool priorSavedArmed=gSettings->armed;
  gSettings->armed=false;
  if (!Storage::save(*gSettings)) { gSettings->armed=priorSavedArmed; esgControlReply(503, "Persistence failed; live arm state unchanged; recovery required"); return; }
  *gArmed=false; *gArmedByNightMode=false; nightDisarmSuppressed=true;
  esgControlReply(200, "OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  bool silent = esgSilentControl();
  // Cancel any pending exit-delay window or entry-delay grace period —
  // disarming should always immediately stand everything down, not
  // leave a countdown quietly running toward an alarm that no longer
  // makes sense.
  exitGraceUntilMillis = 0;
  exitGraceConfirmPending = false;
  entryGraceUntilMillis = 0;
  if (wasArmed && !silent) Notify::sendTextMessage("🔓 System Disarmed");
}
// Records which mode the app just applied to this device — purely a
// label for /status to report back later. The app still makes its own
// separate arm/nightmode/telegram calls; this endpoint doesn't trigger
// any of that itself, it just remembers the name so any phone (or the
// same phone after a reinstall) can find out what mode this device is
// actually in, instead of guessing from local app storage.
// Master toggle for the "Other Notifications" category (everything
// except security alerts, which always go through regardless).
static void handleSetNotifyOther() { if (!checkAuth()) return;
  if (httpServer.args()!=1 || !httpServer.hasArg("value") || (httpServer.arg("value")!="0" && httpServer.arg("value")!="1")) {
    httpServer.send(400,"text/plain","Expected exactly one value: 0 or 1"); return;
  }
  const bool prior=gSettings->notifyOtherEnabled;
  gSettings->notifyOtherEnabled = httpServer.arg("value") == "1";
  if (!Storage::save(*gSettings)) { gSettings->notifyOtherEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
}
// Lets the app set a custom Night Mode window (default 22:00-07:00)
// instead of the old fixed hours, applied on every saved device at
// once from Settings.
static void handleSetNightSchedule() { if (!checkAuth()) return;
  unsigned startHr=0,endHr=0;
  if (httpServer.args()!=2 || !httpServer.hasArg("start") || !httpServer.hasArg("end") ||
      !Esg15::unsignedField(httpServer.arg("start").c_str(),23,startHr) ||
      !Esg15::unsignedField(httpServer.arg("end").c_str(),23,endHr)) {
    httpServer.send(400,"text/plain","Expected start/end hours 0-23"); return;
  }
  const uint8_t priorStart=gSettings->nightStartHour,priorEnd=gSettings->nightEndHour;
  gSettings->nightStartHour = (uint8_t)startHr;
  gSettings->nightEndHour = (uint8_t)endHr;
  if (!Storage::save(*gSettings)) { gSettings->nightStartHour=priorStart; gSettings->nightEndHour=priorEnd; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
}
// Combined authenticated mode application: one save, no per-step WAN work.
static void handleApplyMode() { if (!checkAuth()) return;
  if (httpServer.args() != 1 || !httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing mode"); return; }
  const String value = httpServer.arg("value");
  if (value != "off" && value != "home" && value != "red_alert" && value != "test") {
    httpServer.send(400,"text/plain","Invalid mode"); return;
  }
  const bool wasArmed = *gArmed;
  const bool targetArmed = value == "red_alert" || value == "test";
  const bool changed = String(gSettings->currentMode) != value;
  const bool priorArmed=gSettings->armed,priorNight=gSettings->nightMode,priorEnabled=gSettings->alarmEnabled;
  char priorMode[sizeof(gSettings->currentMode)]; memcpy(priorMode,gSettings->currentMode,sizeof(priorMode));
  gSettings->armed = targetArmed;
  gSettings->nightMode = value == "home";
  if (value != "off") gSettings->alarmEnabled = true;
  value.toCharArray(gSettings->currentMode, sizeof(gSettings->currentMode));
  if (!Storage::save(*gSettings)) {
    gSettings->armed=priorArmed; gSettings->nightMode=priorNight; gSettings->alarmEnabled=priorEnabled;
    memcpy(gSettings->currentMode,priorMode,sizeof(priorMode));
    httpServer.send(503,"text/plain","Persistence failed; live mode unchanged; recovery required"); return;
  }
  *gArmed=targetArmed; *gArmedByNightMode=false; nightDisarmSuppressed=false;
  Notify::setTestMode(value == "test");
  if (!targetArmed) { exitGraceUntilMillis = 0; exitGraceConfirmPending = false; entryGraceUntilMillis = 0; }
  else if (!wasArmed && gSettings->exitDelaySec > 0) {
    exitGraceUntilMillis = millis() + (unsigned long)gSettings->exitDelaySec * 1000UL;
    if (exitGraceUntilMillis == 0) exitGraceUntilMillis = 1;
    exitGraceConfirmPending = false;
  }
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  if (changed) Notify::sendTextMessage("Mode Activated: " + value);
}
static void handleSetMode() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="value") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing value"); return; }
  String value = httpServer.arg("value");
  if (value != "off" && value != "home" && value != "red_alert" && value != "test") {
    httpServer.send(400,"text/plain","Invalid value"); return;
  }
  bool changed = String(gSettings->currentMode) != value;
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  value.toCharArray(gSettings->currentMode, sizeof(gSettings->currentMode));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  if (!changed) return; // re-applying the same mode you're already in, nothing new to report
  String label = value == "off" ? "Off" : value == "home" ? "Home" :
                 value == "red_alert" ? "Red Alert" : value == "test" ? "Test" : value;
  String extra = value == "test" ? "\n\nWalk in front of the sensor to verify the full chain. Every alert while this is on is tagged as a test." : "";
  Notify::sendTextMessage("🔁 " + label + " Mode Activated" + extra);
}
static void sendAlarmDeliveryResult() {
  const int code = Alarm::deliveryComplete()
      ? 200
      : (Alarm::deliveryPending() ? 202 : 503);
  httpServer.send(code, "text/plain",
    String(Alarm::deliveryPending() ? "Delivery queued; check status; " : "") + "Peer acknowledgements: " + String(Alarm::deliveryAcknowledged()) + "/" + String(Alarm::deliveryTargets()) + "; physical output not verified");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
}
static void handleTest() { if (!checkAuth()) return;
  if (Alarm::deliveryPending() || Alarm::isActive()) { httpServer.send_P(409, PSTR("text/plain"), PSTR("Alarm delivery in progress")); return; }
  Alarm::testBuzzer(*gSettings); sendAlarmDeliveryResult(); }
static void handlePanic() { if (!checkAuth()) return;
  Alarm::triggerManualPanic(*gSettings);
  sendAlarmDeliveryResult();
  Notify::sendTextMessage("🆘 PANIC BUTTON PRESSED\n\nManually triggered from the app. Check peer delivery and physical buzzer output.\n\nTime: " + Notify::currentTimeString(), true, true);
}
static void handleStop() { if (!checkAuth()) return; Alarm::emergencyStop(*gSettings); sendAlarmDeliveryResult(); }
static void handleBuzzerOn() { if (!checkAuth()) return; const bool prior=gSettings->buzzerMasterEnabled; gSettings->buzzerMasterEnabled = true; if (!Storage::save(*gSettings)) { gSettings->buzzerMasterEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; } httpServer.send(200,"text/plain","OK"); Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT); }
static void handleBuzzerOff() { if (!checkAuth()) return; const bool prior=gSettings->buzzerMasterEnabled; gSettings->buzzerMasterEnabled = false; if (!Storage::save(*gSettings)) { gSettings->buzzerMasterEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; } httpServer.send(200,"text/plain","OK"); Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT); }
static void handleRestart() { if (!checkAuth()) return;
  recordShutdownTimestamp();
  httpServer.send(200,"text/plain","Restarting");
  delay(300); ESP.restart();
}

static void webCalibrationProgress(int percent) { Serial.printf("[CALIBRATION] %d%%\n",percent); }
static void webCalibrationFinished(bool ok) {
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  if (ok) {
    Notify::sendTextMessage("📐 Calibration Complete\n\nBaseline Distance: " + String(gSettings->wallDistanceCm,1) +
                             " cm\nTrigger Distance: " + String(gSettings->triggerDistanceCm,1) + " cm");
  } else {
    Notify::sendTextMessage("📐 Calibration FAILED\n\nCheck sensor wiring/placement and try again.");
  }
}
static void handleCalibrate() { if (!checkAuth()) return;
  if (*gArmed || Alarm::deliveryPending() || Alarm::isActive()) {
    httpServer.send(409, "text/plain", "Disarm and stop active alarm before calibration"); return;
  }
  if (Calibration::isRunning()) {
    httpServer.send(409, "text/plain", "Calibration already in progress"); return;
  }
  if (!Calibration::start(*gSettings, webCalibrationProgress, webCalibrationFinished)) {
    httpServer.send(503, "text/plain", "Unable to start calibration"); return;
  }
  httpServer.send(202, "text/plain", "Calibration started");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
}

static bool esg15UniqueArg(const char *name) {
  unsigned count=0;
  for (unsigned i=0; i<httpServer.args(); ++i) if (httpServer.argName(i)==name) ++count;
  return count==1;
}
static bool esg15UIntArg(const char *name,unsigned maximum,unsigned &out) {
  return esg15UniqueArg(name) && Esg15::unsignedField(httpServer.arg(name).c_str(),maximum,out);
}
static void handleSetTrigger() { if (!checkAuth()) return;
  if (Calibration::isRunning()) { httpServer.send(409,"text/plain","Calibration in progress; wait before updating trigger"); return; }
  if (!httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing value"); return; }
  float val = 0;
  if (!esg15UniqueArg("value") || !Esg15::distanceField(httpServer.arg("value").c_str(), val)) {
    httpServer.send(400,"text/plain","Out of range"); return;
  }
  const float prior = gSettings->triggerDistanceCm;
  gSettings->triggerDistanceCm = val;
  if (!Storage::save(*gSettings)) { gSettings->triggerDistanceCm=prior; httpServer.send(503,"text/plain","Persistence failed; refresh and check recovery"); return; }
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
}

static void handleSetDeviceInfo() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="name" && arg!="id") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("name") || !httpServer.hasArg("id")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  String name = httpServer.arg("name");
  String id = httpServer.arg("id");
  if (!Esg17::cleanText(name) || !Esg17::cleanText(id) || name.length()==0 || name.length()>=sizeof(gSettings->deviceName) ||
      id.length()==0 || id.length()>=sizeof(gSettings->deviceId)) {
    httpServer.send(400,"text/plain","Empty or too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  name.toCharArray(gSettings->deviceName, sizeof(gSettings->deviceName));
  id.toCharArray(gSettings->deviceId, sizeof(gSettings->deviceId));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetAuth() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="username" && arg!="password") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("username") || !httpServer.hasArg("password")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  String user = httpServer.arg("username");
  String pass = httpServer.arg("password");
  if (!Esg17::cleanText(user) || !Esg17::cleanText(pass) || user.length()==0 || user.length()>=sizeof(gSettings->dashboardUsername) ||
      pass.length()<12 || pass.length()>=sizeof(gSettings->dashboardPassword)) {
    httpServer.send(400,"text/plain","Empty or too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  user.toCharArray(gSettings->dashboardUsername, sizeof(gSettings->dashboardUsername));
  pass.toCharArray(gSettings->dashboardPassword, sizeof(gSettings->dashboardPassword));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
  Notify::sendTextMessage("🔐 Dashboard Login Updated\n\nUsername: " + user + "\n(Password changed — not shown for security.)");
}

static void handleFactoryReset() { if (!checkAuth()) return;
  if (*gArmed || Alarm::isActive() || Alarm::deliveryPending() || Calibration::isRunning()) { httpServer.send(409,"text/plain","Disarm, stop alarm, and finish calibration before reset"); return; }
  if (!Storage::factoryReset()) { httpServer.send(503,"text/plain","Reset persistence failed"); return; }
  httpServer.send(200,"text/plain","Reset persisted; restarting");

  // Wipe EVERY piece of persisted state (Settings struct, via defaults())
  // AND every RAM-only counter/history the other modules keep (trigger
  // counts, buzzer connect history, alert totals, session stats). The
  // restart below re-initializes all of RAM anyway, but resetting these
  // explicitly here means the reset is visibly complete immediately,
  // instead of only appearing correct once the restart finishes.
  Alarm::resetAll();
  Stats::resetAll();
  Notify::resetStats();
  *gArmed = false;              // matches Storage::defaults().armed = false
  *gArmedByNightMode = false;
  *gEStopActive = false;
  *gEStopStartMillis = 0;
  *gMuteStartMillis = 0;
  if (gLastDistanceCm != nullptr) *gLastDistanceCm = -1.0f;

  delay(300);
  ESP.restart();
}

static void handleSetSiblings() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="list") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("list")) { httpServer.send(400,"text/plain","Missing list"); return; }
  String list = httpServer.arg("list");
  if (list.length() >= sizeof(gSettings->siblingDevices)) {
    httpServer.send(400,"text/plain","Too long — remove a device or shorten entries"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  list.toCharArray(gSettings->siblingDevices, sizeof(gSettings->siblingDevices));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetBuzzerIps() { if (!checkAuth()) return;
  if(!gArmed || *gArmed || Alarm::isActive() || Alarm::deliveryPending()) {
    httpServer.send(409,"text/plain","Disarm and clear alarm before changing peer targets"); return;
  }
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="list") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("list")) { httpServer.send(400,"text/plain","Missing list"); return; }
  String list = httpServer.arg("list");

  // Validate the entire request before touching the current alarm targets.
  char nextIps[MAX_BUZZER_UNITS][16] = {};
  int slot=0, start=0;
  while (start < int(list.length())) {
    int sep=list.indexOf(';',start);
    String entry=sep<0?list.substring(start):list.substring(start,sep);
    IPAddress parsed;
    if (slot>=MAX_BUZZER_UNITS || !parsed.fromString(entry) || parsed.toString()!=entry) {
      httpServer.send(400,"text/plain","Invalid Buzzer list"); return;
    }
    const String label=Alarm::peerLabelForAddress(entry);
    if(!label.length()) { httpServer.send(409,"text/plain","Buzzer not wirelessly linked or not yet authenticated on LAN"); return; }
    for(int i=0;i<slot;i++) if(label==nextIps[i]) { httpServer.send(400,"text/plain","Duplicate Buzzer peer"); return; }
    label.toCharArray(nextIps[slot++],sizeof(nextIps[0]));
    if(sep<0) break;
    start=sep+1;
    if(start==int(list.length())) { httpServer.send(400,"text/plain","Invalid Buzzer list"); return; }
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  for(int i=0;i<MAX_BUZZER_UNITS;i++) memcpy(gSettings->buzzerIps[i],nextIps[i],sizeof(nextIps[i]));

  // Keep legacy single-IP field in sync (slot 0) for backward compatibility.
  strncpy(gSettings->buzzerDeviceIp, gSettings->buzzerIps[0], sizeof(gSettings->buzzerDeviceIp)-1);
  gSettings->buzzerDeviceIp[sizeof(gSettings->buzzerDeviceIp)-1] = '\0';

  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleRemoveBuzzerIp() { if (!checkAuth()) return;
  if (!gArmed || *gArmed || Alarm::isActive() || Alarm::deliveryPending()) {
    httpServer.send(409,"text/plain","Disarm and clear alarm before changing peer targets"); return;
  }
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="ip") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("ip")) { httpServer.send(400,"text/plain","Missing ip"); return; }
  String ip = httpServer.arg("ip");
  IPAddress parsed;
  if (!parsed.fromString(ip) || parsed.toString()!=ip) { httpServer.send(400,"text/plain","Invalid IP"); return; }

  // Rebuild the list without this IP (keeps remaining entries compacted
  // at the front, matching how handleSetBuzzerIps lays them out).
  char remaining[MAX_BUZZER_UNITS][16];
  int keptCount = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (strlen(gSettings->buzzerIps[i]) == 0) continue;
    if (ip.equals(String(gSettings->buzzerIps[i])) || ip.equals(Alarm::peerDisplayAddress(String(gSettings->buzzerIps[i])))) continue; // remove by logical slot or authenticated address
    strncpy(remaining[keptCount], gSettings->buzzerIps[i], sizeof(remaining[keptCount])-1);
    remaining[keptCount][sizeof(remaining[keptCount])-1] = '\0';
    keptCount++;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (i < keptCount) strncpy(gSettings->buzzerIps[i], remaining[i], sizeof(gSettings->buzzerIps[i]));
    else gSettings->buzzerIps[i][0] = '\0';
  }
  strncpy(gSettings->buzzerDeviceIp, gSettings->buzzerIps[0], sizeof(gSettings->buzzerDeviceIp)-1);
  gSettings->buzzerDeviceIp[sizeof(gSettings->buzzerDeviceIp)-1] = '\0';

  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetBuzzerTimes() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="short" && arg!="long" && arg!="threshold" && arg!="shortPattern" && arg!="longPattern") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("short") || !httpServer.hasArg("long") || !httpServer.hasArg("threshold")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  unsigned shortSec=0,longSec=0,thresholdSec=0;
  unsigned shortPattern=gSettings->shortTermBuzzerPattern,longPattern=gSettings->longTermBuzzerPattern;
  if (!esg15UIntArg("short",120,shortSec) || shortSec<1 ||
      !esg15UIntArg("long",300,longSec) || longSec<1 ||
      !esg15UIntArg("threshold",600,thresholdSec) || thresholdSec<2 ||
      (httpServer.hasArg("shortPattern") && !esg15UIntArg("shortPattern",4,shortPattern)) ||
      (httpServer.hasArg("longPattern") && !esg15UIntArg("longPattern",4,longPattern)) ||
      shortPattern<1 || shortPattern>4 || longPattern<1 || longPattern>4) {
    httpServer.send(400,"text/plain","Invalid duration or pattern"); return;
  }

  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  gSettings->alarmDurationSec = shortSec;
  gSettings->longTermBuzzerDurationSec = longSec;
  gSettings->sustainedThresholdSec = thresholdSec;
  gSettings->shortTermBuzzerPattern = shortPattern;
  gSettings->longTermBuzzerPattern = longPattern;
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetTelegram() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="token" && arg!="chatid") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("token") || !httpServer.hasArg("chatid")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  String token = httpServer.arg("token");
  String chatid = httpServer.arg("chatid");
  if (!Esg17::cleanText(token) || !Esg17::cleanText(chatid) || token.length()==0 || token.length()>=sizeof(gSettings->telegramBotToken) ||
      chatid.length()==0 || chatid.length()>=sizeof(gSettings->telegramChatId)) {
    httpServer.send(400,"text/plain","Too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  token.toCharArray(gSettings->telegramBotToken, sizeof(gSettings->telegramBotToken));
  chatid.toCharArray(gSettings->telegramChatId, sizeof(gSettings->telegramChatId));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
  Notify::sendTextMessage("✅ Telegram Bot Configuration Updated\n\nThis message confirms the new token/chat ID works.");
}

static void handleRemoveTelegram() { if (!checkAuth()) return;
  // Send the confirmation FIRST, using the still-valid credentials —
  // once cleared, isConfigured() becomes false and no message could go out.
  // Clear credentials only after verified persistence; no speculative disconnect notification.
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  gSettings->telegramBotToken[0] = '\0';
  gSettings->telegramChatId[0] = '\0';
  gSettings->telegramChatId2[0] = '\0';
  gSettings->telegramChatId3[0] = '\0';
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

// Manages the 2 EXTRA Telegram recipients (the primary one is set via
// /settelegram above, as part of bot setup). Either arg can be sent
// empty to clear that slot, letting a household add or remove phones
// without needing to redo the whole bot-token/primary-chat-id setup.
// Sets the exit/entry delay windows (seconds, 0 = instant/off).
static void handleSetDelays() { if (!checkAuth()) return;
  if (!httpServer.hasArg("exit") || !httpServer.hasArg("entry")) {
    httpServer.send(400,"text/plain","Missing exit/entry"); return;
  }
  unsigned exitSec=0, entrySec=0;
  if (!esg15UIntArg("exit",300,exitSec) || !esg15UIntArg("entry",300,entrySec)) {
    httpServer.send(400,"text/plain","Must be 0-300 seconds"); return;
  }
  const uint16_t oldExit=gSettings->exitDelaySec, oldEntry=gSettings->entryDelaySec;
  gSettings->exitDelaySec = (uint16_t)exitSec;
  gSettings->entryDelaySec = (uint16_t)entrySec;
  if (!Storage::save(*gSettings)) { gSettings->exitDelaySec=oldExit; gSettings->entryDelaySec=oldEntry; httpServer.send(503,"text/plain","Persistence failed; refresh and check recovery"); return; }
  httpServer.send(200,"text/plain","OK");
}
// Sets the sensitivity profile: 0=Pet-Friendly, 1=Normal, 2=High.
static void handleSetSensitivity() { if (!checkAuth()) return;
  if (!httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing value"); return; }
  unsigned value=0;
  if (!esg15UIntArg("value",2,value)) { httpServer.send(400,"text/plain","Must be 0, 1, or 2"); return; }
  const uint8_t prior = gSettings->sensitivityProfile;
  gSettings->sensitivityProfile = (uint8_t)value;
  if (!Storage::save(*gSettings)) { gSettings->sensitivityProfile=prior; httpServer.send(503,"text/plain","Persistence failed; refresh and check recovery"); return; }
  httpServer.send(200,"text/plain","OK");
}
static void handleSetExtraRecipients() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="chatid2" && arg!="chatid3") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  String chatid2 = httpServer.hasArg("chatid2") ? httpServer.arg("chatid2") : String(gSettings->telegramChatId2);
  String chatid3 = httpServer.hasArg("chatid3") ? httpServer.arg("chatid3") : String(gSettings->telegramChatId3);
  if (!Esg17::cleanText(chatid2) || !Esg17::cleanText(chatid3) || chatid2.length() >= sizeof(gSettings->telegramChatId2) ||
      chatid3.length() >= sizeof(gSettings->telegramChatId3)) {
    httpServer.send(400,"text/plain","Too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  chatid2.toCharArray(gSettings->telegramChatId2, sizeof(gSettings->telegramChatId2));
  chatid3.toCharArray(gSettings->telegramChatId3, sizeof(gSettings->telegramChatId3));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleNightOn() { if (!checkAuth()) return;
  bool wasOff = !gSettings->nightMode; // edge-detect, Vacation/Home mode may call this repeatedly even when already on
  const bool prior=gSettings->nightMode; gSettings->nightMode = true; if (!Storage::save(*gSettings)) { gSettings->nightMode=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  nightDisarmSuppressed = false;
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  bool silent = httpServer.hasArg("silent");
  if (wasOff && !silent) {
    Notify::sendTextMessage("🌙 Night Mode Enabled\n\nSystem will auto-arm between 10 PM and 7 AM.");
  }
}
static void handleNightOff() { if (!checkAuth()) return;
  bool wasOn = gSettings->nightMode;
  const bool prior=gSettings->nightMode; gSettings->nightMode = false; if (!Storage::save(*gSettings)) { gSettings->nightMode=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  nightDisarmSuppressed = false;
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  bool silent = httpServer.hasArg("silent");
  if (wasOn && !silent) {
    Notify::sendTextMessage("🌙 Night Mode Disabled");
  }
}
// Formats a duration in seconds as whichever unit reads most naturally
// (seconds under a minute, minutes under an hour, hours+minutes under
// a day, otherwise days) — used anywhere a "was off for X" duration
// gets shown, so it never reads as "10000 seconds".
static String formatDuration(unsigned long totalSeconds) {
  if (totalSeconds < 60) return String(totalSeconds) + (totalSeconds == 1 ? " second" : " seconds");
  unsigned long totalMinutes = totalSeconds / 60;
  if (totalMinutes < 60) return String(totalMinutes) + (totalMinutes == 1 ? " minute" : " minutes");
  unsigned long totalHours = totalMinutes / 60;
  unsigned long remMinutes = totalMinutes % 60;
  if (totalHours < 24) {
    String s = String(totalHours) + (totalHours == 1 ? " hour" : " hours");
    if (remMinutes > 0) s += " " + String(remMinutes) + (remMinutes == 1 ? " minute" : " minutes");
    return s;
  }
  unsigned long totalDays = totalHours / 24;
  return String(totalDays) + (totalDays == 1 ? " day" : " days");
}

static void handleMute() { if (!checkAuth()) return;
  const bool prior=gSettings->alarmEnabled;
  gSettings->alarmEnabled = false;
  if (!Storage::save(*gSettings)) { gSettings->alarmEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  *gMuteStartMillis = millis();
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  Notify::sendTextMessage("🔕 Telegram Alerts Paused\n\nPaused since: " + Notify::currentTimeString() +
                           "\nTelegram notifications are OFF until you resume them manually. The buzzer is unaffected, control it from the buzzer unit's own dashboard.", true);
}
static void handleUnmute() { if (!checkAuth()) return;
  unsigned long elapsed = (millis()-*gMuteStartMillis)/1000;
  const bool prior=gSettings->alarmEnabled;
  gSettings->alarmEnabled = true;
  if (!Storage::save(*gSettings)) { gSettings->alarmEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  bool silent = httpServer.hasArg("silent");
  if (!silent) {
    Notify::sendTextMessage("🔔 Telegram Alerts Resumed\n\nAlerts were paused for " + formatDuration(elapsed) +
                             ".\nTelegram notifications are fully active again.");
  }
}
static void handleTestModeOn() { if (!checkAuth()) return;
  Notify::setTestMode(true);
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  if (!httpServer.hasArg("silent")) {
    Notify::sendTextMessage("🧪 Test Mode Started\n\nWalk in front of the sensor to verify the full chain. Every alert while this is on is tagged as a test.");
  }
}
static void handleTestModeOff() { if (!checkAuth()) return;
  Notify::setTestMode(false);
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  if (!httpServer.hasArg("silent")) {
    Notify::sendTextMessage("✅ Test Mode Ended");
  }
}
static void handleEstopToggle() { if (!checkAuth()) return;
  bool activating = !*gEStopActive;
  if (activating) {
    *gEStopActive = true;
    *gEStopStartMillis = millis();
    Alarm::emergencyStop(*gSettings);
  } else {
    *gEStopActive = false;
  }
  httpServer.send(200,"text/plain","OK");
  Esg06::broadcastStateHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  if (activating) {
    long resumeIn = (long)EMERGENCY_STOP_DURATION_MIN*60;
    Notify::sendTextMessage("⛔ Emergency Stop Activated\n\nDuration: " + String(EMERGENCY_STOP_DURATION_MIN) +
                             " minutes\nActivated: " + Notify::currentTimeString() +
                             "\nAuto-resumes at: " + Notify::timeStringPlusSeconds(resumeIn));
  } else {
    Notify::sendTextMessage("✅ Emergency Stop Disabled\n\nMonitoring resumed manually at " + Notify::currentTimeString());
  }
}

static void handleSetWifi() {
  // The setup hotspot is not an authentication boundary. A secure build
  // requires wired login and TLS; a legacy AP must be provisioned over USB.
  if (!checkAuth()) return;
for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="ssid" && arg!="password") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("ssid")) { httpServer.send(400,"text/plain","Missing ssid"); return; }
  String ssid = httpServer.arg("ssid");
  String password = httpServer.arg("password");
  if (!Esg17::cleanText(ssid) || !Esg17::cleanText(password) || ssid.length()==0 || ssid.length()>=sizeof(gSettings->wifiSSID) || password.length()>=sizeof(gSettings->wifiPassword)) {
    httpServer.send(400,"text/plain","SSID/password empty or too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  ssid.toCharArray(gSettings->wifiSSID, sizeof(gSettings->wifiSSID));
  password.toCharArray(gSettings->wifiPassword, sizeof(gSettings->wifiPassword));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  WiFiManager::markWifiPending();
  recordShutdownTimestamp();
  httpServer.send(200,"text/plain","OK - restarting");
  Notify::sendTextMessage("📶 WiFi Settings Updated\n\nNew SSID: " + ssid + "\nReconnecting now...");
  const uint32_t flushStart = millis();
  while (Notify::pendingCount() > 0 && uint32_t(millis() - flushStart) < 1500UL) {
    Notify::servicePending();
    yield();
  }
  delay(200);
  ESP.restart();
}

namespace DashboardServer {

void begin(Settings *settingsPtr, bool *armedPtr, bool *armedByNightModePtr, float *lastDistanceCmPtr,
           bool *emergencyStopActivePtr, unsigned long *emergencyStopStartMillisPtr,
           unsigned long *muteStartMillisPtr) {
  gSettings = settingsPtr;
  gArmed = armedPtr;
  gArmedByNightMode = armedByNightModePtr;
  gLastDistanceCm = lastDistanceCmPtr;
  gEStopActive = emergencyStopActivePtr;
  gEStopStartMillis = emergencyStopStartMillisPtr;
  gMuteStartMillis = muteStartMillisPtr;

#if 1
#if 1
  // Fresh or physically requested AP provisioning. No factory login and no HTTP fallback.
  httpServer.on("/pair/family", HTTP_POST, []() { 
    if ((WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) || Esg13Direct::enabled() || Esg14::active() || !gSettings->wifiSSID[0] || !gSettings->dashboardUsername[0] || !gSettings->dashboardPassword[0] ||
        !EsgFamily::homeLan(httpServer) || httpServer.args()!=1 || httpServer.arg("mode")!="local" ||
        !Esg06::mutationAllowed(httpServer,WiFi.localIP().toString())) {
      httpServer.send(403,"text/plain","Home LAN required"); return;
    }
    httpServer.sendHeader("Cache-Control","no-store");
    httpServer.send(200,"text/plain",String("sensor:esg-family:")+EsgFamily::token());
  });
  httpServer.on("/pair/enroll", HTTP_POST, []() {
    if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT)) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup AP required")); return; }
    // The one-time code is checked only inside the private HTTPS server.
    if ((gSettings->wifiSSID[0] != 0 && !WiFiManager::isRecoveryMode()) || httpServer.args() != 1 || httpServer.arg("code") != "auto" || httpServer.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(httpServer, WiFi.softAPIP().toString()) || !EsgSetupCode::claim(httpServer.client().remoteIP())) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup claim rejected or expired")); return;
    }
    const char hexDigits[] = "0123456789abcdef";
    String key;
    if (!key.reserve(64)) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Enrollment unavailable")); return; }
    for (size_t i = 0; i < sizeof(EsgRuntime::identityKey); ++i) {
      const uint8_t value = EsgRuntime::identityKey[i];
      key += hexDigits[value >> 4]; key += hexDigits[value & 15];
    }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", String("sensor:") + key);
  });
  httpServer.on("/pair/wifi-scan", HTTP_GET, []() {
    if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) || WiFi.status() == WL_CONNECTED) { httpServer.send_P(403, PSTR("text/plain"), PSTR("setup only")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    if (!EsgConnectivity::requestSetupScan()) { httpServer.send_P(202, PSTR("text/plain"), PSTR("pending")); return; }
    httpServer.send(200, "text/plain", EsgConnectivity::setupScanText());
  });
  httpServer.on("/pair/setup", HTTP_GET, []() {
    Serial.printf("[TLS] Sensor setup GET reached; heap=%lu; maxblock=%lu\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
    if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT)) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup AP required")); return; }
    EsgSetupCode::touch();
    const String epoch = EsgIdentity::bootEpoch();
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(epoch.length() == 32 ? 200 : 503, "text/plain", epoch);
  });
  httpServer.on("/pair/setup", HTTP_POST, []() {
    static bool committed = false;
    if (committed || !(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) || (gSettings->wifiSSID[0] != 0 && !WiFiManager::isRecoveryMode()) || httpServer.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(httpServer, WiFi.softAPIP().toString()) || !EsgSetupCode::claimActive(httpServer.client().remoteIP())) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup AP required")); return; }
    if (httpServer.args() != 7 || !httpServer.hasArg("ssid") || !httpServer.hasArg("wifiPassword") ||
        !httpServer.hasArg("username") || !httpServer.hasArg("loginPassword") || !httpServer.hasArg("name") ||
        !httpServer.hasArg("epoch") || !httpServer.hasArg("mac")) { httpServer.send_P(400, PSTR("text/plain"), PSTR("Invalid setup fields")); return; }
    const String ssid = httpServer.arg("ssid"), wifiPass = httpServer.arg("wifiPassword");
    const String user = httpServer.arg("username"), login = httpServer.arg("loginPassword"), name = httpServer.arg("name");
    const String epoch = httpServer.arg("epoch");
    auto clean = [](const String &value) {
      for (size_t i = 0; i < value.length(); ++i) {
        const uint8_t c = (uint8_t)value[i];
        if (c < 32 || c == 127) return false;
      }
      return true;
    };
    if (ssid.length() == 0 || ssid.length() >= sizeof(gSettings->wifiSSID) || wifiPass.length() >= sizeof(gSettings->wifiPassword) ||
        user.length() == 0 || user.length() >= sizeof(gSettings->dashboardUsername) || user.indexOf(':') >= 0 ||
        login.length() < 12 || login.length() >= sizeof(gSettings->dashboardPassword) || name.length() == 0 || name.length() >= sizeof(gSettings->deviceName) ||
        !clean(ssid) || !clean(wifiPass) || !clean(user) || !clean(login) || !clean(name)) {
      httpServer.send_P(400, PSTR("text/plain"), PSTR("Invalid setup values")); return;
    }
    if (!EsgIdentity::validNonce(epoch) || epoch != EsgIdentity::bootEpoch()) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Expired setup challenge")); return; }
    auto field = [](const String &value) { return String(value.length()) + ":" + value; };
    const String message = String("esg-setup-v1:sensor:") + epoch + field(ssid) + field(wifiPass) + field(user) + field(login) + field(name);
    if (!EsgIdentity::equalMac(httpServer.arg("mac"), EsgIdentity::sign(message))) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup authentication failed")); return; }
    Esg17::LiveConfigGuard<Settings> setupGuard(*gSettings);
    if (!setupGuard.ready()) { httpServer.send(503,"text/plain","Setup memory unavailable"); return; }
    ssid.toCharArray(gSettings->wifiSSID, sizeof(gSettings->wifiSSID));
    wifiPass.toCharArray(gSettings->wifiPassword, sizeof(gSettings->wifiPassword));
    user.toCharArray(gSettings->dashboardUsername, sizeof(gSettings->dashboardUsername));
    login.toCharArray(gSettings->dashboardPassword, sizeof(gSettings->dashboardPassword));
    name.toCharArray(gSettings->deviceName, sizeof(gSettings->deviceName));
    if (!Storage::save(*gSettings)) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Setup persistence failed")); return; }
    setupGuard.commit();
    WiFiManager::markWifiPending();
    EsgSetupCode::close();
    committed = true;
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send_P(200, PSTR("text/plain"), PSTR("Setup persisted; restarting"));
    delay(500);
    ESP.restart();
  });
#endif
  httpServer.on("/pair/proof", HTTP_GET, []() {
    String proof = EsgIdentity::proof("sensor", httpServer.arg("nonce"));
    if (httpServer.args() != 1 || proof.length() != 64) { httpServer.send_P(400, PSTR("text/plain"), PSTR("Invalid challenge")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", proof);
  });
#endif
#if 1
  httpServer.on("/pair/alarm", HTTP_GET, []() {
    String n = httpServer.arg("nonce");
    if (httpServer.args() != 2 || !EsgIdentity::validNonce(n) || !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-alarm-query-v1:sensor:" + n))) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return; }
    String active = (Alarm::reportableActive()) ? "1" : "0";
    String count = String((uint32_t)(Alarm::reportedAlarmCount()));
    String proof = EsgIdentity::alarmProof("sensor", n, active, count);
    if (proof.length() != 64) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", active + "|" + count + "|" + proof);
  });
#endif
#if 1
  httpServer.on("/pair/alarm/v2", HTTP_GET, []() {
    const String n = httpServer.arg("nonce");
    if (httpServer.args() != 2 || !EsgIdentity::validNonce(n) ||
        !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-alarm-query-v2:sensor:" + n))) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return;
    }
    const String epoch = EsgIdentity::bootEpoch();
    const String active = (Alarm::reportableActive()) ? "1" : "0";
    const String count = String((uint32_t)(Alarm::reportedAlarmCount()));
    const String proof = EsgIdentity::sign("esg-alarm-v2:sensor:" + n + ":" + epoch + ":" + active + ":" + count);
    if (epoch.length() != 32 || proof.length() != 64) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", epoch + "|" + active + "|" + count + "|" + proof);
  });
#endif
#if 1
  httpServer.on("/pair/control/challenge", HTTP_POST, []() {
    const String client = httpServer.arg("client");
    if (httpServer.args() != 2 || !EsgIdentity::validNonce(client) ||
        !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-control-challenge-v1:sensor:" + client))) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return;
    }
    if (esgControlNonce.length() && millis() - esgControlAt < 8000UL) { httpServer.send_P(409, PSTR("text/plain"), PSTR("Challenge busy")); return; }
    uint8_t raw[16]; ESP.random(raw, sizeof(raw));
    const char hex[] = "0123456789abcdef";
    esgControlNonce = "";
    if (!esgControlNonce.reserve(32)) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Nonce unavailable")); return; }
    for (size_t i=0; i<sizeof(raw); ++i) { esgControlNonce += hex[raw[i]>>4]; esgControlNonce += hex[raw[i]&15]; }
    esgControlAt = millis();
    const String proof = EsgIdentity::sign("esg-control-server-v1:sensor:" + client + ":" + esgControlNonce);
    if (proof.length() != 64) { esgControlNonce = ""; httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", esgControlNonce + "|" + proof);
  });
  httpServer.on("/pair/control", HTTP_POST, []() {
    const String action = httpServer.arg("action");
    const String silent = httpServer.arg("quiet");
    const String nonce = httpServer.arg("nonce");
    if (httpServer.args() != 4 || (action != "arm" && action != "disarm") || (silent != "0" && silent != "1") ||
        !EsgIdentity::validNonce(nonce) || nonce != esgControlNonce || millis() - esgControlAt >= 8000UL ||
        !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-control-request-v1:sensor:" + nonce + ":" + action + ":" + silent))) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return;
    }
    esgControlNonce = "";
    esgControlRequestNonce = nonce; esgControlAction = action; esgControlSilent = silent == "1";
    esgControlAuthorized = true;
    if (action == "arm") handleArm(); else if (action == "disarm") handleDisarm(); else {}
    esgControlAuthorized = false; esgControlRequestNonce = ""; esgControlAction = "";
  });
#endif
  // ESG-P02 heap: one exact-method dispatcher instead of 42 heap-owned route objects.
  // Pairing and signed OTA retain their dedicated core handlers.
  const unsigned long heapBeforeCompactRoutes = ESP.getFreeHeap();
  httpServer.onNotFound([]() {
    const String &path = httpServer.uri();
    const HTTPMethod method = httpServer.method();
    if (method == HTTP_GET && path.length() == sizeof("/") - 1 && strcmp_P(path.c_str(), PSTR("/")) == 0) { handleRoot(); return; }
    if (method == HTTP_GET && path.length() == sizeof("/status") - 1 && strcmp_P(path.c_str(), PSTR("/status")) == 0) { handleStatus(); return; }
    if (method == HTTP_OPTIONS && path.length() == sizeof("/status") - 1 && strcmp_P(path.c_str(), PSTR("/status")) == 0) { handleStatusOptions(); return; }
    if (method == HTTP_GET && path.length() == sizeof("/systemsettings") - 1 && strcmp_P(path.c_str(), PSTR("/systemsettings")) == 0) { handleSystemSettings(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/arm") - 1 && strcmp_P(path.c_str(), PSTR("/arm")) == 0) { handleArm(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/disarm") - 1 && strcmp_P(path.c_str(), PSTR("/disarm")) == 0) { handleDisarm(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/applymode") - 1 && strcmp_P(path.c_str(), PSTR("/applymode")) == 0) { handleApplyMode(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setmode") - 1 && strcmp_P(path.c_str(), PSTR("/setmode")) == 0) { handleSetMode(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setnotifyother") - 1 && strcmp_P(path.c_str(), PSTR("/setnotifyother")) == 0) { handleSetNotifyOther(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setnightschedule") - 1 && strcmp_P(path.c_str(), PSTR("/setnightschedule")) == 0) { handleSetNightSchedule(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/test") - 1 && strcmp_P(path.c_str(), PSTR("/test")) == 0) { handleTest(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/panic") - 1 && strcmp_P(path.c_str(), PSTR("/panic")) == 0) { handlePanic(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/stop") - 1 && strcmp_P(path.c_str(), PSTR("/stop")) == 0) { handleStop(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/calibrate") - 1 && strcmp_P(path.c_str(), PSTR("/calibrate")) == 0) { handleCalibrate(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setwifi") - 1 && strcmp_P(path.c_str(), PSTR("/setwifi")) == 0) { handleSetWifi(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/settelegram") - 1 && strcmp_P(path.c_str(), PSTR("/settelegram")) == 0) { handleSetTelegram(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/removetelegram") - 1 && strcmp_P(path.c_str(), PSTR("/removetelegram")) == 0) { handleRemoveTelegram(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setextrarecipients") - 1 && strcmp_P(path.c_str(), PSTR("/setextrarecipients")) == 0) { handleSetExtraRecipients(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setdelays") - 1 && strcmp_P(path.c_str(), PSTR("/setdelays")) == 0) { handleSetDelays(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setsensitivity") - 1 && strcmp_P(path.c_str(), PSTR("/setsensitivity")) == 0) { handleSetSensitivity(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/settrigger") - 1 && strcmp_P(path.c_str(), PSTR("/settrigger")) == 0) { handleSetTrigger(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/buzzer/on") - 1 && strcmp_P(path.c_str(), PSTR("/buzzer/on")) == 0) { handleBuzzerOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/buzzer/off") - 1 && strcmp_P(path.c_str(), PSTR("/buzzer/off")) == 0) { handleBuzzerOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setbuzzertimes") - 1 && strcmp_P(path.c_str(), PSTR("/setbuzzertimes")) == 0) { handleSetBuzzerTimes(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setdeviceinfo") - 1 && strcmp_P(path.c_str(), PSTR("/setdeviceinfo")) == 0) { handleSetDeviceInfo(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setbuzzerips") - 1 && strcmp_P(path.c_str(), PSTR("/setbuzzerips")) == 0) { handleSetBuzzerIps(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/removebuzzerip") - 1 && strcmp_P(path.c_str(), PSTR("/removebuzzerip")) == 0) { handleRemoveBuzzerIp(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setsiblings") - 1 && strcmp_P(path.c_str(), PSTR("/setsiblings")) == 0) { handleSetSiblings(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setauth") - 1 && strcmp_P(path.c_str(), PSTR("/setauth")) == 0) { handleSetAuth(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/factoryreset") - 1 && strcmp_P(path.c_str(), PSTR("/factoryreset")) == 0) { handleFactoryReset(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/nightmode/on") - 1 && strcmp_P(path.c_str(), PSTR("/nightmode/on")) == 0) { handleNightOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/nightmode/off") - 1 && strcmp_P(path.c_str(), PSTR("/nightmode/off")) == 0) { handleNightOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/mute") - 1 && strcmp_P(path.c_str(), PSTR("/mute")) == 0) { handleMute(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/testmode/on") - 1 && strcmp_P(path.c_str(), PSTR("/testmode/on")) == 0) { handleTestModeOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/testmode/off") - 1 && strcmp_P(path.c_str(), PSTR("/testmode/off")) == 0) { handleTestModeOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/unmute") - 1 && strcmp_P(path.c_str(), PSTR("/unmute")) == 0) { handleUnmute(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/estop/toggle") - 1 && strcmp_P(path.c_str(), PSTR("/estop/toggle")) == 0) { handleEstopToggle(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/restart") - 1 && strcmp_P(path.c_str(), PSTR("/restart")) == 0) { handleRestart(); return; }
    httpServer.send_P(404, PSTR("text/plain"), PSTR("Not found"));
  });

  Serial.printf_P(PSTR("[ESG-HEAP] compact routes=42 before=%lu after=%lu maxblock=%lu\n"),
      heapBeforeCompactRoutes, (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
  // Unsigned network OTA blocked; wired service recovery only until signing is provisioned.
  httpServer.on("/pair/peer", HTTP_POST, [](){
    if(!checkAuth())return;
    if(!(gArmed && !*gArmed && !Alarm::isActive() && !Alarm::deliveryPending() && WiFiManager::getMode()!=WiFiManager::MODE_ACCESS_POINT && WiFi.status()==WL_CONNECTED)){httpServer.send(409,"text/plain","Disarm or pause before linking");return;}
    if(httpServer.args()!=2||!httpServer.hasArg("key")||!httpServer.hasArg("publicKey")){httpServer.send(400,"text/plain","Invalid peer fields");return;}
    const String keyText=httpServer.arg("key"),pubText=httpServer.arg("publicKey");
    if(keyText.length()!=64||pubText.length()>1024||pubText.length()%2 ||pubText.length()<128){httpServer.send(400,"text/plain","Invalid key size");return;}
    auto hex=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    uint8_t peerKey[32],spki[512];
    auto decode=[&](const String &s,uint8_t *out)->bool{for(unsigned i=0;i<s.length()/2;++i){int a=hex(s[2*i]),b=hex(s[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t((a<<4)|b);}return true;};
    if(!decode(keyText,peerKey)||!decode(pubText,spki)){httpServer.send(400,"text/plain","Invalid key encoding");return;}
    int slot=EsgRuntime::appendPeer(peerKey,spki,pubText.length()/2);memset(peerKey,0,sizeof(peerKey));
    if(slot<1){httpServer.send(409,"text/plain","Peer rejected or storage unavailable");return;}
    httpServer.sendHeader("Cache-Control","no-store");httpServer.send(200,"text/plain",String("PEER_SAVED_REBOOT_REQUIRED:")+slot);
  });
  httpServer.on("/update", HTTP_ANY, []() { httpServer.send_P(503, PSTR("text/plain"), PSTR("Legacy OTA disabled")); });
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::registerRoute(httpServer, [](){ return gArmed && !*gArmed && !Alarm::isActive() && !Alarm::deliveryPending() && WiFi.status()==WL_CONNECTED && WiFiManager::getMode()!=WiFiManager::MODE_ACCESS_POINT; }, [](){
    return (httpServer.method()==HTTP_GET || Esg06::mutationAllowed(httpServer,httpServer.client().localIP().toString())) &&
      gSettings && strlen(gSettings->dashboardUsername) && strlen(gSettings->dashboardPassword) &&
      strcmp(gSettings->dashboardPassword,DEFAULT_DASHBOARD_PASSWORD)!=0 && httpServer.authenticate(gSettings->dashboardUsername,gSettings->dashboardPassword);
  });
#endif

#if 1
  if(EsgRuntime::privateKey()->isEC()) httpServer.getServer().setECCert(EsgRuntime::certificate(),BR_KEYTYPE_EC,EsgRuntime::privateKey());
  else httpServer.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
  httpServer.getServer().setCache(&esgLanTlsSessions);
  // Setup requests are short. Reserve enough space for normal TLS ClientHello
  // and provisioning records while leaving heap for BearSSL RSA handshake.
  // Keep full default buffers on the normal LAN dashboard/OTA path.
  const bool setupAtBoot = (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  // ESG-TLS-LAN-v1: reuse the existing setup buffer profile on both AP and LAN.
  httpServer.getServer().setBufferSizes(4096 + 325, 1024 + 85);
  Serial.printf("[ESG-TLS] rx=4421 tx=1109 mode=%s heap=%lu maxblock=%lu\n",
      setupAtBoot ? "AP" : "LAN",
      static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
  Serial.printf("[TLS] Sensor RSA key=%s; setup buffers=%s; heap=%lu; maxblock=%lu\n",
                EsgRuntime::privateKey()->isRSA() ? "YES" : "NO", setupAtBoot ? "reduced" : "reduced",
                (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
#endif
  httpServer.collectHeaders("Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
  httpServer.begin();
  Serial.println(F("[WEB] HTTPS server started on port 443."));
}

void handleClient() {
#if 1
  // Log setup heap health, not credentials. A route log confirms HTTP
  // was reached; idle logging alone does not prove successful TLS.
  static unsigned long lastTlsHeapLog = 0;
  if ((WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) && millis() - lastTlsHeapLog >= 5000UL) {
    lastTlsHeapLog = millis();
    Serial.printf("[TLS] Sensor setup idle; heap=%lu; maxblock=%lu; frag=%u%%\n",
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize(),
                  (unsigned int)ESP.getHeapFragmentation());
  }
#endif
  // ESG network recovery: rebind on interface/IP transition, never downgrade TLS.
  {
    static bool esgSeenInterface = false;
    static uint8_t esgPreviousInterface = 0;
    static uint32_t esgPreviousAddress = 0;
    static unsigned long esgLastNetLog = 0;
    if(Esg14::active()) {
      if(!esgSeenInterface || esgPreviousInterface!=0){httpServer.stop();esgSeenInterface=true;esgPreviousInterface=0;esgPreviousAddress=0;}
      return;
    }
    const bool esgAp = (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
    const IPAddress esgIp = esgAp ? WiFi.softAPIP() : WiFi.localIP();
    const uint32_t esgAddress = static_cast<uint32_t>(esgIp);
    const uint8_t esgInterface = esgAp ? (esgAddress ? 1 : 0) :
        ((WiFi.status() == WL_CONNECTED && esgAddress != 0) ? 2 : 0);
    const uint32_t esgActiveAddress = esgInterface ? esgAddress : 0;
    if (!esgSeenInterface || esgInterface != esgPreviousInterface || esgActiveAddress != esgPreviousAddress) {
      esgSeenInterface = true;
      esgPreviousInterface = esgInterface;
      esgPreviousAddress = esgActiveAddress;
      {
        // begin() closes the old listener and reopens on the configured port.
        // Do not call the application route registration routine again.
        httpServer.stop();
        if (esgInterface != 0) httpServer.begin();
      }
      Serial.printf("[ESG-NET] interface=%u ip=%s mask=%s gateway=%s mac=%s heap=%lu maxblock=%lu\n",
          static_cast<unsigned>(esgInterface), esgIp.toString().c_str(),
          WiFi.subnetMask().toString().c_str(), WiFi.gatewayIP().toString().c_str(), WiFi.macAddress().c_str(),
          static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
    if (millis() - esgLastNetLog >= 60000UL) {
      esgLastNetLog = millis();
      Serial.printf("[ESG-NET] status=%d ip=%s heap=%lu maxblock=%lu\n", static_cast<int>(WiFi.status()),
          esgIp.toString().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
  EsgConnectivity::poll(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  // A saved SSID is treated conservatively as commissioned. Never reopen AP on a router outage; use existing physical recovery.
  EsgConnectivity::pollSetupScan(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
#if 1
  {
    static unsigned long esgTlsLastProbe = 0;
    static bool esgTlsProbeSeen = false;
    if (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT && httpServer.getServer().hasClient() && (!esgTlsProbeSeen || millis() - esgTlsLastProbe >= 1000UL)) {
      esgTlsProbeSeen = true;
      esgTlsLastProbe = millis();
      Serial.printf("[ESG-TLS] pending TCP; heap=%lu maxblock=%lu\n",
          static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
#endif
  const uint32_t esgServeStart = millis();
  httpServer.handleClient();
  const uint32_t esgServeElapsed = millis() - esgServeStart;
  static uint32_t esgLastSlowServeLog = 0;
  if (esgServeElapsed >= 1000UL &&
      (esgLastSlowServeLog == 0 || millis() - esgLastSlowServeLog >= 10000UL)) {
    esgLastSlowServeLog = millis();
    Serial.printf("[ESG-PERF] role=sensor webMs=%lu heap=%lu maxblock=%lu\n",
        (unsigned long)esgServeElapsed, (unsigned long)ESP.getFreeHeap(),
        (unsigned long)ESP.getMaxFreeBlockSize());
  }
#if 1
  esgLanHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
#endif
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::tick(gArmed && !*gArmed && !Alarm::isActive() && !Alarm::deliveryPending() && WiFi.status()==WL_CONNECTED && WiFiManager::getMode()!=WiFiManager::MODE_ACCESS_POINT);
#endif
}
bool maintenanceCommand(const String &line) {
#if 1 && __has_include("esg_ota_public_key.h")
  if (line=="OTAIDENTITY") { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); return true; }
#endif
  (void)line; return false;
}

}
