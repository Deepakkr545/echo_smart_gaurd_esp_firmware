#include "storage.h"
#include "config.h"
#include "esg_identity_protocol.h"
#include "storage_atomic.h"
#include <EEPROM.h>

static_assert(sizeof(SettingsExtra) == 220, "SettingsExtra must fill the area it replaced");
static_assert(sizeof(Settings) <= 880, "Stored settings format changed");

namespace Storage {
static const char Magic[] = "ESF1";
static constexpr uint8_t Version = 16;
static constexpr size_t EepromSize = 1024, EepromRecord = 880;

static Esg18::AtomicRecord<Settings, 0x45531916UL> record("/esg-config19.bin", "/esg-config19.tmp", "/esg-config19.bak");
static bool recoveryRequired = false, saveFailed = false;
static uint32_t lastRetryAt = 0;

bool needsRecovery() { return recoveryRequired; }
bool persistenceBlocked() { return recoveryRequired || saveFailed; }

static uint16_t checksumOf(const Settings &s) {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&s);
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(Settings, checksum); ++i) sum += bytes[i];
  return sum;
}
static bool valid(const Settings &s) {
  return memcmp(s.magic, Magic, 4) == 0 && s.version == Version && s.checksum == checksumOf(s);
}

static void defaultsInto(Settings &s) {
  memset(&s, 0, sizeof(s));
  s.alarmEnabled = true;
  s.alarmDurationSec = DEFAULT_SHORT_TERM_BUZZER_SEC;
  s.buzzerMasterEnabled = true;
  s.longTermBuzzerDurationSec = DEFAULT_LONG_TERM_BUZZER_SEC;
  s.sustainedThresholdSec = DEFAULT_SUSTAINED_THRESHOLD_SEC;
  strncpy(s.deviceName, DEFAULT_DEVICE_NAME, sizeof(s.deviceName) - 1);
  snprintf(s.deviceId, sizeof(s.deviceId), "S%06lX", static_cast<unsigned long>(ESP.getChipId()));
  // Nobody knows this login. Setup replaces it with the owner's.
  strncpy(s.dashboardUsername, "admin", sizeof(s.dashboardUsername) - 1);
  uint8_t random[10]; ESP.random(random, sizeof(random));
  EsgIdentity::toHex(random, sizeof(random)).toCharArray(s.dashboardPassword, sizeof(s.dashboardPassword));
  s.extra.version = 1;
  s.extra.telegramCommands = 1;
  s.shortTermBuzzerPattern = 1;
  s.longTermBuzzerPattern = 2;
  strncpy(s.currentMode, "off", sizeof(s.currentMode) - 1);
  s.notifyOtherEnabled = true;
  s.nightStartHour = 22;
  s.nightEndHour = 7;
  s.exitDelaySec = 30;
  s.entryDelaySec = 15;
  s.sensitivityProfile = 1;
}

// Settings written before 1.4 used the extra area for a list that could hold
// other devices' logins in plain text. Clear it on first use.
static void upgrade(Settings &s) {
  if (s.extra.version != 1) {
    memset(&s.extra, 0, sizeof(s.extra));
    s.extra.version = 1;
    memcpy(s.extra.wifiSSID, s.legacyWifiSSID, sizeof(s.legacyWifiSSID));
    s.extra.claimed = s.legacyWifiSSID[0] != 0;
    s.extra.telegramCommands = 1;
  }
  s.extra.wifiSSID[sizeof(s.extra.wifiSSID) - 1] = 0;
  // Forget links whose Buzzer is no longer stored.
  int kept = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; ++i) {
    const String entry(s.buzzerIps[i]);
    if (!entry.length() || (entry.startsWith("192.0.2.") && !EsgRuntime::peerByLabel(entry))) continue;
    if (kept != i) memcpy(s.buzzerIps[kept], s.buzzerIps[i], sizeof(s.buzzerIps[0]));
    ++kept;
  }
  for (; kept < MAX_BUZZER_UNITS; ++kept) memset(s.buzzerIps[kept], 0, sizeof(s.buzzerIps[0]));
}

void loadInto(Settings &s) {
  Esg18::ReadResult result = Esg18::ReadResult::Unavailable;
  for (uint8_t attempt = 0; attempt < 3 && result == Esg18::ReadResult::Unavailable; ++attempt) {
    if (attempt) delay(100);
    result = record.read(s);
  }
  if (result == Esg18::ReadResult::Valid && valid(s)) { upgrade(s); return; }
  if (result != Esg18::ReadResult::Missing) {
    recoveryRequired = true;
    Serial.println(F("[STORAGE] Settings unreadable; waiting for the owner to set up again"));
    defaultsInto(s);
    return;
  }
  // No record yet: a new unit, or the first start after an older firmware.
  EEPROM.begin(EepromSize);
  EEPROM.get(0, s);
  bool blank = true;
  for (size_t i = 0; i < EepromRecord && blank; ++i) blank = EEPROM.read(i) == 0xff;
  EEPROM.end();
  if (valid(s)) { upgrade(s); save(s); return; }
  defaultsInto(s);
  if (!blank) {
    recoveryRequired = true;
    Serial.println(F("[STORAGE] Settings from an unsupported old version; set up the device again"));
    return;
  }
  save(s);
}

bool save(Settings &s) {
  if (recoveryRequired) return false;
  memcpy(s.magic, Magic, 4);
  s.version = Version;
  memcpy(s.legacyWifiSSID, s.extra.wifiSSID, sizeof(s.legacyWifiSSID));
  s.legacyWifiSSID[sizeof(s.legacyWifiSSID) - 1] = 0;
  s.checksum = checksumOf(s);
  saveFailed = !record.commit(s);
  lastRetryAt = millis();
  if (saveFailed) Serial.println(F("[STORAGE] Save failed; will retry"));
  return !saveFailed;
}

bool saveRecovered(Settings &s) {
  const bool was = recoveryRequired;
  recoveryRequired = false;
  if (save(s)) return true;
  recoveryRequired = was;
  if (was) saveFailed = false; // keep the unreadable record until a real save works
  return false;
}

void service(Settings &s) {
  if (saveFailed && !recoveryRequired && uint32_t(millis() - lastRetryAt) >= 30000UL) save(s);
}
} // namespace Storage
