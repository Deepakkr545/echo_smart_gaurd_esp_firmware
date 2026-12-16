#include "notify.h"
#include "config.h"
#include "alarm.h"
#include "wifi.h"
#include "stats.h"
#include "event_log.h"
#include "network_recovery.h"
#include <WiFiClientSecureBearSSL.h>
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

static EsgP01Notify::Queue esgNotifyQueue;
static uint32_t totalSent = 0;
static uint32_t failedCount = 0;
static unsigned long lastAlertMillis = 0;
static uint32_t lastAlertEpoch = 0;

static int32_t lastUpdateId = 0;
static unsigned long lastPollMillis = 0;
// Each check is a blocking TLS connection. While armed it is rare, because an
// alarm raised during a check has to wait for it to end.
static constexpr uint32_t PollIdleMs = 17000UL, PollArmedMs = 60000UL, PollMaxWaitMs = 1200UL;
static constexpr size_t MaxUpdateBytes = 4096;
static uint8_t pollLimit = 5;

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
void servicePending(bool priorityOnly) {
  if (!isConfigured()) { esgNotifyQueue.clear(); return; }
  if (!esgNotifyQueue.pending()) return;
  if (priorityOnly && !esgNotifyQueue.priorityPending()) return;
  const int outcome=esgNotifyQueue.tick(gSettings->telegramBotToken,gSettings->telegramChatId,gSettings->telegramChatId2,gSettings->telegramChatId3);
  if (outcome>0) { ++totalSent; if (esgNotifyQueue.deliveredPriority()) { Stats::recordAlertSent(); EventLog::markNotified(); } }
  if (outcome<0) { ++failedCount; Serial.println(F("[NOTIFY] Delivery failed or uncertain; not replayed")); }
}

void sendIntruderAlert(uint32_t triggerCount) {
  lastAlertMillis = millis();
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
  r += String(F("📐 Baseline Distance: ")) + String(calibrated ? String(gSettings->wallDistanceCm,1)+" cm" : "Not calibrated") + "\n";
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

void checkIncomingCommands() {
  if (!isConfigured() || !gSettings->extra.telegramCommands || EsgDirect::active() ||
      WiFi.status() != WL_CONNECTED || ESP.getFreeHeap() < 9000 || ESP.getMaxFreeBlockSize() < 4096) return;
  const uint32_t now = millis();
  if (now - lastPollMillis < (gDevice->armed ? PollArmedMs : PollIdleMs)) return;
  lastPollMillis = now;

  BearSSL::WiFiClientSecure client;
  client.setTrustAnchors(&EsgP01Notify::trustAnchors());
  client.setBufferSizes(512, 512);
  if (!client.setSSLVersion(BR_TLS12, BR_TLS12)) return;
  client.setTimeout(900);
  if (!client.connect("api.telegram.org", 443)) return;

  String url = F("/bot"); url += gSettings->telegramBotToken;
  url += F("/getUpdates?timeout=0&allowed_updates=%5B%22message%22%5D&offset="); url += String(lastUpdateId + 1);
  url += F("&limit="); url += String(pollLimit);
  client.print(F("GET ")); client.print(url);
  client.print(F(" HTTP/1.0\r\nHost: api.telegram.org\r\nConnection: close\r\n\r\n"));

  String response;
  response.reserve(1024);
  const uint32_t startedAt = millis();
  while ((client.connected() || client.available()) && millis() - startedAt < PollMaxWaitMs) {
    while (client.available() && millis() - startedAt < PollMaxWaitMs) {
      if (response.length() >= MaxUpdateBytes) {
        client.stop();
        // Ask for one message at a time. If a single one is still too long, skip it.
        if (pollLimit > 1) pollLimit = 1;
        else if (const int32_t id = Esg06::firstUpdateId(response.c_str())) lastUpdateId = id;
        return;
      }
      response += char(client.read());
    }
    yield();
  }
  client.stop();

  const int split=response.indexOf(F("\r\n\r\n"));
  if(split<0 || (!response.startsWith(F("HTTP/1.0 200 ")) && !response.startsWith(F("HTTP/1.1 200 "))))return;
  String headers=response.substring(0,split); headers.toLowerCase();
  // HTTP/1.0 requests should not be chunked; reject unsupported framing.
  if(headers.indexOf(F("\r\ntransfer-encoding:"))>=0)return;
  const int contentAt=headers.indexOf(F("\r\ncontent-length:"));
  const size_t bodyAt=split+4;
  if(contentAt>=0){int end=headers.indexOf('\n',contentAt+2);if(end<0)end=headers.length();
    String count=headers.substring(contentAt+17,end);count.trim();if(count.length()==0||count.length()>5)return;
    for(unsigned i=0;i<count.length();++i)if(count[i]<'0'||count[i]>'9')return;
    if(size_t(count.toInt())!=response.length()-bodyAt)return;
  }
  pollLimit = 5;
  Esg06::authorizedUpdates(response.c_str()+bodyAt,response.length()-bodyAt,lastUpdateId,
      gSettings->telegramChatId,gSettings->telegramChatId2,gSettings->telegramChatId3,[](){sendFullStatusReport();});
}

uint32_t getTotalSent() { return totalSent; }
unsigned long getLastAlertMillis() { return lastAlertMillis; }
uint32_t getLastAlertEpoch() { return lastAlertEpoch; }

} // namespace Notify
