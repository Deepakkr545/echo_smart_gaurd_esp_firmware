/*
  storage.cpp — v5: added buzzerDeviceIp/deviceName/deviceId (dashboard-
  editable, persisted). Migrates from v1/v2/v3/v4 preserving everything
  — nothing is wiped on upgrade.
*/

#include "storage.h"
#include "esg_part06_journal.h"
#include "esg_part06_legacy.h"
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
static Esg06::Journal<Settings,0x45530616UL> journal;
static bool recoveryRequired=false;
static bool writesBlocked=false;
bool persistenceBlocked(){return recoveryRequired || writesBlocked;}
bool needsRecovery(){return recoveryRequired;}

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

static bool migrateKnown(uint8_t version,Settings &out,const char *legacyTag) {
  switch(version) {
    case 1: {
      SettingsV1 old; EEPROM.get(0,old);
      if (!Esg06::legacyMagic(old.magic,legacyTag) || old.version!=1 || old.checksum!=checksumOfV1(old)) return false;
      if (!Esg06::legacyText(old.wifiSSID) || !Esg06::legacyText(old.wifiPassword) ||
          !Esg06::legacyFlag(old.alarmEnabled) || !Esg06::legacyFlag(old.autoArm) || !Esg06::legacyFlag(old.nightMode)) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      // V1 did not persist armed state. Never guess an armed preference.
      out.armed=false;
      memset(out.telegramBotToken,0,sizeof(out.telegramBotToken));
      memset(out.telegramChatId,0,sizeof(out.telegramChatId));
      memset(out.buzzerDeviceIp,0,sizeof(out.buzzerDeviceIp));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.currentMode,out.nightMode?"home":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0;
      return true;
    }
    case 2: {
      SettingsV2 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=2 || old.checksum!=checksumOfV2(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      out=defaults();
      memset(out.telegramBotToken,0,sizeof(out.telegramBotToken));
      memset(out.telegramChatId,0,sizeof(out.telegramChatId));
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      memset(out.buzzerDeviceIp,0,sizeof(out.buzzerDeviceIp));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 3: {
      SettingsV3 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=3 || old.checksum!=checksumOfV3(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      memset(out.buzzerDeviceIp,0,sizeof(out.buzzerDeviceIp));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 4: {
      SettingsV4 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=4 || old.checksum!=checksumOfV4(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      memset(out.buzzerDeviceIp,0,sizeof(out.buzzerDeviceIp));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 5: {
      SettingsV5 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=5 || old.checksum!=checksumOfV5(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 6: {
      SettingsV6 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=6 || old.checksum!=checksumOfV6(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 7: {
      SettingsV7 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=7 || old.checksum!=checksumOfV7(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 8: {
      SettingsV8 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=8 || old.checksum!=checksumOfV8(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memset(out.buzzerIps,0,sizeof(out.buzzerIps));
      strncpy(out.buzzerIps[0],out.buzzerDeviceIp,sizeof(out.buzzerIps[0])-1);
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 9: {
      SettingsV9 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=9 || old.checksum!=checksumOfV9(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      for (const auto &ip:old.buzzerIps) if (!memchr(ip,0,sizeof(ip))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memcpy(out.buzzerIps,old.buzzerIps,sizeof(old.buzzerIps));
      out.sessionStartEpoch=old.sessionStartEpoch;
      out.lastAliveEpoch=old.lastAliveEpoch;
      memcpy(out.historyStart,old.historyStart,sizeof(old.historyStart));
      memcpy(out.historyEnd,old.historyEnd,sizeof(old.historyEnd));
      out.historyCount=old.historyCount;
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 10: {
      SettingsV10 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=10 || old.checksum!=checksumOfV10(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      for (const auto &ip:old.buzzerIps) if (!memchr(ip,0,sizeof(ip))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memcpy(out.buzzerIps,old.buzzerIps,sizeof(old.buzzerIps));
      out.sessionStartEpoch=old.sessionStartEpoch;
      out.lastAliveEpoch=old.lastAliveEpoch;
      memcpy(out.historyStart,old.historyStart,sizeof(old.historyStart));
      memcpy(out.historyEnd,old.historyEnd,sizeof(old.historyEnd));
      out.historyCount=old.historyCount;
      out.displaySkin=old.displaySkin;
      strncpy(out.currentMode,out.nightMode?"home":out.armed?"red_alert":"off",sizeof(out.currentMode)-1);
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 11: {
      SettingsV11 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=11 || old.checksum!=checksumOfV11(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      for (const auto &ip:old.buzzerIps) if (!memchr(ip,0,sizeof(ip))) return false;
      if (!memchr(old.currentMode,0,sizeof(old.currentMode))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memcpy(out.buzzerIps,old.buzzerIps,sizeof(old.buzzerIps));
      out.sessionStartEpoch=old.sessionStartEpoch;
      out.lastAliveEpoch=old.lastAliveEpoch;
      memcpy(out.historyStart,old.historyStart,sizeof(old.historyStart));
      memcpy(out.historyEnd,old.historyEnd,sizeof(old.historyEnd));
      out.historyCount=old.historyCount;
      out.displaySkin=old.displaySkin;
      memcpy(out.currentMode,old.currentMode,sizeof(old.currentMode));
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 12: {
      SettingsV12 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=12 || old.checksum!=checksumOfV12(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      for (const auto &ip:old.buzzerIps) if (!memchr(ip,0,sizeof(ip))) return false;
      if (!memchr(old.currentMode,0,sizeof(old.currentMode))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.notifyOtherEnabled)[0]>1) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memcpy(out.buzzerIps,old.buzzerIps,sizeof(old.buzzerIps));
      out.sessionStartEpoch=old.sessionStartEpoch;
      out.lastAliveEpoch=old.lastAliveEpoch;
      memcpy(out.historyStart,old.historyStart,sizeof(old.historyStart));
      memcpy(out.historyEnd,old.historyEnd,sizeof(old.historyEnd));
      out.historyCount=old.historyCount;
      out.displaySkin=old.displaySkin;
      memcpy(out.currentMode,old.currentMode,sizeof(old.currentMode));
      out.notifyOtherEnabled=old.notifyOtherEnabled;
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 13: {
      SettingsV13 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=13 || old.checksum!=checksumOfV13(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      for (const auto &ip:old.buzzerIps) if (!memchr(ip,0,sizeof(ip))) return false;
      if (!memchr(old.currentMode,0,sizeof(old.currentMode))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.notifyOtherEnabled)[0]>1) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memcpy(out.buzzerIps,old.buzzerIps,sizeof(old.buzzerIps));
      out.sessionStartEpoch=old.sessionStartEpoch;
      out.lastAliveEpoch=old.lastAliveEpoch;
      memcpy(out.historyStart,old.historyStart,sizeof(old.historyStart));
      memcpy(out.historyEnd,old.historyEnd,sizeof(old.historyEnd));
      out.historyCount=old.historyCount;
      out.displaySkin=old.displaySkin;
      memcpy(out.currentMode,old.currentMode,sizeof(old.currentMode));
      out.notifyOtherEnabled=old.notifyOtherEnabled;
      out.nightStartHour=old.nightStartHour;
      out.nightEndHour=old.nightEndHour;
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 14: {
      SettingsV14 old; EEPROM.get(0,old);
      if (memcmp(old.magic,legacyTag,4)!=0 || old.version!=14 || old.checksum!=checksumOfV14(old)) return false;
      if (!memchr(old.wifiSSID,0,sizeof(old.wifiSSID))) return false;
      if (!memchr(old.wifiPassword,0,sizeof(old.wifiPassword))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.alarmEnabled)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.autoArm)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.nightMode)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.armed)[0]>1) return false;
      if (reinterpret_cast<const uint8_t*>(&old.oledOn)[0]>1) return false;
      if (!memchr(old.telegramBotToken,0,sizeof(old.telegramBotToken))) return false;
      if (!memchr(old.telegramChatId,0,sizeof(old.telegramChatId))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.buzzerMasterEnabled)[0]>1) return false;
      if (!memchr(old.buzzerDeviceIp,0,sizeof(old.buzzerDeviceIp))) return false;
      if (!memchr(old.deviceName,0,sizeof(old.deviceName))) return false;
      if (!memchr(old.deviceId,0,sizeof(old.deviceId))) return false;
      if (!memchr(old.dashboardUsername,0,sizeof(old.dashboardUsername))) return false;
      if (!memchr(old.dashboardPassword,0,sizeof(old.dashboardPassword))) return false;
      if (!memchr(old.siblingDevices,0,sizeof(old.siblingDevices))) return false;
      for (const auto &ip:old.buzzerIps) if (!memchr(ip,0,sizeof(ip))) return false;
      if (!memchr(old.currentMode,0,sizeof(old.currentMode))) return false;
      if (reinterpret_cast<const uint8_t*>(&old.notifyOtherEnabled)[0]>1) return false;
      if (!memchr(old.telegramChatId2,0,sizeof(old.telegramChatId2))) return false;
      if (!memchr(old.telegramChatId3,0,sizeof(old.telegramChatId3))) return false;
      out=defaults();
      memcpy(out.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
      memcpy(out.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
      out.triggerDistanceCm=old.triggerDistanceCm;
      out.wallDistanceCm=old.wallDistanceCm;
      out.lastCalibrationEpoch=old.lastCalibrationEpoch;
      out.alarmEnabled=old.alarmEnabled;
      out.alarmDurationSec=old.alarmDurationSec;
      out.autoArm=old.autoArm;
      out.nightMode=old.nightMode;
      out.timezoneOffsetHours=old.timezoneOffsetHours;
      out.bootCount=old.bootCount;
      out.armed=old.armed;
      out.oledOn=old.oledOn;
      memcpy(out.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
      memcpy(out.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
      out.buzzerMasterEnabled=old.buzzerMasterEnabled;
      out.longTermBuzzerDurationSec=old.longTermBuzzerDurationSec;
      out.sustainedThresholdSec=old.sustainedThresholdSec;
      memcpy(out.buzzerDeviceIp,old.buzzerDeviceIp,sizeof(old.buzzerDeviceIp));
      memcpy(out.deviceName,old.deviceName,sizeof(old.deviceName));
      memcpy(out.deviceId,old.deviceId,sizeof(old.deviceId));
      memcpy(out.dashboardUsername,old.dashboardUsername,sizeof(old.dashboardUsername));
      memcpy(out.dashboardPassword,old.dashboardPassword,sizeof(old.dashboardPassword));
      memcpy(out.siblingDevices,old.siblingDevices,sizeof(old.siblingDevices));
      out.shortTermBuzzerPattern=old.shortTermBuzzerPattern;
      out.longTermBuzzerPattern=old.longTermBuzzerPattern;
      memcpy(out.buzzerIps,old.buzzerIps,sizeof(old.buzzerIps));
      out.sessionStartEpoch=old.sessionStartEpoch;
      out.lastAliveEpoch=old.lastAliveEpoch;
      memcpy(out.historyStart,old.historyStart,sizeof(old.historyStart));
      memcpy(out.historyEnd,old.historyEnd,sizeof(old.historyEnd));
      out.historyCount=old.historyCount;
      out.displaySkin=old.displaySkin;
      memcpy(out.currentMode,old.currentMode,sizeof(old.currentMode));
      out.notifyOtherEnabled=old.notifyOtherEnabled;
      out.nightStartHour=old.nightStartHour;
      out.nightEndHour=old.nightEndHour;
      memcpy(out.telegramChatId2,old.telegramChatId2,sizeof(old.telegramChatId2));
      memcpy(out.telegramChatId3,old.telegramChatId3,sizeof(old.telegramChatId3));
      out.entryDelaySec=0; out.exitDelaySec=0; out.sensitivityProfile=1;
      return true;
    }
    case 15: {
      Settings old; EEPROM.get(0,old);
      if (!Esg06::legacyMagic(old.magic,legacyTag) || old.version!=15 || old.checksum!=checksumOf(old)) return false;
      if (!(Esg06::legacyText(old.wifiSSID) &&
          Esg06::legacyText(old.wifiPassword) &&
          Esg06::legacyText(old.telegramBotToken) &&
          Esg06::legacyText(old.telegramChatId) &&
          Esg06::legacyText(old.buzzerDeviceIp) &&
          Esg06::legacyText(old.deviceName) &&
          Esg06::legacyText(old.deviceId) &&
          Esg06::legacyText(old.dashboardUsername) &&
          Esg06::legacyText(old.dashboardPassword) &&
          Esg06::legacyText(old.siblingDevices) &&
          Esg06::legacyText(old.buzzerIps) &&
          Esg06::legacyText(old.currentMode) &&
          Esg06::legacyText(old.telegramChatId2) &&
          Esg06::legacyText(old.telegramChatId3) &&
          Esg06::legacyFlag(old.alarmEnabled) &&
          Esg06::legacyFlag(old.autoArm) &&
          Esg06::legacyFlag(old.nightMode) &&
          Esg06::legacyFlag(old.armed) &&
          Esg06::legacyFlag(old.oledOn) &&
          Esg06::legacyFlag(old.buzzerMasterEnabled) &&
          Esg06::legacyFlag(old.notifyOtherEnabled))) return false;
      out=old; return true;
    }
    default:return false;
  }
}
static bool migratedSettingsValid(const Settings &v) {
  if (!(Esg06::legacyText(v.wifiSSID) &&
      Esg06::legacyText(v.wifiPassword) &&
      Esg06::legacyText(v.telegramBotToken) &&
      Esg06::legacyText(v.telegramChatId) &&
      Esg06::legacyText(v.buzzerDeviceIp) &&
      Esg06::legacyText(v.deviceName) &&
      Esg06::legacyText(v.deviceId) &&
      Esg06::legacyText(v.dashboardUsername) &&
      Esg06::legacyText(v.dashboardPassword) &&
      Esg06::legacyText(v.siblingDevices) &&
      Esg06::legacyText(v.buzzerIps) &&
      Esg06::legacyText(v.currentMode) &&
      Esg06::legacyText(v.telegramChatId2) &&
      Esg06::legacyText(v.telegramChatId3) &&
      Esg06::legacyFlag(v.alarmEnabled) &&
      Esg06::legacyFlag(v.autoArm) &&
      Esg06::legacyFlag(v.nightMode) &&
      Esg06::legacyFlag(v.armed) &&
      Esg06::legacyFlag(v.oledOn) &&
      Esg06::legacyFlag(v.buzzerMasterEnabled) &&
      Esg06::legacyFlag(v.notifyOtherEnabled))) return false;
  return Esg06::legacyDistance(v.triggerDistanceCm) && Esg06::legacyDistance(v.wallDistanceCm) &&
      v.nightStartHour<=23 && v.nightEndHour<=23 && v.sensitivityProfile<=2 &&
      v.entryDelaySec<=300 && v.exitDelaySec<=300 &&
      v.alarmDurationSec>=1 && v.alarmDurationSec<=120 &&
      v.longTermBuzzerDurationSec>=1 && v.longTermBuzzerDurationSec<=300 &&
      v.sustainedThresholdSec>=2 && v.sustainedThresholdSec<=600 &&
      v.shortTermBuzzerPattern>=1 && v.shortTermBuzzerPattern<=4 &&
      v.longTermBuzzerPattern>=1 && v.longTermBuzzerPattern<=4 && Esg06::legacyMode(v.currentMode);
}
static bool persistMigration(Settings &v) {
  if (!migratedSettingsValid(v)) return false;
  memcpy(v.magic,STORAGE_MAGIC,4); v.version=STORAGE_VERSION; v.checksum=checksumOf(v);
  // A migration must not erase the only copy. No formatting or raw sector guess.
  if (!journal.preserveVerified(v)) return false;
  EEPROM.put(EEPROM_START_ADDR,v);
  return EEPROM.commit();
}
bool migratePhysical(uint8_t version,const char *tag) {
  if(!recoveryRequired || version<1 || version>15 || !tag || strlen(tag)!=4) return false;
  // Both tags are documented in the retained source/schema. Require explicit USB selection.
  if(strcmp(tag,"ESF1")!=0 && strcmp(tag,"SSS1")!=0) return false;
  Settings v;
  if (!migrateKnown(version,v,tag)) return false;
  return persistMigration(v);
}
void begin() {
  EEPROM.begin(EEPROM_SIZE);
  Serial.print(F("[STORAGE] EEPROM initialized, size: "));
  Serial.println(EEPROM_SIZE);
}

Settings load() {
  Settings s;
  EEPROM.get(EEPROM_START_ADDR, s);
  const bool currentMagic=memcmp(s.magic,STORAGE_MAGIC,4)==0;
  if (currentMagic && s.version==STORAGE_VERSION && s.checksum==checksumOf(s)) {
    // Establish/refresh backup before rapid-boot writes. Never erase if backup fails.
    if (!journal.preserve(s)) { writesBlocked=true; Serial.println(F("[STORAGE] Backup unavailable; current valid configuration retained, persistence blocked")); }
    return s;
  }
  Settings backup;
  if (journal.recover(backup) && memcmp(backup.magic,STORAGE_MAGIC,4)==0 &&
      backup.version==STORAGE_VERSION && backup.checksum==checksumOf(backup)) {
    if (save(backup)) { Serial.println(F("[STORAGE] Valid journal backup restored")); return backup; }
    recoveryRequired=true; return defaults();
  }
  // Unknown legacy media and version changes require deliberate physical selection.
  // Do not auto-guess the old layout or persist defaults over a nonblank record.
  // A nonblank invalid/unknown record must never be silently overwritten.
  bool blank = true;
  for (size_t i=0; i<880; ++i) if (EEPROM.read(i) != 0xff) { blank = false; break; }
  if (!blank) {
    Serial.println(F("[STORAGE] Unsupported or corrupt record; read-only recovery mode, no overwrite"));
    recoveryRequired=true; return defaults();
  }
  Settings d = defaults();
  for (size_t i=0; i<880; ++i) EEPROM.write(i, 0);
  if (!save(d)) { recoveryRequired=true; Serial.println(F("[STORAGE] Factory defaults could not be persisted.")); }
  return d;
}

bool save(Settings &settings) {
  memcpy(settings.magic, STORAGE_MAGIC, 4);
  settings.version = STORAGE_VERSION;
  settings.checksum = checksumOf(settings);
  if (persistenceBlocked()) return false;
  if (!journal.preserve(settings)) {writesBlocked=true; return false;}
  EEPROM.put(EEPROM_START_ADDR, settings);
  bool ok = EEPROM.commit();
  if (!ok) { writesBlocked=true; Serial.println(F("[STORAGE] ERROR: EEPROM.commit() failed; persistence blocked.")); }
  return ok;
}

bool factoryReset() {
  Settings d = defaults();
  memcpy(d.magic, STORAGE_MAGIC, 4); d.version=STORAGE_VERSION; d.checksum=checksumOf(d);
  if(persistenceBlocked() || !journal.replaceAll(d)) return false;
  for(size_t i=0;i<880;++i) EEPROM.write(i,0);
  return save(d);
}

}
