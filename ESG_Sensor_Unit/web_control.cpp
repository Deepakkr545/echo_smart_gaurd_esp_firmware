#include "device_health.h"
#include "web_internal.h"
#include <time.h>

// Everyday actions: arm, modes, alarm, calibration, restart and erase.
namespace Web {
static bool quietRequest() { return server.hasArg("silent"); }
static bool refuseArm(Control::ArmResult result) {
  switch (result) {
    case Control::ArmResult::NotCalibrated: reply(409, F("Calibrate the Sensor before arming")); return true;
    case Control::ArmResult::Calibrating: reply(409, F("Calibration is running; wait before arming")); return true;
    case Control::ArmResult::SaveFailed: reply(503, F("Could not save; the Sensor is not armed")); return true;
    default: return false;
  }
}
static void okSaved(bool saved) {
  saved ? ok() : reply(200, F("OK; not saved yet, the old state may return after a restart"));
}

static void applyMode() {
  if (!onlyArgs({"value"}, 1)) return;
  const String mode = server.arg("value");
  const bool home = mode == "home", test = mode == "test", arming = mode == "red_alert" || test;
  if (!arming && !home && mode != "off") { reply(400, F("Unknown mode")); return; }
  const bool changed = mode != settings.currentMode;
  if (arming && Calibration::isRunning()) { reply(409, F("Calibration is running; wait before arming")); return; }
  if (arming && !device.calibrated()) { reply(409, F("Calibrate the Sensor before arming")); return; }
  auto edit = [&]() {
    settings.armed = arming;
    settings.nightMode = home;
    if (mode != "off") settings.alarmEnabled = true;
    mode.toCharArray(settings.currentMode, sizeof(settings.currentMode));
  };
  bool saved = true;
  if (arming || home) { if (!saveSettings(edit)) return; }
  else { edit(); saved = Storage::save(settings); } // switching off must always work
  const bool wasArmed = device.armed;
  device.armed = arming; device.armedByNightMode = device.nightGuess = device.nightDisarmed = false;
  device.entryUntil = 0; device.announceExitEnd = false;
  if (!arming) device.exitUntil = 0;
  else if (!wasArmed && settings.exitDelaySec) device.exitUntil = Esg06::deadline(millis(), uint32_t(settings.exitDelaySec) * 1000UL);
  Notify::setTestMode(test);
  if (arming || home) Alarm::announceNow(); // the Buzzers may just have been switched on
  okSaved(saved);
  if (changed) Notify::sendTextMessage(String(F("🔁 ")) + String(mode == "off" ? "Off" : home ? "Home" : test ? "Test" : "Red Alert") + F(" mode is on") +
      (home && !device.calibrated() ? F("\n\n⚠️ The Sensor is not calibrated. Until then it does not arm.") : F("")));
}

static void deliveryReply() {
  const bool pending = Alarm::deliveryPending();
  const String text = String(pending ? "Delivery queued; check status; " : "") + F("Peer acknowledgements: ") +
      String(Alarm::deliveryAcknowledged()) + "/" + String(Alarm::deliveryTargets()) + F("; physical output not verified");
  server.send(Alarm::deliveryComplete() ? 200 : pending ? 202 : 503, F("text/plain"), text);
}
static void startPanic() {
  if (!Alarm::triggerManualPanic(settings)) {
    reply(503, settings.buzzerMasterEnabled ? F("No Buzzer is linked to this Sensor") : F("Buzzers are switched off in settings"));
  } else deliveryReply();
  Notify::sendTextMessage(String(F("🆘 Panic button pressed\n\nTime: ")) + Notify::currentTimeString(), true, true);
}
static void calibrate() {
  if (device.armed || Alarm::deliveryPending() || Alarm::isActive()) { reply(409, F("Disarm and stop the alarm before calibrating")); return; }
  if (!Calibration::start(settings, [](bool done) {
        Esg06::broadcastStateHint();
        Notify::sendTextMessage(done
            ? "📐 Calibration complete\n\nWall: " + String(settings.wallDistanceCm, 1) + F(" cm\nTrigger: ") + String(settings.triggerDistanceCm, 1) + " cm"
            : "📐 Calibration failed\n\n" + String(Calibration::resultText()));
      })) { reply(409, F("Calibration is already running")); return; }
  reply(202, F("Calibration started"));
}
static String hourText(uint8_t hour) {
  const uint8_t h = hour % 12 ? hour % 12 : 12;
  return String(h) + (hour < 12 ? " AM" : " PM");
}
static void nightMode(bool on) {
  const bool changed = settings.nightMode != on;
  if (!saveSettings([&]() { settings.nightMode = on; })) return;
  device.nightDisarmed = false;
  ok();
  if (!changed || quietRequest()) return;
  Notify::sendTextMessage(!on ? String(F("🌙 Night Mode is off")) : "🌙 Night Mode is on\n\nThe Sensor arms itself from " +
      hourText(settings.nightStartHour) + " to " + hourText(settings.nightEndHour) + "." +
      (device.calibrated() ? F("") : F("\n\n⚠️ Calibrate it first. Until then it does not arm.")));
}
static void telegramAlerts(bool on) {
  const uint32_t pausedFor = device.mutedSince ? uint32_t(millis() - device.mutedSince) / 60000UL : 0;
  if (!saveSettings([&]() { settings.alarmEnabled = on; })) return;
  device.mutedSince = on ? 0 : (millis() | 1U);
  ok();
  if (!on) Notify::sendTextMessage(F("🔕 Telegram alerts are paused\n\nThe Buzzers still sound."), true);
  else if (!quietRequest()) Notify::sendTextMessage(String(F("🔔 Telegram alerts are on again\n\nThey were paused for ")) + String(pausedFor) + " min.");
}
static void restart() {
  saveShutdownTime();
  reply(200, F("Restarting"));
  delay(300);
  ESP.restart();
}
static void factoryReset() {
  if (device.armed || Alarm::isActive() || Alarm::deliveryPending() || Calibration::isRunning()) {
    reply(409, F("Disarm, stop the alarm and finish calibration first")); return;
  }
  if (!EsgErase::request()) { reply(503, F("Reset could not be stored")); return; }
  reply(200, F("Reset persisted; restarting"));
  delay(500);
  ESP.restart();
}

bool handleControl(const String &path) {
  struct Route { char path[16]; void (*run)(); };
  static constexpr Route routes[] PROGMEM = {
    {"/arm", []() { if (!refuseArm(Control::arm(quietRequest()))) ok(); }},
    {"/disarm", []() { okSaved(Control::disarm(quietRequest())); }},
    {"/applymode", applyMode},
    {"/stop", []() { Alarm::stop(settings); deliveryReply(); }},
    {"/panic", startPanic},
    {"/test", []() {
      if (Alarm::deliveryPending() || Alarm::isActive()) { reply(409, F("An alarm is in progress")); return; }
      Alarm::testBuzzer(settings); deliveryReply();
    }},
    {"/estop/on", []() { Control::setEmergencyStop(true); ok(); }},
    {"/estop/off", []() { Control::setEmergencyStop(false); ok(); }},
    {"/nightmode/on", []() { nightMode(true); }},
    {"/nightmode/off", []() { nightMode(false); }},
    {"/mute", []() { telegramAlerts(false); }},
    {"/unmute", []() { telegramAlerts(true); }},
    {"/testmode/on", []() { Notify::setTestMode(true); ok(); }},
    {"/testmode/off", []() { Notify::setTestMode(false); ok(); }},
    {"/buzzer/on", []() { if (saveSettings([]() { settings.buzzerMasterEnabled = true; })) ok(); }},
    {"/buzzer/off", []() { if (saveSettings([]() { settings.buzzerMasterEnabled = false; })) ok(); }},
    {"/calibrate", calibrate},
    {"/restart", restart},
    {"/factoryreset", factoryReset},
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
