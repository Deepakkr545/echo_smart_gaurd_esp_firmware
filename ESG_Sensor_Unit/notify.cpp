#include "notify.h"
#include "config.h"
#include "alarm.h"
#include "wifi.h"
#include "stats.h"
#include <WiFiClientSecure.h>
#include "telegram_trust_anchor.h"
#include "esg_part01_notify.h"
#include "esg_part06_telegram.h"
#include <time.h>

namespace Notify {

static Settings *gSettings = nullptr;
static bool gTestModeActive = false;
bool isTestMode() { return gTestModeActive; }

void setTestMode(bool active) {
  gTestModeActive = active;
}
static bool *gArmed = nullptr;
static float *gLastDistanceCm = nullptr;
static bool *gEStopActive = nullptr;
static unsigned long *gEStopStartMillis = nullptr;
static unsigned long *gMuteStartMillis = nullptr;

static EsgP01Notify::Queue esgNotifyQueue;
static uint32_t totalSent = 0;
static uint32_t failedCount = 0;
static unsigned long lastAlertMillis = 0;
static uint32_t lastAlertEpoch = 0;
static unsigned long lastSuccessMillis = 0;
static unsigned long lastResponseMs = 0;

static int32_t lastUpdateId = 0;
static unsigned long lastPollMillis = 0;
#define TELEGRAM_POLL_INTERVAL_MS 17000 // Deliberately NOT a factor of 60000 (buzzer heartbeat interval) — was 20000, which meant both blocking network calls fired in the SAME loop pass every 60s, stacking their blocking time enough to trip the watchdog and force a reboot.
#define TELEGRAM_POLL_MAX_WAIT_MS 1200  // Was 4000 — getUpdates with timeout=0 replies almost instantly

static String formatTime(time_t t) {
  if (t < 100000) return "time not synced";
  char buf[32];
  strftime(buf, sizeof(buf), "%d-%b-%Y %H:%M:%S", localtime(&t));
  return String(buf);
}

static String fmtDur(uint64_t ms) {
  const uint64_t s=ms/1000ULL;
  char value[48];
  if (s>=3600) snprintf(value,sizeof(value),"%lluh %lum",static_cast<unsigned long long>(s/3600),static_cast<unsigned long>((s%3600)/60));
  else if (s>=60) snprintf(value,sizeof(value),"%lum %lus",static_cast<unsigned long>(s/60),static_cast<unsigned long>(s%60));
  else snprintf(value,sizeof(value),"%lus",static_cast<unsigned long>(s));
  return String(value);
}

void begin(Settings *settingsPtr, bool *armedPtr, float *lastDistanceCmPtr,
           bool *emergencyStopActivePtr, unsigned long *emergencyStopStartMillisPtr,
           unsigned long *muteStartMillisPtr) {
  gSettings = settingsPtr;
  gArmed = armedPtr;
  gLastDistanceCm = lastDistanceCmPtr;
  gEStopActive = emergencyStopActivePtr;
  gEStopStartMillis = emergencyStopStartMillisPtr;
  gMuteStartMillis = muteStartMillisPtr;
}

String currentTimeString() { return formatTime(time(nullptr)); }

String timeStringPlusSeconds(long secs) {
  time_t t = time(nullptr);
  if (t < 100000) return "time not synced";
  return formatTime(t + secs);
}

bool isConfigured() {
  if (gSettings == nullptr) return false;
  return String(gSettings->telegramBotToken) != "PASTE_YOUR_BOT_TOKEN_HERE" &&
         strlen(gSettings->telegramBotToken) > 0;
}

void sendTextMessage(const String &text, bool ignorePause, bool isSecurityAlert) {
  if (!isConfigured()) {
    Serial.println(F("[NOTIFY] Telegram not configured, skipping."));
    return;
  }
  if (gSettings != nullptr && !gSettings->alarmEnabled && !ignorePause) {
    Serial.println(F("[NOTIFY] Telegram alerts paused, message suppressed."));
    return;
  }
  // Security alerts (intrusion, sustained activity, sensor health) are
  // never gated by the "Other Notifications" master toggle below,
  // only the alarmEnabled pause above can silence them, that's the
  // one thing this toggle deliberately doesn't touch.
  if (!isSecurityAlert && gSettings != nullptr && !gSettings->notifyOtherEnabled) {
    Serial.println(F("[NOTIFY] Other Notifications disabled, non-alert message suppressed."));
    return;
  }

  // Every notification includes which device sent it — appended here
  // once so every call site gets this automatically, no need to edit
  // every message individually.
  String fullText = text;
  if (gTestModeActive) {
    fullText = "🧪 TEST MODE\n\n" + fullText;
  }
  if (gSettings != nullptr) {
    fullText += "\n\n📡 Device name: " + String(gSettings->deviceName) + ", ID: " + String(gSettings->deviceId);
  }

  if (!esgNotifyQueue.push(fullText,isSecurityAlert,gSettings->telegramBotToken,gSettings->telegramChatId,gSettings->telegramChatId2,gSettings->telegramChatId3)) {
    ++failedCount; Serial.println(F("[NOTIFY] Queue full or low heap; message not queued"));
  }
}

void expirePending() {
  if (!isConfigured()) { esgNotifyQueue.clear(); return; }
  const uint8_t expired=esgNotifyQueue.expire(millis());
  if (expired) {
    failedCount=UINT32_MAX-failedCount<expired?UINT32_MAX:failedCount+expired;
    Serial.println(F("[NOTIFY] Queued notifications expired without confirmed delivery"));
  }
}
uint8_t pendingCount() { return esgNotifyQueue.count(); }
void servicePending() {
  if (!isConfigured()) { esgNotifyQueue.clear(); return; }
  if (!esgNotifyQueue.pending()) return;
  const unsigned long start=millis();
  const int outcome=esgNotifyQueue.tick(gSettings->telegramBotToken,gSettings->telegramChatId,gSettings->telegramChatId2,gSettings->telegramChatId3);
  if (outcome) lastResponseMs=millis()-start;
  if (outcome>0) { ++totalSent; if(esgNotifyQueue.deliveredPriority()) Stats::recordAlertSent(); lastSuccessMillis=millis(); }
  if (outcome<0) { ++failedCount; Serial.println(F("[NOTIFY] Delivery failed or uncertain; not replayed")); }
}

void sendIntruderAlert(float distanceCm, uint32_t triggerCount) {
  (void)distanceCm; // no longer shown in the message, kept in the signature so the call site doesn't need updating
  lastAlertMillis = millis();
  time_t t = time(nullptr);
  if (t > 100000) lastAlertEpoch = (uint32_t)t;
  String msg = "🚨 Possible Intruder Detected\n\n";
  msg += "Event ID: #" + String(triggerCount) + "\n";
  msg += "Time: " + currentTimeString() + "\n\n";
  msg += "Please check the protected area.";
  sendTextMessage(msg, false, true);
}

static void sendFullStatusReport() {
  if (gSettings == nullptr) return;

  float distanceCm = (gLastDistanceCm != nullptr) ? *gLastDistanceCm : -1.0f;
  bool calibrated = gSettings->triggerDistanceCm > 0;
  bool muted = !gSettings->alarmEnabled;

  long estopRemaining = 0;
  if (*gEStopActive) {
    long elapsed = (millis() - *gEStopStartMillis) / 1000;
    long total = (long)EMERGENCY_STOP_DURATION_MIN * 60;
    estopRemaining = total - elapsed; if (estopRemaining < 0) estopRemaining = 0;
  }
  unsigned long muteElapsed = *gMuteStartMillis > 0 ? (millis() - *gMuteStartMillis) / 1000 : 0;

  String r = "📋 Full System Status\n\n";

  r += "— Live Status —\n";
  r += "📏 Sensor Reading: " + String(distanceCm > 0 ? String(distanceCm,1)+" cm" : "No reading") + "\n";
  r += "🎯 Trigger Distance: " + String(calibrated ? String(gSettings->triggerDistanceCm,1)+" cm" : "Not calibrated") + "\n";
  r += "📐 Baseline Distance: " + String(calibrated ? String(gSettings->wallDistanceCm,1)+" cm" : "Not calibrated") + "\n";
  r += "🔢 Total Triggers: " + String(Alarm::getTriggerCount()) + "\n\n";

  r += "— Modes —\n";
  r += "🛡️ Armed: " + String(*gArmed ? "ON" : "OFF") + "\n";
  r += "🌙 Night Mode: " + String(gSettings->nightMode ? "ON" : "OFF") + "\n";
  r += "🔕 Pause Alerts: " + String(muted ? ("ON ("+fmtDur(muteElapsed*1000)+")") : "OFF") + "\n";
  r += "⛔ Emergency Stop: " + String(*gEStopActive ? ("ON — resumes in "+String(estopRemaining)+"s") : "OFF") + "\n\n";

  r += "— Security —\n";
  r += "📐 Calibration: " + String(calibrated ? "Calibrated" : "Not calibrated") + "\n";
  r += "🚨 Last Detection: " + String(Alarm::getLastTriggerMillis()>0 ? fmtDur(millis()-Alarm::getLastTriggerMillis())+" ago" : "Never") + "\n";
  r += "📅 Today's Intrusions: " + String(Stats::getTodayIntrusions()) + "\n\n";

  r += "— Sensor —\n";
  r += "✅ Sensor Health: " + Stats::getSensorHealth() + "\n";
  r += "⚠️ Frozen Warning: " + String(Stats::isSensorFrozen() ? "YES — check sensor" : "No") + "\n\n";

  r += "— Network —\n";
  r += "📶 SSID: " + String(gSettings->wifiSSID) + "\n";
  r += "📡 RSSI: " + String(WiFiManager::getRSSI()) + " dBm\n";
  r += "🌍 IP: " + WiFiManager::getIPAddress() + "\n\n";

  r += "— Telegram —\n";
  r += "🤖 Bot configured; delivery status depends on confirmed requests\n";
  r += "📬 Total Alerts Sent: " + String(totalSent) + "\n\n";

  r += "— Statistics (since reboot) —\n";
  r += "📅 Today's Alerts: " + String(Stats::getTodayAlerts()) + "\n";
  r += "🛡️ Total Protection Time: " + fmtDur(Stats::getProtectionTimeMs()) + "\n";
  r += "🔕 Total Pause Time: " + fmtDur(Stats::getPauseTimeMs()) + "\n";
  r += "⛔ Total Emergency Stop Time: " + fmtDur(Stats::getEstopTimeMs()) + "\n\n";

  r += "— Device —\n";
  r += "💡 OLED: " + String(gSettings->oledOn ? "ON" : "OFF") + "\n";
  r += "🔊 Peer relay acknowledgement is not proof of audible output\n\n";

  r += "— Buzzer Timing —\n";
  r += "🔊 Buzzer Hardware: " + String(gSettings->buzzerMasterEnabled ? "ON" : "OFF") + "\n";
  r += "⏱️ Short-term Duration: " + String(gSettings->alarmDurationSec) + "s\n";
  r += "⏱️ Long-term (Sustained) Duration: " + String(gSettings->longTermBuzzerDurationSec) + "s\n";
  r += "⏳ Sustained Activity Threshold: " + String(gSettings->sustainedThresholdSec) + "s";

  sendTextMessage(r);
}

void checkIncomingCommands() {
  if (!isConfigured() || WiFi.status()!=WL_CONNECTED || ESP.getFreeHeap()<9000) return;
  unsigned long now = millis();
  if (now - lastPollMillis < TELEGRAM_POLL_INTERVAL_MS) return;
  lastPollMillis = now;

  BearSSL::X509List telegramTrust(ESG_TELEGRAM_ROOT_CA);
  WiFiClientSecure client;
  client.setTrustAnchors(&telegramTrust);
  client.setBufferSizes(512, 512); // Default BearSSL buffers (~16KB) can OOM-crash the ESP8266 right after boot when other modules already hold most of the heap. 512B is plenty for Telegram's small JSON responses.
  if (!client.setSSLVersion(BR_TLS12,BR_TLS12)) return;
  client.setTimeout(3000);
  if (!client.connect("api.telegram.org", 443)) return;

  String url = "/bot" + String(gSettings->telegramBotToken) + "/getUpdates?offset=" +
               String(lastUpdateId + 1) + "&limit=5&timeout=0";
  client.print(String("GET ") + url + " HTTP/1.0\r\nHost: api.telegram.org\r\nConnection: close\r\n\r\n");

  String response;
  unsigned long t0 = millis();
  while ((client.connected() || client.available()) && millis() - t0 < TELEGRAM_POLL_MAX_WAIT_MS) {
    while (client.available() && millis()-t0<TELEGRAM_POLL_MAX_WAIT_MS) {
      if (response.length() >= 8192) { client.stop(); return; }
      response += (char)client.read();
    }
    yield();
  }
  client.stop();

  const int split=response.indexOf("\r\n\r\n");
  if(split<0 || (!response.startsWith("HTTP/1.0 200 ") && !response.startsWith("HTTP/1.1 200 ")))return;
  String headers=response.substring(0,split); headers.toLowerCase();
  // HTTP/1.0 requests should not be chunked; reject unsupported framing.
  if(headers.indexOf("\r\ntransfer-encoding:")>=0)return;
  const int contentAt=headers.indexOf("\r\ncontent-length:");
  const size_t bodyAt=split+4;
  if(contentAt>=0){int end=headers.indexOf('\n',contentAt+2);if(end<0)end=headers.length();
    String count=headers.substring(contentAt+17,end);count.trim();if(count.length()==0||count.length()>5)return;
    for(unsigned i=0;i<count.length();++i)if(count[i]<'0'||count[i]>'9')return;
    if(size_t(count.toInt())!=response.length()-bodyAt)return;
  }
  Esg06::authorizedUpdates(response.c_str()+bodyAt,response.length()-bodyAt,lastUpdateId,
      gSettings->telegramChatId,gSettings->telegramChatId2,gSettings->telegramChatId3,[](){sendFullStatusReport();});
}

uint32_t getTotalSent() { return totalSent; }
uint32_t getFailedCount() { return failedCount; }
unsigned long getLastAlertMillis() { return lastAlertMillis; }
uint32_t getLastAlertEpoch() { return lastAlertEpoch; }
unsigned long getLastSuccessMillis() { return lastSuccessMillis; }
unsigned long getLastResponseMs() { return lastResponseMs; }

void resetStats() {
  esgNotifyQueue.clear();
  totalSent = 0;
  failedCount = 0;
  lastAlertMillis = 0;
  lastAlertEpoch = 0;
  lastSuccessMillis = 0;
  lastResponseMs = 0;
  lastUpdateId = 0;
  lastPollMillis = 0;
  Serial.println(F("[NOTIFY] Send counters cleared (factory reset)."));
}

}
