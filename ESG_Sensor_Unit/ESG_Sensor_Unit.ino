// Echo Smart Guard - Sensor Unit
//
// Measures the distance across a doorway or passage and tells the linked
// Buzzers to sound when something enters the zone.
//
// The order in loop() matters: measure and decide first, deliver an alarm next,
// then serve the app, and only then do optional internet work.

#include "config.h"
#include "state.h"
#include "alarm.h"
#include "alarm_policy.h"
#include "calibration.h"
#include "device_health.h"
#include "echo_policy.h"
#include "mode_sync.h"
#include "esg_identity_store.h"
#include "esg_ota_public_key.h"
#include "event_log.h"
#include "network_recovery.h"
#include "home_access.h"
#include "notify.h"
#include "sensor.h"
#include "setup_code.h"
#include "stats.h"
#include "storage.h"
#include "web_security.h"
#include "webserver.h"
#include "wifi.h"
#include <Updater.h>
#include <WiFiClientSecureBearSSL.h>
#include <time.h>

Settings settings;
DeviceState device;

static Esg06::Detection detection;
static Esg06::FaultStreak echoFault;
static EsgEcho::WallTracker wallTracker;
static EsgEcho::Fault currentFault = EsgEcho::Fault::None;

// ---- Echo environment (declared in state.h) -------------------------------------
// Defined with qualified names, like Control::arm, so the .ino prototype
// generator leaves them alone.
EsgEcho::Mode Echo::mode() { return EsgEcho::modeOf(settings.extra.detectMode); }
// The wall echo follows the air temperature (echo_policy.h); only a steady wall is a reference.
float Echo::temperatureScale() {
  if (wallTracker.ref != settings.wallDistanceCm) wallTracker.reset(settings.wallDistanceCm);
  return mode() == EsgEcho::Mode::Wall && settings.wallDistanceCm > 0 ? wallTracker.scale() : 1.0f;
}
float Echo::triggerCm() { return settings.triggerDistanceCm * temperatureScale(); }
float Echo::releaseCm() { return Esg15::releaseDistance(triggerCm(), settings.wallDistanceCm * temperatureScale()); }
EsgEcho::Fault Echo::fault() { return currentFault; }
// Measuring well enough to protect, judged from the current pings only. Used
// before accepting a manual trigger distance without a calibration.
bool Echo::responding() { return Sensor::quality().filled >= 16 && !EsgEcho::hardFault(EsgEcho::faultOf(Sensor::quality(), EsgEcho::Mode::Open)); }

static BearSSL::PublicKey otaKey;
static BearSSL::HashSHA256 otaHash;
static BearSSL::SigningVerifier otaVerifier(&otaKey);

// ---- State -------------------------------------------------------------------
bool DeviceState::calibrated() const { return Esg15::usableTrigger(settings.triggerDistanceCm); }
bool DeviceState::watching() const {
  return !EsgHealth::safeMode() && !Storage::needsRecovery() && armed && !estopActive && !exitUntil && calibrated() && !Calibration::isRunning();
}
uint32_t DeviceState::estopRemainingSec() const {
  const uint32_t elapsed = millis() - estopSince;
  return estopActive && elapsed < ESG_ESTOP_DURATION_MS ? (ESG_ESTOP_DURATION_MS - elapsed) / 1000UL : 0;
}

uint32_t DeviceState::exitRemainingSec() const {
  const int32_t left = int32_t(exitUntil - millis());
  return armed && exitUntil && left > 0 ? uint32_t(left + 999) / 1000UL : 0;
}
bool DeviceState::movementWaiting() const { return watching() && !detection.latched && Sensor::closerPending(Echo::triggerCm()); }

Control::ArmResult Control::arm(bool quiet) {
  if (Calibration::isRunning()) return ArmResult::Calibrating;
  if (!device.calibrated()) return ArmResult::NotCalibrated;
  const bool saved = settings.armed;
  settings.armed = true;
  if (!Storage::save(settings)) { settings.armed = saved; return ArmResult::SaveFailed; }
  const bool wasArmed = device.armed;
  device.armed = true;
  device.armedByNightMode = device.nightGuess = device.nightDisarmed = false;
  Alarm::announceNow();
  if (wasArmed) return ArmResult::Ok;
  if (settings.exitDelaySec) {
    device.exitUntil = Esg06::deadline(millis(), uint32_t(settings.exitDelaySec) * 1000UL);
    device.announceExitEnd = !quiet;
    if (!quiet) Notify::sendTextMessage(String(F("🚪 Arming in ")) + String(settings.exitDelaySec) + F(" seconds\n\nLeave now if you are going out."));
  } else if (!quiet) Notify::sendTextMessage(F("🛡️ Armed"));
  return ArmResult::Ok;
}
bool Control::disarm(bool quiet) {
  const bool wasArmed = device.armed;
  device.armed = device.armedByNightMode = device.nightGuess = false;
  device.nightDisarmed = true;
  device.exitUntil = device.entryUntil = 0;
  device.announceExitEnd = false;
  settings.armed = false;
  const bool saved = Storage::save(settings);
  if (wasArmed && !quiet) Notify::sendTextMessage(F("🔓 Disarmed"));
  return saved;
}
void Control::setEmergencyStop(bool on) {
  if (on) {
    device.estopSince = millis();
    Alarm::stop(settings);
    if (!device.estopActive) Notify::sendTextMessage(String(F("⛔ Emergency Stop is on\n\nThe Sensor watches again at ")) +
        Notify::timeStringPlusSeconds(ESG_ESTOP_DURATION_MS / 1000UL) + '.');
  } else if (device.estopActive) Notify::sendTextMessage(F("✅ Emergency Stop has ended\n\nThe Sensor is working normally again."));
  device.estopActive = on;
}

// ---- Start -------------------------------------------------------------------
static void recordPreviousSession() {
  if (settings.sessionStartEpoch && settings.lastAliveEpoch >= settings.sessionStartEpoch) {
    const int slot = settings.historyCount % 5;
    settings.historyStart[slot] = settings.sessionStartEpoch;
    settings.historyEnd[slot] = settings.lastAliveEpoch;
    settings.historyCount = settings.historyCount < 250 ? settings.historyCount + 1 : 5 + (settings.historyCount + 1) % 5;
  }
  settings.sessionStartEpoch = 0; // set again when the time is known
  if (settings.bootCount != UINT32_MAX) ++settings.bootCount;
}

void setup() {
  { String pem(FPSTR(ESG_OTA_PUBLIC_KEY)); otaKey.parse(pem.c_str()); }
  Update.installSignature(&otaHash, &otaVerifier);
  Serial.begin(SERIAL_BAUD_RATE);
  delay(200);
  Serial.printf_P(PSTR("\n[BOOT] %s Sensor %s at %u MHz, %s\n"), FIRMWARE_NAME, FIRMWARE_VERSION, ESP.getCpuFreqMHz(), ESP.getResetReason().c_str());

  const EsgBoot::Action request = EsgBoot::begin();
  if (request == EsgBoot::Action::Erase) EsgErase::request();
  if (!EsgErase::runIfRequested()) Serial.println(F("[BOOT] Erase not finished; it continues at the next start"));
  EsgHealth::begin();
  if (!EsgRuntime::begin(EsgRuntime::RoleSensor)) return;

  Storage::loadInto(settings);
  EsgAccess::begin(settings.dashboardUsername, settings.dashboardPassword);
  EsgMode::begin(settings.currentMode, settings.deviceId);
  EventLog::begin();
  if (!EsgHealth::safeMode() && !Storage::needsRecovery()) {
    recordPreviousSession();
    if (!device.calibrated()) settings.armed = false; // it could not detect anything
    Storage::save(settings);
    device.armed = settings.armed;
    if (settings.nightMode && !device.armed && device.calibrated()) {
      // The time is not known yet. Protect until it is; Night Mode corrects this.
      device.armed = device.armedByNightMode = device.nightGuess = true;
    }
    Sensor::begin();
  }
  Notify::begin(&settings, &device);
  Stats::begin();
  WiFiManager::begin(settings);
  if (request == EsgBoot::Action::Recovery) WiFiManager::openRecovery();
  DashboardServer::begin();
  configTime(ESG_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
  Serial.println(device.calibrated() ? F("[BOOT] Calibrated") : F("[BOOT] Not calibrated; use the app"));
}

// ---- Detection -----------------------------------------------------------------
static uint16_t insideSince = 0, detectMs = 0; // for the latency report
static void raiseIntrusion() {
  Alarm::trigger(settings, detectMs);
  Stats::recordIntrusion();
  Esg06::broadcastStateHint();
  if (settings.alarmEnabled) Notify::sendIntruderAlert(Alarm::getTriggerCount());
}
static void serviceDelays() {
  if (!device.armed || device.estopActive) {
    device.entryUntil = device.exitUntil = 0;
    device.announceExitEnd = false;
    detection.reset();
    return;
  }
  const uint32_t now = millis();
  if (Esg06::due(now, device.exitUntil)) {
    device.exitUntil = 0;
    detection.reset();
    Sensor::discardPartial();
    Esg06::broadcastStateHint();
    if (device.announceExitEnd) { device.announceExitEnd = false; Notify::sendTextMessage(F("🛡️ The exit delay has ended and the Sensor is watching")); }
  }
  if (Esg06::due(now, device.entryUntil)) { device.entryUntil = 0; detectMs = 0; if (!device.exitUntil) raiseIntrusion(); }
}
static Esg06::Zone zoneOf(float cm) {
  return device.calibrated()
      ? Esg06::zoneFor(cm, Echo::triggerCm(), Echo::releaseCm())
      : cm > 0 ? Esg06::Zone::Clear : Esg06::Zone::Invalid;
}
// Decides about an alarm with every single ping.
static void handlePing(float cm, uint16_t sentAt, bool early, bool watching) {
  const auto zone = zoneOf(cm);
  const uint8_t profile = settings.sensitivityProfile;
  if (!detection.count && !detection.agree && zone == Esg06::Zone::Inside) insideSince = sentAt;
  if (detection.sample(watching, zone, profile == 0 ? CONFIRM_PINGS_PET : profile == 2 ? CONFIRM_PINGS_HIGH : CONFIRM_PINGS_NORMAL,
      cm, profile == 1 ? AGREE_PINGS_NORMAL : profile == 2 ? AGREE_PINGS_HIGH : 0, early) && !device.entryUntil) {
    detectMs = uint16_t(Sensor::pingClock() - insideSince);
    if (settings.entryDelaySec) {
      device.entryUntil = Esg06::deadline(millis(), uint32_t(settings.entryDelaySec) * 1000UL);
      Esg06::broadcastStateHint();
    } else raiseIntrusion();
  }
}
// Everything slower uses the filtered reading, the median of three pings.
static void handleReading(float cm, bool watching) {
  device.lastDistanceCm = cm;
  const auto zone = zoneOf(cm);
  if (detection.sustainedTick(watching, zone, device.entryUntil != 0, millis(), uint32_t(settings.sustainedThresholdSec) * 1000UL)) {
    Alarm::triggerSustained(settings);
    if (settings.alarmEnabled) Notify::sendTextMessage(F("🚨 Someone is still in the protected zone"), false, true);
  }
  // Only echoes near the wall while nothing is happening follow the temperature.
  if (Echo::mode() == EsgEcho::Mode::Wall) wallTracker.sample(cm, zone == Esg06::Zone::Clear && !detection.count && !detection.latched);

  const auto mode = Echo::mode();
  const auto kind = Sensor::lastReadingKind();
  const EsgEcho::Ping majority = kind == Sensor::ReadingKind::Open ? EsgEcho::Ping::Open
      : kind == Sensor::ReadingKind::Timeout ? EsgEcho::Ping::NoResponse : EsgEcho::Ping::Stuck;
  const bool healthy = cm > 0 || EsgEcho::healthyWithoutEcho(majority, mode);
  Stats::recordSensorReading(cm, healthy);

  // Faults come from the last 64 pings, never from Open Area Mode alone.
  currentFault = EsgEcho::faultOf(Sensor::quality(), mode);
  Stats::setEchoFault(currentFault != EsgEcho::Fault::None);
  const bool reported = echoFault.sent && echoFault.kind != 0;
  const uint32_t limit = uint32_t(EsgEcho::hardFault(currentFault) ? TAMPER_SUSTAINED_SEC : ECHO_ENV_FAULT_SEC) * 1000UL;
  if (echoFault.sample(uint8_t(currentFault), watching, millis(), limit)) {
    using EsgEcho::Fault;
    Notify::sendTextMessage(String(F("⚠️ The Sensor cannot measure properly\n\n")) +
        (currentFault == Fault::Stuck ? F("Its echo line stays high. Check the wiring and the module.")
       : currentFault == Fault::NoResponse ? F("It does not respond. Check its wiring and 5 V supply.")
       : currentFault == Fault::Blind ? F("The probe seems covered, wet or blocked. Clean it and clear the space in front.")
       : F("The wall no longer returns an echo. Something may absorb the sound, or the Sensor has moved. Calibrate again.")) +
        F("\n\nUntil this clears, it may miss intruders."), false, true);
  } else if (reported && watching && currentFault == EsgEcho::Fault::None) {
    Notify::sendTextMessage(F("✅ The Sensor is measuring normally again"), false, true);
  }
}
static void watchForFrozenSensor() {
  static bool reported = false;
  const bool frozen = Stats::isSensorFrozen();
  if (frozen && !reported) Notify::sendTextMessage(F("⚠️ The Sensor reading has not changed at all for a while\n\nCheck the wiring if this continues."), false, true);
  reported = frozen;
}
static void serviceDetection() {
  static bool wasWatching = false, wasTest = false;
  const bool watching = device.watching(), test = Notify::isTestMode();
  if (watching != wasWatching || test != wasTest) { detection.reset(); Sensor::discardPartial(); wasWatching = watching; wasTest = test; }
  Stats::recordState(device.armed, !settings.alarmEnabled, device.estopActive, watching);
  if (Calibration::isRunning()) { Calibration::tick(); return; }
  // After a long network call several readings wait; handle every one of them.
  float ping = -1.0f, cm = -1.0f;
  uint16_t sentAt = 0;
  bool early = false;
  for (uint8_t n = 0; n < 144 && Sensor::pollPing(ping, sentAt, early); ++n) {
    handlePing(ping, sentAt, early, watching);
    if (Sensor::addToReading(ping, cm)) handleReading(cm, watching);
  }
  Sensor::watchZone(watching && !detection.latched && settings.sensitivityProfile ? Echo::triggerCm() : 0);
  watchForFrozenSensor();
}
// The longest time the Sensor stored echoes without looking at them. An alarm
// can be late by this much. Counted from the moment it starts to watch.
static void measurePause() {
  static bool was = false;
  static uint32_t last = 0;
  const uint32_t now = millis();
  const bool watching = device.watching();
  if (watching && !was) device.longestPauseMs = 0;
  else if (watching && now - last > device.longestPauseMs) device.longestPauseMs = now - last;
  was = watching; last = now;
}

// ---- Time based work -------------------------------------------------------------
static void serviceNightMode() {
  if (!settings.nightMode) return;
  const time_t now = time(nullptr);
  if (now <= 100000) return;
  const int hour = localtime(&now)->tm_hour, start = settings.nightStartHour, end = settings.nightEndHour;
  const bool night = start == end || (start < end ? hour >= start && hour < end : hour >= start || hour < end);
  static bool warned = false; // once per night
  if (!night) device.nightDisarmed = warned = false;
  if (night && device.armedByNightMode) device.nightGuess = false;
  const auto step = Esg15::nightStep(night, device.armed, device.armedByNightMode, device.nightDisarmed, Calibration::isRunning(), settings.triggerDistanceCm);
  if (step == Esg15::NightStep::Arm) {
    device.armed = device.armedByNightMode = true;
    warned = false;
    Alarm::announceNow();
    Esg06::broadcastStateHint();
    Notify::sendTextMessage(F("🌙 Night Mode armed the Sensor"));
  } else if (step == Esg15::NightStep::NotCalibrated && !warned) {
    warned = true;
    Notify::sendTextMessage(F("⚠️ Not armed, no protection tonight\n\nNight Mode is on, but the Sensor is not calibrated. Calibrate it in the app; it then arms itself."), false, true);
  } else if (step == Esg15::NightStep::Disarm) {
    const bool guess = device.nightGuess;
    device.armed = device.armedByNightMode = device.nightGuess = false;
    Esg06::broadcastStateHint();
    if (!guess) Notify::sendTextMessage(F("🌙 Night Mode has ended and the Sensor is disarmed"));
  }
}
static void serviceEmergencyStop() {
  if (!device.estopActive || device.estopRemainingSec() > 0) return;
  Control::setEmergencyStop(false);
  Esg06::broadcastStateHint();
}
static void serviceSessionLog() {
  static bool marked = false;
  static uint32_t savedAt = 0;
  const time_t now = time(nullptr);
  if (now <= 100000 || (marked && uint32_t(millis() - savedAt) < ALIVE_SAVE_INTERVAL_MS)) return;
  if (!marked) settings.sessionStartEpoch = uint32_t(now);
  settings.lastAliveEpoch = uint32_t(now);
  marked = true; savedAt = millis();
  Storage::save(settings);
}
static void serviceSerial() {
  static String line;
  while (Serial.available()) {
    const char c = char(Serial.read());
    if (c != '\n') { if (line.length() < 32) line += c; continue; }
    line.trim();
    if (line == F("STATUS")) { EsgRuntime::printStatus(); Serial.printf_P(PSTR("[STATUS] heap %lu, lowest %lu\n"), static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(EsgHealth::state().minHeap)); }
    else if (line == F("OTAIDENTITY")) DashboardServer::printImageIdentity();
    // Printed only before the first setup, while the unit is being prepared.
    else if (line == F("SETUPCODE") && !settings.extra.configured) Serial.println("[SETUPCODE] " + EsgSetupCode::createOrRead());
    else Serial.println(F("Commands: STATUS, OTAIDENTITY, SETUPCODE"));
    line = "";
  }
}
static void serviceInternet() {
  // Not while a detection is being decided. Once the alarm is raised, the message
  // must go out even while somebody stays in the zone.
  if (!WiFiManager::isConnected() || Alarm::deliveryPending() || (detection.count && !detection.latched) || device.movementWaiting()) return;
  Alarm::checkHeartbeat(settings);
  if (device.entryUntil) return;
  Notify::service(Alarm::isActive());
}

void loop() {
  EsgBoot::tick();
  if (!EsgRuntime::ready()) { delay(10); return; } // the power-cycle erase still works
  EsgHealth::tick();
  const bool restricted = EsgHealth::safeMode() || Storage::needsRecovery();
  if (!restricted) {
    measurePause();
    serviceDelays();
    serviceDetection();
    serviceDelays();
    Alarm::update(settings, device.armed && !device.estopActive && !device.exitUntil);
  }
  const bool idle = !Alarm::isActive() && !Alarm::deliveryPending();
  WiFiManager::retry(settings, idle, Alarm::deliveryPending());
  DashboardServer::handleClient();
  serviceSerial();
  if (restricted) { delay(1); return; }

  static bool wasConnected = false, announced = false;
  const bool connected = WiFiManager::isConnected();
  if (connected && !wasConnected) Alarm::announceNow();
  wasConnected = connected;
  if (connected && !announced && !EsgDirect::active()) { announced = true; Notify::sendTextMessage(F("✅ The Sensor is online")); }

  serviceNightMode();
  serviceEmergencyStop();
  serviceSessionLog();
  Storage::service(settings);
  EventLog::service(idle);
  Notify::expirePending();
  serviceInternet();
  delay(1);
}
