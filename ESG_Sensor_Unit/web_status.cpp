#include "device_health.h"
#include "mode_sync.h"
#include "esg_identity_protocol.h"
#include "event_log.h"
#include "json_stream.h"
#include "sensor.h"
#include "stats.h"
#include "web_internal.h"

namespace Web {
static uint32_t secondsSince(uint32_t since) { return uint32_t(millis() - since) / 1000UL; }

static void writeDevice(JsonStream &j) {
  j.text(F("firmwareVersion"), FIRMWARE_VERSION);
  j.text(F("buildId"), ESG_BUILD_ID);
  j.text(F("buildRole"), "sensor");
  j.text(F("deviceName"), settings.deviceName);
  j.text(F("deviceId"), settings.deviceId);
  j.text(F("bootEpoch"), EsgIdentity::bootEpoch());
  j.number(F("uptimeSeconds"), millis() / 1000UL);
  j.text(F("resetReason"), ESP.getResetReason());
  j.flag(F("persistenceBlocked"), Storage::persistenceBlocked());
  j.flag(F("safeMode"), EsgHealth::safeMode());
  j.text(F("updateCheck"), EsgHealth::updateState());
  j.number(F("cpuMHz"), ESP.getCpuFreqMHz());
  j.number(F("freeHeapBytes"), ESP.getFreeHeap());
  j.number(F("minFreeHeapBytes"), EsgHealth::state().minHeap);
  j.number(F("minMaxBlockBytes"), EsgHealth::state().minBlock);
  j.number(F("restartsSincePowerOn"), EsgHealth::restartsSincePowerOn());
  j.text(F("lastCrash"), EsgHealth::lastCrash());
}
static void writeProtection(JsonStream &j) {
  j.flag(F("armed"), device.armed);
  j.flag(F("armedByNightMode"), device.armedByNightMode);
  j.flag(F("watching"), device.watching());
  j.number(F("exitRemainingSec"), device.exitRemainingSec());
  j.text(F("currentMode"), settings.currentMode);
  j.number(F("modeRev"), EsgMode::current().rev); // mode sync (mode_sync.h)
  j.flag(F("testMode"), Notify::isTestMode());
  j.flag(F("nightMode"), settings.nightMode);
  j.number(F("nightStartHour"), settings.nightStartHour);
  j.number(F("nightEndHour"), settings.nightEndHour);
  j.number(F("exitDelaySec"), settings.exitDelaySec);
  j.number(F("entryDelaySec"), settings.entryDelaySec);
  j.number(F("sensitivityProfile"), settings.sensitivityProfile);
  j.flag(F("estopActive"), device.estopActive);
  j.number(F("estopRemainingSec"), device.estopRemainingSec());
  j.flag(F("alarmActive"), Alarm::isActive());
  j.text(F("alarmEventKind"), Alarm::eventKind());
  j.flag(F("alarmDeliveryPending"), Alarm::deliveryPending());
  j.number(F("alarmTargets"), Alarm::deliveryTargets());
  j.number(F("alarmAcknowledged"), Alarm::deliveryAcknowledged());
  const Alarm::Timing &timing = Alarm::timing();
  j.number(F("alarmDetectMs"), timing.detectMs);
  j.number(F("alarmSendMs"), timing.sendMs);
  j.number(F("alarmConfirmMs"), timing.confirmMs);
  j.number(F("alarmAttempts"), timing.attempts);
  j.number(F("longestPauseMs"), device.longestPauseMs);
  j.number(F("triggerCount"), Alarm::getTriggerCount());
  j.number(F("lastTriggerSecAgo"), Alarm::getLastTriggerMillis() ? int64_t(secondsSince(Alarm::getLastTriggerMillis())) : -1);
  j.number(F("todayIntrusions"), Stats::getTodayIntrusions());
  j.openArray(F("events"));
  EventLog::Entry e;
  for (uint8_t n = 0; n < 5 && EventLog::get(n, e); ++n) {
    j.openObject();
    j.number(F("epoch"), e.epoch);
    j.text(F("kind"), String(EventLog::name(e.kind)));
    j.closeObject();
  }
  j.closeArray();
}
static void writeSensor(JsonStream &j) {
  j.flag(F("distanceValid"), device.lastDistanceCm > 0);
  j.decimal(F("distanceCm"), device.lastDistanceCm, 1);
  j.flag(F("calibrated"), device.calibrated());
  j.flag(F("calibrating"), Calibration::isRunning());
  j.number(F("calibrationPercent"), Calibration::percent());
  j.number(F("calibrationRuns"), Calibration::sequence());
  j.text(F("calibrationResult"), String(Calibration::resultCode()));
  j.decimal(F("triggerDistanceCm"), settings.triggerDistanceCm, 1);
  j.decimal(F("wallDistanceCm"), settings.wallDistanceCm, 1);
  j.number(F("lastCalibrationEpoch"), settings.lastCalibrationEpoch);
  j.text(F("sensorHealth"), Stats::getSensorHealth());
  j.flag(F("sensorFrozen"), Stats::isSensorFrozen());
  j.decimal(F("minDistToday"), Stats::getMinDistanceToday(), 1);
  j.decimal(F("maxDistToday"), Stats::getMaxDistanceToday(), 1);
  j.decimal(F("avgDistToday"), Stats::getAvgDistanceToday(), 1);
  j.number(F("sensorDropped"), Sensor::droppedSamples());
  // Open-area support (echo_policy.h). Older apps ignore these.
  const auto mode = Echo::mode();
  j.text(F("detectMode"), String(EsgEcho::modeName(mode)));
  j.decimal(F("effectiveTriggerCm"), Echo::triggerCm(), 1);
  j.decimal(F("temperatureScale"), Echo::temperatureScale(), 3);
  j.decimal(F("triggerLimitCm"), mode == EsgEcho::Mode::Open || settings.wallDistanceCm <= 0
      ? float(OPEN_MAX_TRIGGER_CM) : settings.wallDistanceCm - Esg15::safetyMargin(settings.wallDistanceCm), 0);
  j.text(F("echoFault"), String(EsgEcho::faultName(Echo::fault())));
  const auto &q = Sensor::quality();
  using EsgEcho::Ping;
  j.number(F("echoValidPct"), q.pct(Ping::Valid));
  j.number(F("echoOpenPct"), q.pct(Ping::Open) + q.pct(Ping::Far));
  j.number(F("echoNoResponsePct"), q.pct(Ping::NoResponse));
  j.number(F("echoStuckPct"), q.pct(Ping::Stuck));
  j.number(F("echoBlindPct"), q.pct(Ping::Blind));
  const uint32_t age = Sensor::lastEchoAgeMs();
  j.number(F("lastEchoAgeSec"), age == UINT32_MAX ? int64_t(-1) : int64_t(age / 1000UL));
  j.number(F("riseLatencyUs"), Sensor::riseLatencyUs());
  j.number(F("noEchoPulseUs"), Sensor::noEchoPulseUs());
}
static void writeNetwork(JsonStream &j) {
  j.text(F("ipAddress"), WiFiManager::getIPAddress());
  j.text(F("ssid"), settings.extra.wifiSSID);
  j.number(F("rssi"), WiFiManager::getRSSI());
  j.flag(F("alarmEnabled"), settings.alarmEnabled); // Telegram alerts, not the siren
  j.number(F("muteElapsedSec"), device.mutedSince && !settings.alarmEnabled ? secondsSince(device.mutedSince) : 0);
  j.flag(F("notifyOtherEnabled"), settings.notifyOtherEnabled);
  j.flag(F("botConfigured"), Notify::isConfigured());
  j.flag(F("telegramCommands"), settings.extra.telegramCommands != 0);
  j.number(F("telegramPending"), Notify::pendingCount());
  j.number(F("todayAlerts"), Stats::getTodayAlerts());
  j.number(F("totalAlertsSent"), Notify::getTotalSent());
  j.text(F("telegramChatId2"), settings.telegramChatId2);
  j.text(F("telegramChatId3"), settings.telegramChatId3);
}
static void writeBuzzers(JsonStream &j) {
  j.flag(F("buzzerMasterEnabled"), settings.buzzerMasterEnabled);
  j.number(F("shortBuzzerSec"), settings.alarmDurationSec);
  j.number(F("longBuzzerSec"), settings.longTermBuzzerDurationSec);
  j.number(F("sustainedThresholdSec"), settings.sustainedThresholdSec);
  j.number(F("shortBuzzerPattern"), settings.shortTermBuzzerPattern);
  j.number(F("longBuzzerPattern"), settings.longTermBuzzerPattern);
  j.flag(F("buzzerReachable"), Alarm::isBuzzerReachable());
  auto list = [&](const __FlashStringHelper *key, void (*write)(JsonStream &, int)) {
    j.openArray(key);
    for (int i = 0; i < MAX_BUZZER_UNITS; ++i) if (settings.buzzerIps[i][0]) write(j, i);
    j.closeArray();
  };
  list(F("buzzerIps"), [](JsonStream &o, int i) { o.text(nullptr, Alarm::peerDisplayAddress(String(settings.buzzerIps[i]))); });
  list(F("buzzerReachableList"), [](JsonStream &o, int i) { o.flag(nullptr, Alarm::isBuzzerSlotReachable(i)); });
  list(F("buzzerStates"), [](JsonStream &o, int i) { o.text(nullptr, String(Alarm::buzzerStateName(i))); });
  list(F("buzzerLinks"), [](JsonStream &o, int i) {
    const auto link = Alarm::linkOf(String(settings.buzzerIps[i]));
    o.text(nullptr, String(link == Alarm::Link::Packet ? F("packet") : link == Alarm::Link::Https ? F("https") : F("unknown")));
  });
  list(F("buzzerConnectedSince"), [](JsonStream &o, int i) { o.number(nullptr, Alarm::getBuzzerConnectedSince(i)); });
  j.openArray(F("peers"));
  for (size_t i = 0; i < EsgRuntime::peerCount(); ++i) {
    const String label(EsgRuntime::peer(i)->label);
    bool used = false;
    for (const auto &slot : settings.buzzerIps) used = used || label == slot;
    j.openObject();
    j.number(F("index"), i + 1);
    j.text(F("ip"), Alarm::peerDisplayAddress(label) == label ? String() : Alarm::peerDisplayAddress(label));
    j.flag(F("active"), used);
    j.closeObject();
  }
  j.closeArray();
}
static void writeHistory(JsonStream &j) {
  const uint64_t times[] = {Stats::getProtectionTimeMs(), Stats::getPauseTimeMs(), Stats::getEstopTimeMs(), Stats::getLongestArmedMs()};
  j.number(F("protectionSec"), int64_t(times[0] / 1000ULL));
  j.number(F("pauseSec"), int64_t(times[1] / 1000ULL));
  j.number(F("estopTotalSec"), int64_t(times[2] / 1000ULL));
  j.number(F("longestArmedSec"), int64_t(times[3] / 1000ULL));
  j.number(F("sessionStartEpoch"), settings.sessionStartEpoch);
  const int count = settings.historyCount, shown = count < 5 ? count : 5;
  for (int pass = 0; pass < 2; ++pass) {
    j.openArray(pass ? F("historyEnd") : F("historyStart"));
    for (int n = 0; n < shown; ++n) j.number(nullptr, (pass ? settings.historyEnd : settings.historyStart)[(count - 1 - n) % 5]);
    j.closeArray();
  }
}

bool handleStatus() {
  if (!allowed()) return true;
  JsonStream j(server);
  writeDevice(j);
  writeProtection(j);
  writeSensor(j);
  writeNetwork(j);
  writeBuzzers(j);
  writeHistory(j);
  return true;
}
} // namespace Web
