/*
  storage.cpp — v5: added buzzerDeviceIp/deviceName/deviceId (dashboard-
  editable, persisted). Migrates from v1/v2/v3/v4 preserving everything
  — nothing is wiped on upgrade.
*/

#include "storage.h"
#include "config.h"
#include <EEPROM.h>
#if __has_include("esg_identity_secret_local.h") && __has_include("esg_tls_secret_local.h")
#include "esg_identity_protocol.h"
#endif

// Generates a short, genuinely-unique-per-device ID (4 letters + 4
// digits, e.g. "QXNK4821") from the ESP8266's own hardware chip ID —
// every physical chip has a different one, so this needs no true RNG
// and produces the same ID again on every boot (stable, not
// re-randomized each time), while still being unique across units.
// Only used to fill in a fresh device's default — never overwrites an
// ID the user has already customized.
static String generateDeviceId() {
  uint32_t seed = ESP.getChipId();
  String id = "";
  // 4 letters — different bit-slices of the seed, mixed with distinct
  // odd multipliers so they don't all just track the same low bits.
  for (int i = 0; i < 4; i++) {
    uint32_t v = (seed >> (i * 5)) * (2654435761UL + i * 40503UL);
    id += (char)('A' + (v % 26));
  }
  // 4 digits — same idea, different mixing constants.
  for (int i = 0; i < 4; i++) {
    uint32_t v = (seed >> (i * 3 + 2)) * (2246822519UL + i * 3266489917UL);
    id += (char)('0' + (v % 10));
  }
  return id;
}

#define STORAGE_MAGIC        "ESF1"
#define STORAGE_VERSION      16
#define EEPROM_SIZE          1024
static_assert(sizeof(Settings) <= 880, "Existing V16 settings exceed original storage region");
static_assert(sizeof(Settings) <= 900, "Settings overlaps boot counter");
#define EEPROM_START_ADDR    0

struct SettingsV1 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount; uint16_t checksum;
};

struct SettingsV2 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  uint16_t checksum;
};

struct SettingsV3 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  uint16_t checksum;
};

struct SettingsV4 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  uint16_t checksum;
};


struct SettingsV5 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  uint16_t checksum;
};


struct SettingsV6 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  uint16_t checksum;
};


struct SettingsV7 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint16_t checksum;
};


struct SettingsV8 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  uint16_t checksum;
};

// Settings exactly as it existed before displaySkin was added (v9) — the
// multi-buzzer buzzerIps[5][16] array and on/off diagnostics history
// fields were already present at v9, so those are the only fields this
// version has that V8 doesn't.
struct SettingsV9 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  char buzzerIps[5][16];
  uint32_t sessionStartEpoch; uint32_t lastAliveEpoch;
  uint32_t historyStart[5]; uint32_t historyEnd[5]; uint8_t historyCount;
  uint16_t checksum;
};

// Settings exactly as it existed before currentMode was added (v10) —
// identical to V9 plus the single displaySkin byte.
struct SettingsV10 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  char buzzerIps[5][16];
  uint32_t sessionStartEpoch; uint32_t lastAliveEpoch;
  uint32_t historyStart[5]; uint32_t historyEnd[5]; uint8_t historyCount;
  uint8_t displaySkin;
  uint16_t checksum;
};

// Settings exactly as it existed before notifyOtherEnabled was added
// (v11) — identical to V10 plus the currentMode string.
struct SettingsV11 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  char buzzerIps[5][16];
  uint32_t sessionStartEpoch; uint32_t lastAliveEpoch;
  uint32_t historyStart[5]; uint32_t historyEnd[5]; uint8_t historyCount;
  uint8_t displaySkin;
  char currentMode[16];
  uint16_t checksum;
};

// Settings exactly as it existed before nightStartHour/nightEndHour
// were added (v12) — identical to V11 plus notifyOtherEnabled.
struct SettingsV12 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  char buzzerIps[5][16];
  uint32_t sessionStartEpoch; uint32_t lastAliveEpoch;
  uint32_t historyStart[5]; uint32_t historyEnd[5]; uint8_t historyCount;
  uint8_t displaySkin;
  char currentMode[16];
  bool notifyOtherEnabled;
  uint16_t checksum;
};

// Settings exactly as it existed before telegramChatId2/3 were added
// (v13) — identical to V12 plus nightStartHour/nightEndHour.
struct SettingsV13 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  char buzzerIps[5][16];
  uint32_t sessionStartEpoch; uint32_t lastAliveEpoch;
  uint32_t historyStart[5]; uint32_t historyEnd[5]; uint8_t historyCount;
  uint8_t displaySkin;
  char currentMode[16];
  bool notifyOtherEnabled;
  uint8_t nightStartHour;
  uint8_t nightEndHour;
  uint16_t checksum;
};

// Settings exactly as it existed before exitDelaySec/entryDelaySec/
// sensitivityProfile were added (v14) — identical to V13 plus
// telegramChatId2/telegramChatId3.
struct SettingsV14 {
  char magic[4]; uint8_t version;
  char wifiSSID[32]; char wifiPassword[64];
  float triggerDistanceCm; float wallDistanceCm; uint32_t lastCalibrationEpoch;
  bool alarmEnabled; uint16_t alarmDurationSec; bool autoArm; bool nightMode;
  int8_t timezoneOffsetHours; uint32_t bootCount;
  bool armed; bool oledOn;
  char telegramBotToken[48]; char telegramChatId[16];
  bool buzzerMasterEnabled; uint16_t longTermBuzzerDurationSec; uint16_t sustainedThresholdSec;
  char buzzerDeviceIp[16]; char deviceName[32]; char deviceId[24];
  char dashboardUsername[20]; char dashboardPassword[24];
  char siblingDevices[220];
  uint8_t shortTermBuzzerPattern; uint8_t longTermBuzzerPattern;
  char buzzerIps[5][16];
  uint32_t sessionStartEpoch; uint32_t lastAliveEpoch;
  uint32_t historyStart[5]; uint32_t historyEnd[5]; uint8_t historyCount;
  uint8_t displaySkin;
  char currentMode[16];
  bool notifyOtherEnabled;
  uint8_t nightStartHour;
  uint8_t nightEndHour;
  char telegramChatId2[16];
  char telegramChatId3[16];
  uint16_t checksum;
};

namespace Storage {

static uint16_t computeChecksum(const uint8_t *bytes, size_t len) {
  uint16_t sum = 0;
  for (size_t i = 0; i < len; i++) sum += bytes[i];
  return sum;
}
static uint16_t checksumOf(const Settings &s) { return computeChecksum((const uint8_t*)&s, offsetof(Settings, checksum)); }
static uint16_t checksumOfV1(const SettingsV1 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV1, checksum)); }
static uint16_t checksumOfV2(const SettingsV2 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV2, checksum)); }
static uint16_t checksumOfV3(const SettingsV3 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV3, checksum)); }
static uint16_t checksumOfV4(const SettingsV4 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV4, checksum)); }
static uint16_t checksumOfV5(const SettingsV5 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV5, checksum)); }
static uint16_t checksumOfV6(const SettingsV6 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV6, checksum)); }
static uint16_t checksumOfV7(const SettingsV7 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV7, checksum)); }
static uint16_t checksumOfV8(const SettingsV8 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV8, checksum)); }
static uint16_t checksumOfV9(const SettingsV9 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV9, checksum)); }
static uint16_t checksumOfV10(const SettingsV10 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV10, checksum)); }
static uint16_t checksumOfV11(const SettingsV11 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV11, checksum)); }
static uint16_t checksumOfV12(const SettingsV12 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV12, checksum)); }
static uint16_t checksumOfV13(const SettingsV13 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV13, checksum)); }
static uint16_t checksumOfV14(const SettingsV14 &s) { return computeChecksum((const uint8_t*)&s, offsetof(SettingsV14, checksum)); }

static Settings defaults() {
  Settings s; memset(&s, 0, sizeof(Settings));
  memcpy(s.magic, STORAGE_MAGIC, 4);
  s.version = STORAGE_VERSION;
  s.alarmEnabled = true;
  s.alarmDurationSec = DEFAULT_SHORT_TERM_BUZZER_SEC;
  s.armed = false;
  s.oledOn = true;
  strncpy(s.telegramBotToken, TELEGRAM_BOT_TOKEN, sizeof(s.telegramBotToken)-1);
  strncpy(s.telegramChatId, TELEGRAM_CHAT_ID, sizeof(s.telegramChatId)-1);
  s.buzzerMasterEnabled = true;
  s.longTermBuzzerDurationSec = DEFAULT_LONG_TERM_BUZZER_SEC;
  s.sustainedThresholdSec = DEFAULT_SUSTAINED_THRESHOLD_SEC;
  strncpy(s.buzzerDeviceIp, DEFAULT_BUZZER_DEVICE_IP, sizeof(s.buzzerDeviceIp)-1);
  strncpy(s.deviceName, DEFAULT_DEVICE_NAME, sizeof(s.deviceName)-1);
  generateDeviceId().toCharArray(s.deviceId, sizeof(s.deviceId));
  // Private identity supplies a unique default login; public builds stay locked.
#if __has_include("esg_identity_secret_local.h") && __has_include("esg_tls_secret_local.h")
  strncpy(s.dashboardUsername, "admin", sizeof(s.dashboardUsername)-1);
  EsgIdentity::sign("esg-admin-v1").substring(0,20).toCharArray(s.dashboardPassword, sizeof(s.dashboardPassword));
#endif
  s.shortTermBuzzerPattern = 1; // Continuous
  s.longTermBuzzerPattern = 2;  // Slow Pulse
  strncpy(s.buzzerIps[0], s.buzzerDeviceIp, sizeof(s.buzzerIps[0])-1);
  s.sessionStartEpoch = 0;
  s.lastAliveEpoch = 0;
  s.historyCount = 0;
  s.displaySkin = 0; // Classic Numeric — matches the original always-on layout
  strncpy(s.currentMode, "off", sizeof(s.currentMode)-1); // Fresh sensor remains disarmed until calibrated and armed.
  s.notifyOtherEnabled = true; // default on, everything notifies until the user turns it down
  s.nightStartHour = 22; // matches the old hardcoded NIGHT_START_HOUR (10 PM)
  s.nightEndHour = 7;    // matches the old hardcoded NIGHT_END_HOUR (7 AM)
  s.exitDelaySec = 30;   // standard 30s to leave before it actually starts watching
  s.entryDelaySec = 15;  // standard 15s grace on the way back in before the alarm actually sounds
  s.sensitivityProfile = 1; // Normal — matches the original fixed 2-reading confirm behavior
  s.checksum = checksumOf(s);
  return s;
}

void begin() {
  EEPROM.begin(EEPROM_SIZE);
  Serial.print(F("[STORAGE] EEPROM initialized, size: "));
  Serial.println(EEPROM_SIZE);
}

Settings load() {
  Settings s;
  EEPROM.get(EEPROM_START_ADDR, s);
  if (memcmp(s.magic, STORAGE_MAGIC, 4) == 0 && s.version == STORAGE_VERSION && s.checksum == checksumOf(s)) {
    return s;
  }
  // A nonblank invalid/unknown record must never be silently overwritten.
  bool blank = true;
  for (size_t i=0; i<880; ++i) if (EEPROM.read(i) != 0xff) { blank = false; break; }
  if (!blank) {
    Serial.println(F("[STORAGE] Unsupported or corrupt V16 record. Halted without config overwrite; recover using saved firmware/storage backup."));
    for (;;) { delay(1000); }
  }
  Settings d = defaults();
  for (size_t i=0; i<880; ++i) EEPROM.write(i, 0);
  if (!save(d)) Serial.println(F("[STORAGE] Factory defaults could not be persisted."));
  return d;
}

bool save(Settings &settings) {
  memcpy(settings.magic, STORAGE_MAGIC, 4);
  settings.version = STORAGE_VERSION;
  settings.checksum = checksumOf(settings);
  EEPROM.put(EEPROM_START_ADDR, settings);
  bool ok = EEPROM.commit();
  if (!ok) Serial.println(F("[STORAGE] ERROR: EEPROM.commit() failed."));
  return ok;
}

bool factoryReset() {
  Settings d = defaults();
  for (size_t i=0; i<880; ++i) EEPROM.write(i, 0);
  return save(d);
}

}
