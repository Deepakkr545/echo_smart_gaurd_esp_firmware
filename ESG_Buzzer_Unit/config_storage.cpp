#include "config_storage.h"
#include "esg_identity_protocol.h"
#include "storage_atomic.h"
#include <EEPROM.h>

BuzzerConfig cfg;

static_assert(sizeof(ConfigExtra) == 300, "ConfigExtra must fill the area it replaced");
static_assert(sizeof(BuzzerConfig) <= 700, "Stored settings format changed");
static const char Magic[] = "EBF1";
static constexpr size_t EepromSize = 1024, EepromRecord = 700;

static Esg18::AtomicRecord<BuzzerConfig, 0x45531908UL> record("/esg-config19.bin", "/esg-config19.tmp", "/esg-config19.bak");
static bool recoveryRequired = false, saveFailed = false;
static uint32_t lastRetryAt = 0;

bool configNeedsRecovery() { return recoveryRequired; }
bool configSaveFailed() { return saveFailed; }

static uint16_t checksumOf(const BuzzerConfig &c) {
  const uint8_t *bytes = reinterpret_cast<const uint8_t *>(&c);
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(BuzzerConfig, checksum); ++i) sum += bytes[i];
  return sum;
}
static bool valid() { return memcmp(cfg.magic, Magic, 4) == 0 && cfg.checksum == checksumOf(cfg); }

static void setDefaults() {
  memset(&cfg, 0, sizeof(cfg));
  strncpy(cfg.name, "ESG Buzzer", sizeof(cfg.name) - 1);
  snprintf(cfg.id, sizeof(cfg.id), "B%06lX", static_cast<unsigned long>(ESP.getChipId()));
  cfg.telegramEnabled = true;
  strncpy(cfg.currentMode, "home", sizeof(cfg.currentMode) - 1);
  // Nobody knows this login. Setup replaces it with the owner's.
  strncpy(cfg.dashUsername, "admin", sizeof(cfg.dashUsername) - 1);
  uint8_t random[10]; ESP.random(random, sizeof(random));
  EsgIdentity::toHex(random, sizeof(random)).toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
  cfg.extra.version = 1;
}
// Settings written before 1.4 used the extra area for a list that could hold
// other devices' logins in plain text. Clear it on first use.
static void upgrade() {
  if (cfg.extra.version != 1) {
    memset(&cfg.extra, 0, sizeof(cfg.extra));
    cfg.extra.version = 1;
    memcpy(cfg.extra.wifiSSID, cfg.legacyWifiSSID, sizeof(cfg.legacyWifiSSID));
    cfg.extra.claimed = cfg.legacyWifiSSID[0] != 0;
  }
  cfg.extra.wifiSSID[sizeof(cfg.extra.wifiSSID) - 1] = 0;
}

void loadConfig() {
  Esg18::ReadResult result = Esg18::ReadResult::Unavailable;
  for (uint8_t attempt = 0; attempt < 3 && result == Esg18::ReadResult::Unavailable; ++attempt) {
    if (attempt) delay(100);
    result = record.read(cfg);
  }
  if (result == Esg18::ReadResult::Valid && valid()) { upgrade(); return; }
  if (result != Esg18::ReadResult::Missing) {
    recoveryRequired = true;
    Serial.println(F("[CONFIG] Settings unreadable; waiting for the owner to set up again"));
    setDefaults();
    return;
  }
  // No record yet: a new unit, or the first start after an older firmware.
  EEPROM.begin(EepromSize);
  EEPROM.get(0, cfg);
  bool blank = true;
  for (size_t i = 0; i < EepromRecord && blank; ++i) blank = EEPROM.read(i) == 0xff;
  EEPROM.end();
  if (valid()) { upgrade(); saveConfig(); return; }
  setDefaults();
  if (!blank) {
    recoveryRequired = true;
    Serial.println(F("[CONFIG] Settings from an unsupported old version; set up the device again"));
    return;
  }
  saveConfig();
}

bool saveConfig() {
  if (recoveryRequired) return false;
  memcpy(cfg.magic, Magic, 4);
  memcpy(cfg.legacyWifiSSID, cfg.extra.wifiSSID, sizeof(cfg.legacyWifiSSID));
  cfg.legacyWifiSSID[sizeof(cfg.legacyWifiSSID) - 1] = 0;
  cfg.checksum = checksumOf(cfg);
  saveFailed = !record.commit(cfg);
  lastRetryAt = millis();
  if (saveFailed) Serial.println(F("[CONFIG] Save failed; will retry"));
  return !saveFailed;
}
bool saveRecoveredConfig() {
  const bool was = recoveryRequired;
  recoveryRequired = false;
  if (saveConfig()) return true;
  recoveryRequired = was;
  if (was) saveFailed = false; // keep the unreadable record until a real save works
  return false;
}
void serviceConfig() {
  if (saveFailed && !recoveryRequired && uint32_t(millis() - lastRetryAt) >= 30000UL) saveConfig();
}
