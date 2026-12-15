#include "config_storage.h"
#include "storage_atomic.h"
#include "esg_identity_protocol.h"
#include <EEPROM.h>
#include <ESP8266WiFi.h>
#include <memory>
#include <new>

BuzzerConfig cfg;

static String generateDeviceId() {
  char id[8];snprintf(id,sizeof(id),"B%06lX",(unsigned long)ESP.getChipId());return String(id);
}

// ---------------------------------------------------------------------
// Persisted config
// ---------------------------------------------------------------------

struct BuzzerConfigV6 {
  char magic[4];
  char name[24];
  char id[24];
  char wifiSSID[32];
  char wifiPassword[64];
  char dashUsername[20];
  char dashPassword[24];
  ManualSensorEntry manualSensors[MAX_MANUAL_SENSORS];
  bool buzzerPaused;
  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];
  uint32_t historyEnd[5];
  uint8_t historyCount;
  uint32_t wifiReconnectLog[5];
  uint8_t wifiReconnectCount;
  uint8_t displaySkin;
  char telegramBotToken[48];
  char telegramChatId[16];
  bool telegramEnabled;
  uint16_t checksum;
};

// BuzzerConfig exactly as it existed at BZ07 (before telegramChatId2/3
// were added) — identical to V6 plus currentMode.
struct BuzzerConfigV7 {
  char magic[4];
  char name[24];
  char id[24];
  char wifiSSID[32];
  char wifiPassword[64];
  char dashUsername[20];
  char dashPassword[24];
  ManualSensorEntry manualSensors[MAX_MANUAL_SENSORS];
  bool buzzerPaused;
  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];
  uint32_t historyEnd[5];
  uint8_t historyCount;
  uint32_t wifiReconnectLog[5];
  uint8_t wifiReconnectCount;
  uint8_t displaySkin;
  char telegramBotToken[48];
  char telegramChatId[16];
  bool telegramEnabled;
  char currentMode[16];
  uint16_t checksum;
};

// BuzzerConfig exactly as it existed at BZ05 (before Telegram fields) —
// kept so loadConfig() can migrate an existing device's settings
// forward instead of wiping them.
struct BuzzerConfigV5 {
  char magic[4];
  char name[24];
  char id[24];
  char wifiSSID[32];
  char wifiPassword[64];
  char dashUsername[20];
  char dashPassword[24];
  ManualSensorEntry manualSensors[MAX_MANUAL_SENSORS];
  bool buzzerPaused;
  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];
  uint32_t historyEnd[5];
  uint8_t historyCount;
  uint32_t wifiReconnectLog[5];
  uint8_t wifiReconnectCount;
  uint8_t displaySkin;
  uint16_t checksum;
};

// BuzzerConfig exactly as it existed at BZ04 (before displaySkin) — kept
// so loadConfig() can migrate an existing device's WiFi/name/manual-
// sensor settings forward instead of wiping them just because one new
// cosmetic field was added. Same technique the Sensor Unit's
// storage.cpp uses for its own version history.
struct BuzzerConfigV4 {
  char magic[4];
  char name[24];
  char id[24];
  char wifiSSID[32];
  char wifiPassword[64];
  char dashUsername[20];
  char dashPassword[24];
  ManualSensorEntry manualSensors[MAX_MANUAL_SENSORS];
  bool buzzerPaused;
  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];
  uint32_t historyEnd[5];
  uint8_t historyCount;
  uint32_t wifiReconnectLog[5];
  uint8_t wifiReconnectCount;
  uint16_t checksum;
};

static uint16_t computeConfigChecksum(const BuzzerConfig &c) {
  const uint8_t *b = (const uint8_t*)&c;
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(BuzzerConfig, checksum); i++) sum += b[i];
  return sum;
}
static uint16_t computeConfigChecksumV5(const BuzzerConfigV5 &c) {
  const uint8_t *b = (const uint8_t*)&c;
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(BuzzerConfigV5, checksum); i++) sum += b[i];
  return sum;
}
static uint16_t computeConfigChecksumV6(const BuzzerConfigV6 &c) {
  const uint8_t *b = (const uint8_t*)&c;
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(BuzzerConfigV6, checksum); i++) sum += b[i];
  return sum;
}
static uint16_t computeConfigChecksumV7(const BuzzerConfigV7 &c) {
  const uint8_t *b = (const uint8_t*)&c;
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(BuzzerConfigV7, checksum); i++) sum += b[i];
  return sum;
}
static uint16_t computeConfigChecksumV4(const BuzzerConfigV4 &c) {
  const uint8_t *b = (const uint8_t*)&c;
  uint16_t sum = 0;
  for (size_t i = 0; i < offsetof(BuzzerConfigV4, checksum); i++) sum += b[i];
  return sum;
}
static Esg06::Journal<BuzzerConfig,0x45530608UL> configJournal; // legacy recovery only
static Esg18::AtomicRecord<BuzzerConfig,0x45531908UL> configRecord("/esg-config19.bin","/esg-config19.tmp");
bool configRecoveryRequired=false;
bool configWritesBlocked=false;
bool saveConfig() {
  if(configRecoveryRequired || configWritesBlocked)return false;
  memcpy(cfg.magic,BUZZ_MAGIC,4);cfg.checksum=computeConfigChecksum(cfg);
  if(!configRecord.commit(cfg)){configWritesBlocked=true;Serial.println(F("[CONFIG] Atomic commit failed; persistence blocked"));return false;}
  return true;
}
void setFactoryConfig() {
  memset(&cfg, 0, sizeof(cfg));
  strncpy(cfg.name, "ESG Buzzer", sizeof(cfg.name) - 1);
  generateDeviceId().toCharArray(cfg.id, sizeof(cfg.id));
  cfg.displaySkin = 0;
  cfg.telegramEnabled = true;
  strncpy(cfg.currentMode, "home", sizeof(cfg.currentMode) - 1);
  strncpy(cfg.dashUsername, "admin", sizeof(cfg.dashUsername)-1);
  EsgIdentity::sign("esg-admin-v1").substring(0,20).toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
}
static bool readLegacyBuzzerV4(const char *tag) {
  std::unique_ptr<BuzzerConfigV4> record(new(std::nothrow) BuzzerConfigV4{});
  if(!record) return false;
  EEPROM.get(0,*record); const BuzzerConfigV4 &old=*record;
  if (!Esg06::legacyMagic(old.magic,tag) || old.checksum!=computeConfigChecksumV4(old)) return false;
  if (!(Esg06::legacyText(old.name) &&
      Esg06::legacyText(old.id) &&
      Esg06::legacyText(old.wifiSSID) &&
      Esg06::legacyText(old.wifiPassword) &&
      Esg06::legacyText(old.dashUsername) &&
      Esg06::legacyText(old.dashPassword) &&
      Esg06::legacyFlag(old.buzzerPaused))) return false;
  if ((old.dashUsername[0]==0)!=(old.dashPassword[0]==0)) return false;
  if (!old.name[0] || !old.id[0]) return false;
  for(const auto &m:old.manualSensors) if(!Esg06::legacyText(m.ip) || !Esg06::legacyText(m.username) || !Esg06::legacyText(m.password)) return false;
  setFactoryConfig();
  memcpy(cfg.name,old.name,sizeof(old.name));
  memcpy(cfg.id,old.id,sizeof(old.id));
  memcpy(cfg.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
  memcpy(cfg.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
  memcpy(cfg.manualSensors,old.manualSensors,sizeof(old.manualSensors));
  cfg.buzzerPaused=old.buzzerPaused;
  cfg.sessionStartEpoch=old.sessionStartEpoch;
  cfg.lastAliveEpoch=old.lastAliveEpoch;
  memcpy(cfg.historyStart,old.historyStart,sizeof(old.historyStart));
  memcpy(cfg.historyEnd,old.historyEnd,sizeof(old.historyEnd));
  cfg.historyCount=old.historyCount;
  memcpy(cfg.wifiReconnectLog,old.wifiReconnectLog,sizeof(old.wifiReconnectLog));
  cfg.wifiReconnectCount=old.wifiReconnectCount;
  if(old.dashUsername[0]) { memcpy(cfg.dashUsername,old.dashUsername,sizeof(old.dashUsername)); memcpy(cfg.dashPassword,old.dashPassword,sizeof(old.dashPassword)); }
  strncpy(cfg.currentMode,old.buzzerPaused?"off":"home",sizeof(cfg.currentMode)-1);
  return true;
}
static bool readLegacyBuzzerV5(const char *tag) {
  std::unique_ptr<BuzzerConfigV5> record(new(std::nothrow) BuzzerConfigV5{});
  if(!record) return false;
  EEPROM.get(0,*record); const BuzzerConfigV5 &old=*record;
  if (!Esg06::legacyMagic(old.magic,tag) || old.checksum!=computeConfigChecksumV5(old)) return false;
  if (!(Esg06::legacyText(old.name) &&
      Esg06::legacyText(old.id) &&
      Esg06::legacyText(old.wifiSSID) &&
      Esg06::legacyText(old.wifiPassword) &&
      Esg06::legacyText(old.dashUsername) &&
      Esg06::legacyText(old.dashPassword) &&
      Esg06::legacyFlag(old.buzzerPaused))) return false;
  if ((old.dashUsername[0]==0)!=(old.dashPassword[0]==0)) return false;
  if (!old.name[0] || !old.id[0]) return false;
  for(const auto &m:old.manualSensors) if(!Esg06::legacyText(m.ip) || !Esg06::legacyText(m.username) || !Esg06::legacyText(m.password)) return false;
  setFactoryConfig();
  memcpy(cfg.name,old.name,sizeof(old.name));
  memcpy(cfg.id,old.id,sizeof(old.id));
  memcpy(cfg.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
  memcpy(cfg.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
  memcpy(cfg.manualSensors,old.manualSensors,sizeof(old.manualSensors));
  cfg.buzzerPaused=old.buzzerPaused;
  cfg.sessionStartEpoch=old.sessionStartEpoch;
  cfg.lastAliveEpoch=old.lastAliveEpoch;
  memcpy(cfg.historyStart,old.historyStart,sizeof(old.historyStart));
  memcpy(cfg.historyEnd,old.historyEnd,sizeof(old.historyEnd));
  cfg.historyCount=old.historyCount;
  memcpy(cfg.wifiReconnectLog,old.wifiReconnectLog,sizeof(old.wifiReconnectLog));
  cfg.wifiReconnectCount=old.wifiReconnectCount;
  cfg.displaySkin=old.displaySkin;
  if(old.dashUsername[0]) { memcpy(cfg.dashUsername,old.dashUsername,sizeof(old.dashUsername)); memcpy(cfg.dashPassword,old.dashPassword,sizeof(old.dashPassword)); }
  strncpy(cfg.currentMode,old.buzzerPaused?"off":"home",sizeof(cfg.currentMode)-1);
  return true;
}
static bool readLegacyBuzzerV6(const char *tag) {
  std::unique_ptr<BuzzerConfigV6> record(new(std::nothrow) BuzzerConfigV6{});
  if(!record) return false;
  EEPROM.get(0,*record); const BuzzerConfigV6 &old=*record;
  if (!Esg06::legacyMagic(old.magic,tag) || old.checksum!=computeConfigChecksumV6(old)) return false;
  if (!(Esg06::legacyText(old.name) &&
      Esg06::legacyText(old.id) &&
      Esg06::legacyText(old.wifiSSID) &&
      Esg06::legacyText(old.wifiPassword) &&
      Esg06::legacyText(old.dashUsername) &&
      Esg06::legacyText(old.dashPassword) &&
      Esg06::legacyText(old.telegramBotToken) &&
      Esg06::legacyText(old.telegramChatId) &&
      Esg06::legacyFlag(old.buzzerPaused) &&
      Esg06::legacyFlag(old.telegramEnabled))) return false;
  if ((old.dashUsername[0]==0)!=(old.dashPassword[0]==0)) return false;
  if (!old.name[0] || !old.id[0]) return false;
  for(const auto &m:old.manualSensors) if(!Esg06::legacyText(m.ip) || !Esg06::legacyText(m.username) || !Esg06::legacyText(m.password)) return false;
  setFactoryConfig();
  memcpy(cfg.name,old.name,sizeof(old.name));
  memcpy(cfg.id,old.id,sizeof(old.id));
  memcpy(cfg.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
  memcpy(cfg.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
  memcpy(cfg.manualSensors,old.manualSensors,sizeof(old.manualSensors));
  cfg.buzzerPaused=old.buzzerPaused;
  cfg.sessionStartEpoch=old.sessionStartEpoch;
  cfg.lastAliveEpoch=old.lastAliveEpoch;
  memcpy(cfg.historyStart,old.historyStart,sizeof(old.historyStart));
  memcpy(cfg.historyEnd,old.historyEnd,sizeof(old.historyEnd));
  cfg.historyCount=old.historyCount;
  memcpy(cfg.wifiReconnectLog,old.wifiReconnectLog,sizeof(old.wifiReconnectLog));
  cfg.wifiReconnectCount=old.wifiReconnectCount;
  cfg.displaySkin=old.displaySkin;
  memcpy(cfg.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
  memcpy(cfg.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
  cfg.telegramEnabled=old.telegramEnabled;
  if(old.dashUsername[0]) { memcpy(cfg.dashUsername,old.dashUsername,sizeof(old.dashUsername)); memcpy(cfg.dashPassword,old.dashPassword,sizeof(old.dashPassword)); }
  strncpy(cfg.currentMode,old.buzzerPaused?"off":"home",sizeof(cfg.currentMode)-1);
  return true;
}
static bool readLegacyBuzzerV7(const char *tag) {
  std::unique_ptr<BuzzerConfigV7> record(new(std::nothrow) BuzzerConfigV7{});
  if(!record) return false;
  EEPROM.get(0,*record); const BuzzerConfigV7 &old=*record;
  if (!Esg06::legacyMagic(old.magic,tag) || old.checksum!=computeConfigChecksumV7(old)) return false;
  if (!(Esg06::legacyText(old.name) &&
      Esg06::legacyText(old.id) &&
      Esg06::legacyText(old.wifiSSID) &&
      Esg06::legacyText(old.wifiPassword) &&
      Esg06::legacyText(old.dashUsername) &&
      Esg06::legacyText(old.dashPassword) &&
      Esg06::legacyText(old.telegramBotToken) &&
      Esg06::legacyText(old.telegramChatId) &&
      Esg06::legacyText(old.currentMode) &&
      Esg06::legacyFlag(old.buzzerPaused) &&
      Esg06::legacyFlag(old.telegramEnabled))) return false;
  if ((old.dashUsername[0]==0)!=(old.dashPassword[0]==0)) return false;
  if (!old.name[0] || !old.id[0]) return false;
  for(const auto &m:old.manualSensors) if(!Esg06::legacyText(m.ip) || !Esg06::legacyText(m.username) || !Esg06::legacyText(m.password)) return false;
  if(!Esg06::legacyMode(old.currentMode)) return false;
  setFactoryConfig();
  memcpy(cfg.name,old.name,sizeof(old.name));
  memcpy(cfg.id,old.id,sizeof(old.id));
  memcpy(cfg.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
  memcpy(cfg.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
  memcpy(cfg.manualSensors,old.manualSensors,sizeof(old.manualSensors));
  cfg.buzzerPaused=old.buzzerPaused;
  cfg.sessionStartEpoch=old.sessionStartEpoch;
  cfg.lastAliveEpoch=old.lastAliveEpoch;
  memcpy(cfg.historyStart,old.historyStart,sizeof(old.historyStart));
  memcpy(cfg.historyEnd,old.historyEnd,sizeof(old.historyEnd));
  cfg.historyCount=old.historyCount;
  memcpy(cfg.wifiReconnectLog,old.wifiReconnectLog,sizeof(old.wifiReconnectLog));
  cfg.wifiReconnectCount=old.wifiReconnectCount;
  cfg.displaySkin=old.displaySkin;
  memcpy(cfg.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
  memcpy(cfg.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
  cfg.telegramEnabled=old.telegramEnabled;
  memcpy(cfg.currentMode,old.currentMode,sizeof(old.currentMode));
  if(old.dashUsername[0]) { memcpy(cfg.dashUsername,old.dashUsername,sizeof(old.dashUsername)); memcpy(cfg.dashPassword,old.dashPassword,sizeof(old.dashPassword)); }
  if((strcmp(cfg.currentMode,"off")==0)!=cfg.buzzerPaused) return false;
  return true;
}
static bool readLegacyBuzzerV8(const char *tag) {
  std::unique_ptr<BuzzerConfig> record(new(std::nothrow) BuzzerConfig{});
  if(!record) return false;
  EEPROM.get(0,*record); const BuzzerConfig &old=*record;
  if (!Esg06::legacyMagic(old.magic,tag) || old.checksum!=computeConfigChecksum(old)) return false;
  if (!(Esg06::legacyText(old.name) &&
      Esg06::legacyText(old.id) &&
      Esg06::legacyText(old.wifiSSID) &&
      Esg06::legacyText(old.wifiPassword) &&
      Esg06::legacyText(old.dashUsername) &&
      Esg06::legacyText(old.dashPassword) &&
      Esg06::legacyText(old.telegramBotToken) &&
      Esg06::legacyText(old.telegramChatId) &&
      Esg06::legacyText(old.currentMode) &&
      Esg06::legacyText(old.telegramChatId2) &&
      Esg06::legacyText(old.telegramChatId3) &&
      Esg06::legacyFlag(old.buzzerPaused) &&
      Esg06::legacyFlag(old.telegramEnabled))) return false;
  if ((old.dashUsername[0]==0)!=(old.dashPassword[0]==0)) return false;
  if (!old.name[0] || !old.id[0]) return false;
  for(const auto &m:old.manualSensors) if(!Esg06::legacyText(m.ip) || !Esg06::legacyText(m.username) || !Esg06::legacyText(m.password)) return false;
  if(!Esg06::legacyMode(old.currentMode)) return false;
  setFactoryConfig();
  memcpy(cfg.name,old.name,sizeof(old.name));
  memcpy(cfg.id,old.id,sizeof(old.id));
  memcpy(cfg.wifiSSID,old.wifiSSID,sizeof(old.wifiSSID));
  memcpy(cfg.wifiPassword,old.wifiPassword,sizeof(old.wifiPassword));
  memcpy(cfg.manualSensors,old.manualSensors,sizeof(old.manualSensors));
  cfg.buzzerPaused=old.buzzerPaused;
  cfg.sessionStartEpoch=old.sessionStartEpoch;
  cfg.lastAliveEpoch=old.lastAliveEpoch;
  memcpy(cfg.historyStart,old.historyStart,sizeof(old.historyStart));
  memcpy(cfg.historyEnd,old.historyEnd,sizeof(old.historyEnd));
  cfg.historyCount=old.historyCount;
  memcpy(cfg.wifiReconnectLog,old.wifiReconnectLog,sizeof(old.wifiReconnectLog));
  cfg.wifiReconnectCount=old.wifiReconnectCount;
  cfg.displaySkin=old.displaySkin;
  memcpy(cfg.telegramBotToken,old.telegramBotToken,sizeof(old.telegramBotToken));
  memcpy(cfg.telegramChatId,old.telegramChatId,sizeof(old.telegramChatId));
  cfg.telegramEnabled=old.telegramEnabled;
  memcpy(cfg.currentMode,old.currentMode,sizeof(old.currentMode));
  memcpy(cfg.telegramChatId2,old.telegramChatId2,sizeof(old.telegramChatId2));
  memcpy(cfg.telegramChatId3,old.telegramChatId3,sizeof(old.telegramChatId3));
  if(old.dashUsername[0]) { memcpy(cfg.dashUsername,old.dashUsername,sizeof(old.dashUsername)); memcpy(cfg.dashPassword,old.dashPassword,sizeof(old.dashPassword)); }
  if((strcmp(cfg.currentMode,"off")==0)!=cfg.buzzerPaused) return false;
  return true;
}
bool migratePhysicalBuzzer(uint8_t version,const char *tag) {
  if(!configRecoveryRequired || !tag || strlen(tag)!=4) return false;
  // The original historical tag is supplied by the technician from the old source.
  // Do not select a version based on the weak additive checksum or silently reset.
  for(size_t i=0;i<4;++i) if(tag[i]<'0' || (tag[i]>'9' && tag[i]<'A') || tag[i]>'Z') return false;
  // Never reinterpret a valid current EBF1 record as an older structure.
  BuzzerConfig current; EEPROM.get(0,current);
  if(Esg06::legacyMagic(current.magic,BUZZ_MAGIC) && current.checksum==computeConfigChecksum(current)) return false;
  bool ok=false;
  switch(version) {
    case 4: ok=readLegacyBuzzerV4(tag); break;
    case 5: ok=readLegacyBuzzerV5(tag); break;
    case 6: ok=readLegacyBuzzerV6(tag); break;
    case 7: ok=readLegacyBuzzerV7(tag); break;
    case 8: ok=strcmp(tag,"BZ08")==0 && readLegacyBuzzerV8(tag); break;
    default: return false;
  }
  if(!ok) return false;
  memcpy(cfg.magic,BUZZ_MAGIC,4); cfg.checksum=computeConfigChecksum(cfg);
  BuzzerConfig existing;
  if(configRecord.read(existing)!=Esg18::ReadResult::Missing)return false;
  return configRecord.commit(cfg);
}
void loadConfig() {
  static_assert(sizeof(BuzzerConfig)<=BUZZ_CONFIG_REGION,"Existing EBF1 config exceeds original region");
  const auto state=configRecord.read(cfg);
  if(state==Esg18::ReadResult::Valid && memcmp(cfg.magic,BUZZ_MAGIC,4)==0 && cfg.checksum==computeConfigChecksum(cfg))return;
  if(state!=Esg18::ReadResult::Missing){configRecoveryRequired=true;Serial.println(F("[CONFIG] Authoritative record inaccessible/invalid; no stale EEPROM fallback"));return;}
  EEPROM.get(0,cfg);
  if(memcmp(cfg.magic,BUZZ_MAGIC,4)==0 && cfg.checksum==computeConfigChecksum(cfg)){
    if(!configRecord.commit(cfg)){configWritesBlocked=true;Serial.println(F("[CONFIG] Migration failed; persistence blocked"));}return;
  }
  // Reuse global configuration storage during legacy recovery; never publish or write an invalid record.
  if(configJournal.recover(cfg) && memcmp(cfg.magic,BUZZ_MAGIC,4)==0 && cfg.checksum==computeConfigChecksum(cfg)){
    if(!configRecord.commit(cfg))configWritesBlocked=true;return;
  }
  bool blank=true;for(size_t i=0;i<BUZZ_CONFIG_REGION;++i)if(EEPROM.read(i)!=0xff){blank=false;break;}
  if(!blank){configRecoveryRequired=true;Serial.println(F("[CONFIG] Unknown legacy record; physical recovery required"));return;}
  setFactoryConfig();if(!saveConfig()){configRecoveryRequired=true;Serial.println(F("[CONFIG] Defaults not persisted"));}
}

