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
#include "esg_identity_store.h"
#include "esg_ota_public_key.h"
#include "event_log.h"
#include "network_recovery.h"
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

Control::ArmResult Control::arm(bool quiet) {
  if (Calibration::isRunning()) return ArmResult::Calibrating;
  if (!device.calibrated()) return ArmResult::NotCalibrated;
  const bool saved = settings.armed;
  settings.armed = true;
  if (!Storage::save(settings)) { settings.armed = saved; return ArmResult::SaveFailed; }
  const bool wasArmed = device.armed;
  device.armed = true;
  device.armedByNightMode = device.nightGuess = device.nightDisarmed = false;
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
  EventLog::begin();
  if (!EsgHealth::safeMode() && !Storage::needsRecovery()) {
    recordPreviousSession();
    Storage::save(settings);
    device.armed = settings.armed;
    if (settings.nightMode && !device.armed) {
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
static void raiseIntrusion() {
  Alarm::trigger(settings);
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
  if (Esg06::due(now, device.entryUntil)) { device.entryUntil = 0; if (!device.exitUntil) raiseIntrusion(); }
}
static void handleReading(float cm, bool watching) {
  device.lastDistanceCm = cm;
  const auto zone = device.calibrated()
      ? Esg06::zoneFor(cm, settings.triggerDistanceCm, Esg15::releaseDistance(settings.triggerDistanceCm, settings.wallDistanceCm))
      : cm > 0 ? Esg06::Zone::Clear : Esg06::Zone::Invalid;
  const uint8_t required = settings.sensitivityProfile == 0 ? 5 : settings.sensitivityProfile == 2 ? 1 : INTRUSION_CONFIRM_READINGS;
  if (detection.sample(watching, zone, required) && !device.entryUntil) {
    if (settings.entryDelaySec) {
      device.entryUntil = Esg06::deadline(millis(), uint32_t(settings.entryDelaySec) * 1000UL);
      Esg06::broadcastStateHint();
    } else raiseIntrusion();
  }
  if (detection.sustainedTick(watching, zone, device.entryUntil != 0, millis(), uint32_t(settings.sustainedThresholdSec) * 1000UL)) {
    Alarm::triggerSustained(settings);
    if (settings.alarmEnabled) Notify::sendTextMessage(F("🚨 Someone is still in the protected zone"), false, true);
  }
  Stats::recordSensorReading(cm, cm > 0);

  const auto kind = Sensor::lastReadingKind();
  if (echoFault.sample(static_cast<uint8_t>(kind), watching, millis(), uint32_t(TAMPER_SUSTAINED_SEC) * 1000UL)) {
    Notify::sendTextMessage(String(F("⚠️ The Sensor cannot measure properly\n\n")) +
        (kind == Sensor::ReadingKind::BlindZone ? F("Something may be covering it.") : F("No usable echo returns. Check the wiring and what it points at.")), false, true);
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
  float cm = -1.0f;
  for (uint8_t n = 0; n < 48 && Sensor::pollDistanceCM(cm); ++n) handleReading(cm, watching);
  watchForFrozenSensor();
}

// ---- Time based work -------------------------------------------------------------
static void serviceNightMode() {
  if (!settings.nightMode) return;
  const time_t now = time(nullptr);
  if (now <= 100000) return;
  const int hour = localtime(&now)->tm_hour, start = settings.nightStartHour, end = settings.nightEndHour;
  const bool night = start == end || (start < end ? hour >= start && hour < end : hour >= start || hour < end);
  if (!night) device.nightDisarmed = false;
  if (night && device.armedByNightMode) device.nightGuess = false;
  if (night && !device.armed && !device.nightDisarmed) {
    device.armed = device.armedByNightMode = true;
    Esg06::broadcastStateHint();
    Notify::sendTextMessage(device.calibrated() ? F("🌙 Night Mode armed the Sensor") : F("⚠️ Night Mode is on, but the Sensor is not calibrated and cannot protect"), false, !device.calibrated());
  } else if (!night && device.armedByNightMode) {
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
  if (!WiFiManager::isConnected() || Alarm::deliveryPending() || device.entryUntil || device.exitUntil || detection.count) return;
  static uint8_t turn = 0;
  turn = (turn + 1) % 3;
  if (turn == 0) { if (!Alarm::isActive()) Alarm::checkHeartbeat(settings); }
  else if (EsgDirect::active()) return;
  else if (turn == 1) Notify::servicePending(Alarm::isActive());
  else if (!Alarm::isActive()) Notify::checkIncomingCommands();
}

void loop() {
  EsgBoot::tick();
  if (!EsgRuntime::ready()) { delay(10); return; } // the power-cycle erase still works
  EsgHealth::tick();
  const bool restricted = EsgHealth::safeMode() || Storage::needsRecovery();
  if (!restricted) {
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
