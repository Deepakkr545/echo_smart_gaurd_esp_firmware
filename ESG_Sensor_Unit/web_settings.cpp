#include "device_health.h"
#include "web_internal.h"

// Settings.
namespace Web {
static void setNightSchedule() {
  unsigned start = 0, end = 0;
  if (!onlyArgs({"start", "end"}, 2) || !numberArg("start", 0, 23, start) || !numberArg("end", 0, 23, end)) return;
  if (saveSettings([&]() { settings.nightStartHour = start; settings.nightEndHour = end; })) ok();
}
static void setDelays() {
  unsigned leave = 0, enter = 0;
  if (!onlyArgs({"exit", "entry"}, 2) || !numberArg("exit", 0, 300, leave) || !numberArg("entry", 0, 300, enter)) return;
  if (saveSettings([&]() { settings.exitDelaySec = leave; settings.entryDelaySec = enter; })) ok();
}
static void setSensitivity() {
  unsigned value = 0;
  if (!onlyArgs({"value"}, 1) || !numberArg("value", 0, 2, value)) return;
  if (saveSettings([&]() { settings.sensitivityProfile = value; })) ok();
}
static void setNotifyOther() {
  unsigned value = 0;
  if (!onlyArgs({"value"}, 1) || !numberArg("value", 0, 1, value)) return;
  if (saveSettings([&]() { settings.notifyOtherEnabled = value; })) ok();
}
static void setTrigger() {
  float cm = 0;
  if (!onlyArgs({"value", "mode"}, 1)) return;
  if (Calibration::isRunning()) { reply(409, F("Calibration is running; wait")); return; }
  if (!Esg15::distanceField(server.arg("value").c_str(), cm)) { reply(400, F("Value out of range")); return; }
  if (server.hasArg("mode") && server.arg("mode") != "open") { reply(400, F("Unknown mode")); return; }
  // Without a background (never calibrated, an open area, or asked for) the
  // owner sets the distance. Never accept that from a Sensor that does not respond.
  const bool open = server.hasArg("mode") || !device.calibrated() || settings.wallDistanceCm <= 0 || Echo::mode() == EsgEcho::Mode::Open;
  if (open) {
    if (cm > OPEN_MAX_TRIGGER_CM) { reply(400, F("In an open area people are found reliably up to 3 m; choose 300 cm or less")); return; }
    if (!Echo::responding()) { reply(409, F("The Sensor does not respond. Check its wiring before setting the distance")); return; }
    if (saveSettings([&]() { settings.triggerDistanceCm = cm; settings.wallDistanceCm = 0; settings.extra.detectMode = uint8_t(EsgEcho::Mode::Open); })) ok();
    return;
  }
  // In front of a background the line must keep its safety margin.
  const float limit = settings.wallDistanceCm - Esg15::safetyMargin(settings.wallDistanceCm);
  if (cm > limit) { reply(400, String(F("Keep the trigger in front of the background: at most ")) + String(limit, 0) + F(" cm")); return; }
  if (saveSettings([&]() { settings.triggerDistanceCm = cm; })) ok();
}
static void setBuzzerTimes() {
  unsigned shortSec = 0, longSec = 0, threshold = 0;
  unsigned shortPattern = settings.shortTermBuzzerPattern, longPattern = settings.longTermBuzzerPattern;
  if (!onlyArgs({"short", "long", "threshold", "shortPattern", "longPattern"}, 3) ||
      !numberArg("short", 1, 120, shortSec) || !numberArg("long", 1, 300, longSec) || !numberArg("threshold", 2, 600, threshold) ||
      (server.hasArg("shortPattern") && !numberArg("shortPattern", 1, 4, shortPattern)) ||
      (server.hasArg("longPattern") && !numberArg("longPattern", 1, 4, longPattern))) return;
  if (saveSettings([&]() {
        settings.alarmDurationSec = shortSec; settings.longTermBuzzerDurationSec = longSec; settings.sustainedThresholdSec = threshold;
        settings.shortTermBuzzerPattern = shortPattern; settings.longTermBuzzerPattern = longPattern;
      })) ok();
}
static void setDeviceInfo() {
  String name, id;
  if (!onlyArgs({"name", "id"}, 2) || !textArg("name", 1, sizeof(settings.deviceName), name) || !textArg("id", 1, sizeof(settings.deviceId), id)) return;
  if (saveSettings([&]() {
        name.toCharArray(settings.deviceName, sizeof(settings.deviceName));
        id.toCharArray(settings.deviceId, sizeof(settings.deviceId));
      })) ok();
}
static void setTelegram() {
  String token, chat;
  unsigned commands = settings.extra.telegramCommands;
  if (!onlyArgs({"token", "chatid", "commands"}, 2) || !textArg("token", 1, sizeof(settings.telegramBotToken), token) ||
      !textArg("chatid", 1, sizeof(settings.telegramChatId), chat) ||
      (server.hasArg("commands") && !numberArg("commands", 0, 1, commands))) return;
  if (!saveSettings([&]() {
        token.toCharArray(settings.telegramBotToken, sizeof(settings.telegramBotToken));
        chat.toCharArray(settings.telegramChatId, sizeof(settings.telegramChatId));
        settings.extra.telegramCommands = commands;
      })) return;
  ok();
  Notify::sendTextMessage(F("✅ Telegram is connected to this Sensor"));
}
static void removeTelegram() {
  if (saveSettings([]() {
        settings.telegramBotToken[0] = settings.telegramChatId[0] = settings.telegramChatId2[0] = settings.telegramChatId3[0] = 0;
      })) ok();
}
static void setExtraRecipients() {
  String second(settings.telegramChatId2), third(settings.telegramChatId3);
  if (!onlyArgs({"chatid2", "chatid3"}, 0) ||
      (server.hasArg("chatid2") && !textArg("chatid2", 0, sizeof(settings.telegramChatId2), second)) ||
      (server.hasArg("chatid3") && !textArg("chatid3", 0, sizeof(settings.telegramChatId3), third))) return;
  if (saveSettings([&]() {
        second.toCharArray(settings.telegramChatId2, sizeof(settings.telegramChatId2));
        third.toCharArray(settings.telegramChatId3, sizeof(settings.telegramChatId3));
      })) ok();
}
// list = addresses of linked Buzzers, separated by ';'
static void setBuzzers() {
  if (!onlyArgs({"list"}, 1)) return;
  if (device.armed || Alarm::isActive() || Alarm::deliveryPending()) { reply(409, F("Disarm and stop the alarm before changing Buzzers")); return; }
  const String list = server.arg("list");
  char next[MAX_BUZZER_UNITS][16] = {};
  int count = 0;
  for (int start = 0; start < int(list.length());) {
    int end = list.indexOf(';', start);
    if (end < 0) end = list.length();
    const String label = Alarm::peerLabelForAddress(list.substring(start, end));
    if (!label.length()) { reply(409, F("Buzzer is not linked or not yet authenticated on the network")); return; }
    for (int i = 0; i < count; ++i) if (label == next[i]) { reply(400, F("A Buzzer is listed twice")); return; }
    if (count == MAX_BUZZER_UNITS) { reply(400, F("Too many Buzzers")); return; }
    label.toCharArray(next[count++], sizeof(next[0]));
    start = end + 1;
  }
  if (saveSettings([&]() { memcpy(settings.buzzerIps, next, sizeof(next)); })) ok();
}
static void setWifi() {
  String ssid, password;
  if (!onlyArgs({"ssid", "password"}, 1) || !textArg("ssid", 1, sizeof(settings.extra.wifiSSID), ssid) ||
      !textArg("password", 0, sizeof(settings.wifiPassword), password)) return;
  if (Alarm::deliveryPending() || Alarm::isActive()) { reply(409, F("Wait until the alarm has ended")); return; }
  if (!WiFiManager::markWifiPending(settings.extra.wifiSSID, settings.wifiPassword)) { reply(503, F("Could not save; nothing changed")); return; }
  if (!saveSettings([&]() {
        ssid.toCharArray(settings.extra.wifiSSID, sizeof(settings.extra.wifiSSID));
        password.toCharArray(settings.wifiPassword, sizeof(settings.wifiPassword));
      })) return;
  saveShutdownTime();
  reply(200, F("OK - restarting"));
  delay(300);
  EsgHealth::restart("new Wi-Fi");
}

bool handleSettings(const String &path) {
  struct Route { char path[20]; void (*run)(); };
  static constexpr Route routes[] PROGMEM = {
    {"/setnightschedule", setNightSchedule}, {"/setdelays", setDelays}, {"/setsensitivity", setSensitivity},
    {"/setnotifyother", setNotifyOther}, {"/settrigger", setTrigger}, {"/setbuzzertimes", setBuzzerTimes},
    {"/setdeviceinfo", setDeviceInfo}, {"/settelegram", setTelegram},
    {"/removetelegram", removeTelegram}, {"/setextrarecipients", setExtraRecipients},
    {"/setbuzzerips", setBuzzers}, {"/setwifi", setWifi},
  };
  for (const Route &entry : routes) {
    Route r; memcpy_P(&r, &entry, sizeof(r));
    if (path != r.path) continue;
    if (!allowed()) return true;
    r.run();
    Esg06::broadcastStateHint();
    return true;
  }
  return false;
}
} // namespace Web
