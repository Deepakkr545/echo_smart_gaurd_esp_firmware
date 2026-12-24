#include "notify.h"
#include "config.h"
#include "alarm.h"
#include "webserver.h"
#include "wifi.h"
#include "stats.h"
#include "event_log.h"
#include "network_recovery.h"
#include "telegram_transport.h"
#include <time.h>

namespace Notify {

static Settings *gSettings = nullptr;
static bool gTestModeActive = false;
bool isTestMode() { return gTestModeActive; }

void setTestMode(bool active) {
  gTestModeActive = active;
}
static DeviceState *gDevice = nullptr;

// A handshake ends at once when movement or a phone waits.
static EsgP01Notify::Service telegram([]() { return device.movementWaiting() || DashboardServer::clientWaiting(); });
static uint32_t totalSent = 0;
static uint32_t failedCount = 0;
static uint32_t lastAlertEpoch = 0;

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

void begin(Settings *settings, DeviceState *device) {
  gSettings = settings;
  gDevice = device;
  gTestModeActive = strcmp(settings->currentMode, "test") == 0; // survives a restart
  if (const uint32_t epoch = EventLog::unreportedSince())
    sendTextMessage("🚨 An alarm was raised before the Sensor restarted\n\nTime: " + formatTime(time_t(epoch)) +
                    "\nThe alert may not have reached you then. Please check the protected area.", false, true);
}

String currentTimeString() { return formatTime(time(nullptr)); }

String timeStringPlusSeconds(long secs) {
  time_t t = time(nullptr);
  if (t < 100000) return "time not synced";
  return formatTime(t + secs);
}

bool isConfigured() {
  if (gSettings == nullptr) return false;
  return gSettings->telegramBotToken[0] != 0;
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

  if (!telegram.queue.push(fullText,isSecurityAlert,gSettings->telegramBotToken,gSettings->telegramChatId,gSettings->telegramChatId2,gSettings->telegramChatId3)) {
    ++failedCount; Serial.println(F("[NOTIFY] Queue full or low heap; message not queued"));
  }
}

void expirePending() {
  if (!isConfigured()) { telegram.queue.clear(); return; }
  const uint8_t expired=telegram.queue.expire(millis());
  if (expired) {
    failedCount=UINT32_MAX-failedCount<expired?UINT32_MAX:failedCount+expired;
    Serial.println(F("[NOTIFY] Queued notifications expired without confirmed delivery"));
  }
}
uint8_t pendingCount() { return telegram.queue.count(); }
void releaseMemory() { telegram.release(); }

void sendIntruderAlert(uint32_t triggerCount) {
  time_t t = time(nullptr);
  if (t > 100000) lastAlertEpoch = (uint32_t)t;
  String msg = "🚨 Possible Intruder Detected\n\n";
  msg += "Event ID: #" + String(triggerCount) + "\n";
  msg += "Time: " + currentTimeString() + "\n\n";
  msg += F("Please check the protected area.");
  sendTextMessage(msg, false, true);
}

static void sendFullStatusReport() {
  if (gSettings == nullptr) return;

  const float distanceCm = gDevice->lastDistanceCm;
  const bool calibrated = gDevice->calibrated(), muted = !gSettings->alarmEnabled;
  const uint32_t estopRemaining = gDevice->estopRemainingSec();
  const uint32_t mutedMs = gDevice->mutedSince ? millis() - gDevice->mutedSince : 0;

  String r = "📋 Full System Status\n\n";

  r += F("— Live Status —\n");
  r += String(F("📏 Sensor Reading: ")) + String(distanceCm > 0 ? String(distanceCm,1)+" cm" : "No reading") + "\n";
  r += String(F("🎯 Trigger Distance: ")) + String(calibrated ? String(gSettings->triggerDistanceCm,1)+" cm" : "Not calibrated") + "\n";
  r += String(F("📐 Baseline Distance: ")) + String(!calibrated ? String("Not calibrated") : gSettings->wallDistanceCm > 0 ? String(gSettings->wallDistanceCm,1)+" cm" : String("Open area (no background)")) + "\n";
  r += String(F("🔢 Total Triggers: ")) + String(Alarm::getTriggerCount()) + "\n\n";

  r += F("— Modes —\n");
  r += String(F("🛡️ Armed: ")) + String(gDevice->armed ? "ON" : "OFF") + "\n";
  r += String(F("🌙 Night Mode: ")) + String(gSettings->nightMode ? "ON" : "OFF") + "\n";
  r += String(F("🔕 Pause Alerts: ")) + String(muted ? ("ON ("+fmtDur(mutedMs)+")") : "OFF") + "\n";
  r += String(F("⛔ Emergency Stop: ")) + String(gDevice->estopActive ? ("ON — resumes in "+String(estopRemaining)+"s") : "OFF") + "\n\n";

  r += F("— Security —\n");
  r += String(F("📐 Calibration: ")) + String(calibrated ? "Calibrated" : "Not calibrated") + "\n";
  r += String(F("🚨 Last Detection: ")) + String(Alarm::getLastTriggerMillis()>0 ? fmtDur(millis()-Alarm::getLastTriggerMillis())+" ago" : "Never") + "\n";
  r += String(F("📅 Today's Intrusions: ")) + String(Stats::getTodayIntrusions()) + "\n\n";

  r += F("— Sensor —\n");
  r += String(F("✅ Sensor Health: ")) + Stats::getSensorHealth() + "\n";
  r += String(F("⚠️ Frozen Warning: ")) + String(Stats::isSensorFrozen() ? "YES — check sensor" : "No") + "\n\n";

  r += F("— Network —\n");
  r += String(F("📶 SSID: ")) + String(gSettings->extra.wifiSSID) + "\n";
  r += String(F("📡 RSSI: ")) + String(WiFiManager::getRSSI()) + " dBm\n";
  r += String(F("🌍 IP: ")) + WiFiManager::getIPAddress() + "\n\n";

  r += F("— Telegram —\n");
  r += F("🤖 Bot configured; delivery status depends on confirmed requests\n");
  r += String(F("📬 Total Alerts Sent: ")) + String(totalSent) + "\n\n";

  r += F("— Statistics (since reboot) —\n");
  r += String(F("📅 Today's Alerts: ")) + String(Stats::getTodayAlerts()) + "\n";
  r += String(F("🛡️ Total Protection Time: ")) + fmtDur(Stats::getProtectionTimeMs()) + "\n";
  r += String(F("🔕 Total Pause Time: ")) + fmtDur(Stats::getPauseTimeMs()) + "\n";
  r += String(F("⛔ Total Emergency Stop Time: ")) + fmtDur(Stats::getEstopTimeMs()) + "\n\n";

  r += F("— Device & Timing —\n");
  r += String(F("🔊 Buzzer Hardware: ")) + String(gSettings->buzzerMasterEnabled ? "ON" : "OFF") + "\n";
  r += String(F("⏱️ Short/Long/Threshold: ")) + String(gSettings->alarmDurationSec) + "s / " +
       String(gSettings->longTermBuzzerDurationSec) + "s / " +
       String(gSettings->sustainedThresholdSec) + "s";

  sendTextMessage(r);
}

void service(bool priorityOnly) {
  if (!isConfigured() || EsgDirect::active()) { telegram.release(); return; }
  const int outcome = telegram.tick(gSettings->telegramBotToken, gSettings->telegramChatId, gSettings->telegramChatId2,
      gSettings->telegramChatId3, priorityOnly, gSettings->extra.telegramCommands != 0, sendFullStatusReport);
  if (outcome > 0) { ++totalSent; if (telegram.deliveredPriority()) { Stats::recordAlertSent(); EventLog::markNotified(); } }
  if (outcome < 0) { ++failedCount; Serial.println(F("[NOTIFY] Delivery failed or uncertain")); }
}

uint32_t getTotalSent() { return totalSent; }
uint32_t getLastAlertEpoch() { return lastAlertEpoch; }

} // namespace Notify
