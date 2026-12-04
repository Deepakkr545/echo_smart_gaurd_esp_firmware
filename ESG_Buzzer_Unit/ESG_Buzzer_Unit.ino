#include "esg_connectivity.h"
#include "esg_identity_store.h"
#include "esg_alarm_policy.h"
#include "esg_live_config_guard.h"
#include "esg_part06_journal.h"
#include "esg_atomic_record.h"
#include "esg_storage_policy.h"
#include "esg_part06_web_policy.h"
#include "esg_part12_buzzer_clock.h"
/*
  =====================================================================
  BuzzerUnit.ino — Second ESP8266 (Portable Buzzer Receiver)
  =====================================================================
  NOTE ON THIS UPDATE: config struct changed again (magic bumped to
  "BZ04") to add pause/uptime-history/wifi-history fields. ONE-TIME
  reset of name/ID/WiFi/manual-sensors/login — re-enter via setup page
  / dashboard once after this update.

  Wiring: same as before (see earlier revisions) —
    OLED SDA->D2 SCL->D1, Button D6->GND w/ 10K pull-up to 3V3,
    Buzzer 12V+ -> buzzer+ ; buzzer- -> MOSFET Drain (D5 gate via 220R).

  First-time WiFi setup: AP "BuzzerSetup"/"12345678" if no saved WiFi.

  Sensor ESPs connect via AUTO (/announce + /trigger,/pulse carry
  sensorName/sensorId) or MANUAL (dashboard "Add Sensor" — pulls that
  sensor's /status). Combined total capped at MAX_SENSORS (5).

  Dashboard login optional (empty = no login). RESETLOGIN via Serial
  clears it if forgotten. Master fallback: admin / adminpass.
  =====================================================================
*/

#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#include "esg_setup_code.h"
#include "esg_family_access.h"
#include "esg_part13_direct.h"
#include "esg_part14_auto.h"
#include <WiFiClientSecure.h> // Telegram integration (added BZ06)
#include "telegram_trust_anchor.h"
#include "esg_part01_notify.h"
#include <math.h> // sin/cos/fmod — used by the Radar Sweep, Sonar Pulse, and Analog Gauge skins
#include <EEPROM.h>
#if !1 || !1 || !1
#error "ESG production Buzzer requires local TLS, identity and peer material; no HTTP fallback"
#endif
#include <time.h>
#if 1
#include "esg_peer_protocol.h"
#endif

// Forward declarations — Arduino's automatic prototype generator
// hoists function prototypes (like computeConfigChecksum() below,
// which takes "const BuzzerConfig &") to the very top of the sketch,
// before any of these structs are actually defined further down. That
// auto-generated prototype only needs the TYPE NAME to exist at that
// point (a reference parameter doesn't need the complete type until
// the function body is compiled), so these forward declarations are
// enough to satisfy it without moving the real struct definitions.
#if 1 && 1
#include "esg_identity_protocol.h"
#endif
#if 1
#include <WiFiUdp.h>
#endif
struct BuzzerConfig;
struct BuzzerConfigV4;
struct BuzzerConfigV5;
struct BuzzerConfigV6;
struct BuzzerConfigV7;

// Generates a short, genuinely-unique-per-device ID (4 letters + 4
// digits, e.g. "QXNK4821") from the ESP8266's own hardware chip ID —
// mirrors the Sensor Unit's generateDeviceId(), same reasoning: every
// physical chip has a different chip ID, so this is stable across
// reboots but unique across units, no true RNG needed.
static String generateDeviceId() {
  char id[8];snprintf(id,sizeof(id),"B%06lX",(unsigned long)ESP.getChipId());return String(id);
}

// ---------------------------------------------------------------------
// Persisted config
// ---------------------------------------------------------------------
#define BUZZ_EEPROM_SIZE 1024
#define BUZZ_CONFIG_REGION 700
#define BUZZ_MAGIC "EBF1"
#include "esg_part06_serial.h"
#define ESG_BUILD_ID "ESG-RUNTIME-BUZZER"
#define FIRMWARE_VERSION "1.3.0" // Buzzer Unit firmware version — exposed in /info for the app's OTA update-check
#define MAX_MANUAL_SENSORS 5
#define BUZZ_NTP_GMT_OFFSET_SEC 19800 // IST +5:30, same as main sensor ESP

// Forward declaration — defined later (near connectWifi()), but called
// from checkButton() and checkSerialCommands() which appear earlier in
// this file. Arduino's automatic prototype generation didn't pick this
// one up on its own, so it's declared explicitly here.
void forceApMode();

struct ManualSensorEntry {
  char ip[16];
  char username[20];
  char password[24];
};

struct BuzzerConfig {
  char magic[4];
  char name[24];
  char id[24];
  char wifiSSID[32];
  char wifiPassword[64];
  char dashUsername[20]; // empty = no login required (default)
  char dashPassword[24];
  ManualSensorEntry manualSensors[MAX_MANUAL_SENSORS];
  bool buzzerPaused;         // persisted mute — survives reboot
  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];  // uptime session history (ring buffer)
  uint32_t historyEnd[5];
  uint8_t historyCount;
  uint32_t wifiReconnectLog[5]; // WiFi connect/reconnect event timestamps
  uint8_t wifiReconnectCount;
  uint8_t displaySkin;       // Idle-screen skin (added BZ05) — see DISPLAY_SKIN_COUNT/skin drawing functions below
  char telegramBotToken[48]; // added BZ06 — Buzzer Unit's own Telegram integration
  char telegramChatId[16];
  bool telegramEnabled;       // master mute for THIS device's Telegram alerts (independent of buzzerPaused)
  char currentMode[16];       // added BZ07 — "off"|"home"|"red_alert"|"test", set by the app's /setmode call. Same single-source-of-truth purpose as the Sensor Unit's currentMode field.
  // --- Extra Telegram recipients (added BZ08) --- telegramChatId
  // (above) is always recipient #1; these two are optional additional
  // phones/chats, empty string = not set. Mirrors the Sensor Unit's
  // telegramChatId2/3 exactly.
  char telegramChatId2[16];
  char telegramChatId3[16];
  uint16_t checksum;
};
BuzzerConfig cfg;

// BuzzerConfig exactly as it existed at BZ06 (before currentMode) —
// kept so loadConfig() can migrate an existing device's settings
// forward instead of wiping them.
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
static bool configRecoveryRequired=false;
static bool configWritesBlocked=false;
bool saveConfig() {
  if(configRecoveryRequired || configWritesBlocked)return false;
  memcpy(cfg.magic,BUZZ_MAGIC,4);cfg.checksum=computeConfigChecksum(cfg);
  if(!configRecord.commit(cfg)){configWritesBlocked=true;Serial.println(F("[CONFIG] Atomic commit failed; persistence blocked"));return false;}
  return true;
}
static void setFactoryConfig() {
  memset(&cfg, 0, sizeof(cfg));
  strncpy(cfg.name, "ESG Buzzer", sizeof(cfg.name) - 1);
  generateDeviceId().toCharArray(cfg.id, sizeof(cfg.id));
  cfg.displaySkin = 0;
  cfg.telegramEnabled = true;
  strncpy(cfg.currentMode, "home", sizeof(cfg.currentMode) - 1);
#if 1 && 1
  strncpy(cfg.dashUsername, "admin", sizeof(cfg.dashUsername)-1);
  EsgIdentity::sign("esg-admin-v1").substring(0,20).toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
#endif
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
static bool migratePhysicalBuzzer(uint8_t version,const char *tag) {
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

// ---------------------------------------------------------------------
// Pins
// ---------------------------------------------------------------------
#define PIN_BUZZER      D5
#define PIN_BUTTON      D6


#define AP_SSID     "ESG-Buzzer"
#define AP_PASSWORD "12345678"
#define ESTOP_DURATION_MS (5UL * 60UL * 1000UL) // 5 minutes
#define ALIVE_SAVE_INTERVAL_MS (21600000UL)      // 6 hours



#if 1
#include "esg_identity_protocol.h"
#endif
#if 1
#include <ESP8266WebServerSecure.h>
#include <WiFiUdp.h>
#include "esg_identity_store.h"
static BearSSL::ESP8266WebServerSecure server(443);
// Four bounded session slots (100 bytes each); reduce app/peer session eviction.
static BearSSL::ServerSessions esgLanTlsSessions(4);
static void esgLanHint(bool ap) {
  static unsigned long lastSent = 0;
  if (ap || WiFi.status() != WL_CONNECTED || millis() - lastSent < 3000UL ||
      ESP.getFreeHeap() < 14000UL) return;
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask == 0xffffffffUL) return;
  lastSent = millis();
  const IPAddress broadcast(addr | ~netmask);
  WiFiUDP udp;
  static const char hint[] = "ESG-LAN-HINT";
  if (udp.beginPacket(broadcast, 42174)) {
    udp.write(reinterpret_cast<const uint8_t*>(hint), sizeof(hint) - 1);
    udp.endPacket();
  }
  udp.stop();
}
#else
ESP8266WebServer server(80);
#endif
bool apMode = false;
static bool esg13DirectReady=false;
static Esg14Policy::Loss esg14RouterLoss;
static uint32_t esg14ApAttempt=0,esg14LeaseAt=0;
static bool esg14LeaseSeen=false;

bool buzzerEStopActive = false;
unsigned long buzzerEStopStartMillis = 0;

bool sessionMarked = false;
unsigned long lastAliveSaveMillis = 0;
unsigned long lastNtpWarnMillis = 0;

// ---------------------------------------------------------------------
// Buzzer pattern engine (non-blocking)
// ---------------------------------------------------------------------
#define MAX_PATTERN_STEPS 4
struct PatternDef {
  int stepCount;
  unsigned long steps[MAX_PATTERN_STEPS];
};
PatternDef PATTERNS[] = {
  /* unused */ {2, {0, 0, 0, 0}},
  /* 1: Continuous       */ {2, {3600000UL, 0, 0, 0}},
  /* 2: Slow Pulse        */ {2, {600, 600, 0, 0}},
  /* 3: Fast Pulse         */ {2, {120, 120, 0, 0}},
  /* 4: Double-Beep Burst  */ {4, {150, 150, 150, 600}},
};
#define PATTERN_COUNT 4

bool buzzActive = false;
unsigned long buzzStartMillis = 0;
unsigned long buzzDurationMs = 0;
int currentPattern = 1;
int currentStep = 0;
unsigned long stepStartMillis = 0;
bool buzzerPinState = false;
unsigned long lastBuzzMillis = 0;
static uint32_t esgAlarmSequence = 0;
static const char *esgAlarmEventKind = "unknown";

bool buzzWasRealTrigger = false; // true only for handleTrigger()/handlePulse() (real sensor relays) — never for handleTest(), so dashboard test beeps don't spam Telegram

// ---------------------------------------------------------------------
// Telegram integration (added BZ06) — deliberately minimal compared to
// the Sensor Unit's notify.cpp: no incoming-command polling (no /status
// command here), just outbound alerts for the handful of events that
// are genuinely useful to know about from the Buzzer Unit specifically:
// it started/stopped sounding a REAL alert, and it was paused/resumed
// from its own dashboard. Test beeps, WiFi reconnects, and e-stop
// toggles are deliberately NOT sent — kept quiet on purpose, matching
// the app-wide "declutter notifications" pass this was added alongside.
// ---------------------------------------------------------------------
bool isTelegramConfigured() {
  return strlen(cfg.telegramBotToken) > 0;
}

bool buzzerTestModeActive = false; // RAM-only — see Sensor Unit's notify.cpp for why this exists

static EsgP01Notify::Queue esgNotifyQueue;
static uint32_t esgNotifyExpired=0;
void sendTelegramMessage(const String &text) {
  if (!isTelegramConfigured() || !cfg.telegramEnabled) return;

  String fullText = text;
  if (buzzerTestModeActive) fullText = "🧪 TEST MODE\n\n" + fullText;
  fullText += "\n\n🔊 Device name: " + String(cfg.name) + ", ID: " + String(cfg.id);

  if (!esgNotifyQueue.push(fullText,buzzActive,cfg.telegramBotToken,cfg.telegramChatId,cfg.telegramChatId2,cfg.telegramChatId3))
    Serial.println("[TELEGRAM] Queue full or low heap; message not queued");
}

#define MAX_CALLERS 5
struct CallerEntry { String ip, name, id; long epoch; };
CallerEntry recentCallers[MAX_CALLERS];
int callerIdx = 0;

void logCaller(const String &ip, const String &name, const String &id) {
  time_t t = time(nullptr);
  long epoch = (t > 100000) ? (long)t : -1;
  recentCallers[callerIdx % MAX_CALLERS] = {ip, name, id, epoch};
  callerIdx++;
}

// ---------------------------------------------------------------------
// Auto-tracked sensors (pushed via /announce, /trigger, /pulse)
// ---------------------------------------------------------------------
#define MAX_SENSORS 5
struct SensorSlot {
  String ip, name, id;
  int shortPattern, shortSec, longPattern, longSec, thresholdSec;
  unsigned long lastAnnounceMillis;
  unsigned long lastTriggerMillis;
};
SensorSlot sensors[MAX_SENSORS];
int lastTriggerSensorIdx = -1;

int findOrCreateSensorSlot(const String &ip) {
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip == ip) return i;
  }
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip.length() == 0) { sensors[i].ip = ip; return i; }
  }
  int oldest = 0;
  for (int i = 1; i < MAX_SENSORS; i++) {
    if (sensors[i].lastAnnounceMillis < sensors[oldest].lastAnnounceMillis) oldest = i;
  }
  sensors[oldest] = SensorSlot();
  sensors[oldest].ip = ip;
  return oldest;
}

#define SENSOR_TIMEOUT_MS 90000UL
void pruneStaleSensors() {
  unsigned long now = millis();
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip.length() == 0) continue;
    unsigned long lastSeen = max(sensors[i].lastAnnounceMillis, sensors[i].lastTriggerMillis);
    if (lastSeen > 0 && now - lastSeen > SENSOR_TIMEOUT_MS) {
      sensors[i] = SensorSlot();
      if (lastTriggerSensorIdx == i) lastTriggerSensorIdx = -1;
    }
  }
}

int countConnectedSensors() {
  int n = 0;
  for (int i = 0; i < MAX_SENSORS; i++) if (sensors[i].ip.length() > 0) n++;
  return n;
}

// ---------------------------------------------------------------------
// OLED / display state
// ---------------------------------------------------------------------
bool lastButtonState = HIGH;
unsigned long lastButtonChangeMillis = 0;
const unsigned long DEBOUNCE_MS = 250;

bool buttonLongPressTriggered = false;
unsigned long buttonPressStartMillis = 0;
#define LONG_PRESS_MS 5000UL

void checkButton() {
  bool state = digitalRead(PIN_BUTTON);

  // Just pressed (HIGH->LOW edge, debounced)
  if (state != lastButtonState && (millis() - lastButtonChangeMillis) > DEBOUNCE_MS) {
    lastButtonChangeMillis = millis();
    lastButtonState = state;

    if (state == LOW) {
      buttonPressStartMillis = millis();
      buttonLongPressTriggered = false;
    }
  }

  // While still held down, watch for the long-press threshold.
  if (state == LOW && !buttonLongPressTriggered &&
      (millis() - buttonPressStartMillis) >= LONG_PRESS_MS) {
    buttonLongPressTriggered = true;
    Serial.println("[MAIN] Button held 5s — switching to setup (Access Point) mode.");
    forceApMode();
  }
}

// ---------------------------------------------------------------------
// Buzzer state machine — call every loop(). Pause/E-Stop silence the
// PHYSICAL pin only; pattern/timer bookkeeping continues so behavior
// resumes correctly once un-paused.
// ---------------------------------------------------------------------
void updateBuzzer() {
  if (!buzzActive) { Esg12Buzzer::stop(); return; }
  // A hardware timer owns the actual GPIO and absolute deadline, even while
  // synchronous networking is in progress. Main loop only reconciles state.
  if (!Esg12Buzzer::running() || millis()-buzzStartMillis>=buzzDurationMs) {
    Esg12Buzzer::stop(); buzzActive=false;
    if (buzzWasRealTrigger) {
      sendTelegramMessage("✅ Buzzer Alert Ended"); buzzWasRealTrigger=false;
    }
    return;
  }
  Esg12Buzzer::mute(cfg.buzzerPaused || buzzerEStopActive);
}

void checkEstopAutoResume() {
  if (buzzerEStopActive && millis() - buzzerEStopStartMillis >= ESTOP_DURATION_MS) {
    buzzerEStopActive = false;
    Esg12Buzzer::mute(cfg.buzzerPaused);
    Serial.println("[MAIN] Emergency Stop auto-resumed after 5 minutes.");
  }
}

// ---------------------------------------------------------------------
// Auth (optional — empty username = no login required)
// ---------------------------------------------------------------------
static bool esg14AdminAllowed() {
  if(!Esg14::stationRequest(server.client().localIP())){server.send(403,"text/plain","Private peer link only");return false;}
  return true;
}
bool checkAuth() {
  if(!esg14AdminAllowed())return false;
  if(Esg13Direct::enabled()){server.send(403,"text/plain","Direct bench: peer authentication only");return false;}
  const bool readOnly=server.method()==HTTP_GET && (server.uri()=="/" || server.uri()=="/info" || server.uri()=="/skins");
  if (!readOnly && !Esg06::mutationAllowed(server,server.client().localIP().toString())) {
    server.send(403,"text/plain","Cross-origin request blocked"); return false;
  }
  if (!strlen(cfg.dashUsername) || !strlen(cfg.dashPassword)) {
    server.send(403, "text/plain", "Configure the device in the ESG app");
    return false;
  }
  if (!(apMode) && !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::allowed(server.uri()) && EsgFamily::homeLan(server) && server.authenticate("esg-family", EsgFamily::token())) return true;
  if (server.authenticate(cfg.dashUsername, cfg.dashPassword)) return true;
  server.requestAuthentication();
  return false;
}

// ---------------------------------------------------------------------
// HTTP handlers — buzzer control (no auth — sensor ESPs call these freely)
// ---------------------------------------------------------------------
unsigned long getDurationArg(unsigned long defaultMs) {
  if (server.hasArg("duration")) {
    long v = server.arg("duration").toInt();
    if (v > 0 && v <= 300000L) return (unsigned long)v;
  }
  return defaultMs;
}

int getPatternArg(int defaultPattern) {
  if (server.hasArg("pattern")) {
    int p = server.arg("pattern").toInt();
    if (p >= 1 && p <= PATTERN_COUNT) return p;
  }
  return defaultPattern;
}

void startPattern(int patternId, unsigned long durationMs) {
  currentPattern = patternId;
  buzzDurationMs = durationMs;
  buzzActive = true;
  buzzStartMillis = millis();
  lastBuzzMillis = millis();
  currentStep = 0;
  stepStartMillis = millis();
  buzzerPinState = false;
  // The ISR owns pattern edges and cutoff from the instant of acceptance.
  Esg12Buzzer::start(patternId,durationMs,cfg.buzzerPaused || buzzerEStopActive);
}

void recordTriggerSource() {
  String ip = server.client().remoteIP().toString();
  int idx = findOrCreateSensorSlot(ip);
  if (server.hasArg("sensorName")) sensors[idx].name = server.arg("sensorName").substring(0, 48);
  if (server.hasArg("sensorId")) sensors[idx].id = server.arg("sensorId").substring(0, 32);
  sensors[idx].lastTriggerMillis = millis();
  lastTriggerSensorIdx = idx;
  logCaller(ip, sensors[idx].name, sensors[idx].id);
}

#if 1
struct EsgChallengeSlot { String nonce; IPAddress source; uint32_t issued=0; int key=-1; };
static EsgChallengeSlot esgChallengeSlots[5];
static String esgAck;

static void esgPeerChallenge() {
  using namespace EsgPeer;
  String client = server.arg("client");
  const int key=(server.args()==2 && isHex(client,32)) ? matchingKey("challenge:"+client,server.arg("proof")) : -1;
  if (key<0) {
    server.send(403, "text/plain", "Peer authentication required"); return;
  }
  const uint32_t now=millis();
  const IPAddress source=server.client().remoteIP();
  EsgChallengeSlot *slot=nullptr;
  for (auto &entry:esgChallengeSlots) {
    if (entry.nonce.length() && uint32_t(now-entry.issued)<=8000UL) {
      if (entry.source==source) { server.send(409,"text/plain","Peer challenge already active"); return; }
    } else if (!slot) slot=&entry;
  }
  if (!slot) { server.send(429,"text/plain","Peer challenge capacity reached"); return; }
  slot->nonce=nonce(); slot->issued=now; slot->source=source; slot->key=key;
  if (!isHex(slot->nonce,32)) { slot->nonce=""; server.send(503,"text/plain","Nonce unavailable"); return; }
  String proof=macFor(slot->key,"server:"+client+":"+slot->nonce);
  if (!isHex(proof,64)) { slot->nonce=""; server.send(503,"text/plain","Authentication unavailable"); return; }
  server.send(200,"text/plain",slot->nonce+"|"+proof);
}
#endif

static bool esgPeerAllowed(bool permitAdminTest = false) {
#if 1
  using namespace EsgPeer;
  esgAck = "";
  String n = server.header("X-ESG-Nonce");
  String supplied = server.header("X-ESG-Mac");
  if (permitAdminTest && !n.length() && !supplied.length()) {
    if (!Esg06::browserRequestAllowed(server,server.client().localIP().toString())) {
      server.send(403,"text/plain","Cross-origin request blocked"); return false;
    }
    return checkAuth();
  }
  EsgChallengeSlot *slot=nullptr;
  for (auto &entry:esgChallengeSlots) {
    if (entry.source==server.client().remoteIP() && entry.nonce.length()==32 &&
        uint32_t(millis()-entry.issued)<=8000UL && equal(n,entry.nonce,32)) { slot=&entry; break; }
  }
  if (server.args() > 10 || !slot) {
    server.send(403, "text/plain", "Peer challenge expired or missing"); return false;
  }
  String request = field(server.uri());
  for (int i = 0; i < server.args(); ++i) request += field(server.argName(i)) + field(server.arg(i));
  if (request.length() > 768 || !equal(supplied, macFor(slot->key,"request:" + n + ":" + request), 64)) {
    server.send(403, "text/plain", "Peer command authentication failed"); return false;
  }
  slot->nonce = "";  // consume before performing any side effect
  esgAck = macFor(slot->key,"ack:" + n + ":" + request + ":200");
  if (!isHex(esgAck, 64)) { server.send(503, "text/plain", "Authentication unavailable"); return false; }
#else
  // A fresh candidate without peer provisioning must not accept anonymous alarm commands.
  if (permitAdminTest) return checkAuth();
  server.send(503, "text/plain", "Peer provisioning required");
  return false;
#endif
  return true;
}

static void esgPeerOk() {
#if 1
  if (esgAck.length() == 64) server.sendHeader("X-ESG-Ack", esgAck);
  esgAck = "";
#endif
  server.send(200, "text/plain", "OK");
}

static void classifyRelayEvent() {
  String kind = server.arg("event");
  if (kind == "test") esgAlarmEventKind = "test";
  else if (kind == "panic") esgAlarmEventKind = "panic";
  else if (kind == "intrusion") esgAlarmEventKind = "intrusion";
  else esgAlarmEventKind = "unknown";
}

void handleTrigger() {
  if (!esgPeerAllowed()) return;
  if (server.arg("event") == "test" && buzzActive && buzzWasRealTrigger) { server.send(409, "text/plain", "Alarm already active"); return; }
  if (cfg.buzzerPaused || buzzerEStopActive) {
    server.send(409, "text/plain", "Buzzer paused or emergency stop active");
    return;
  }

  recordTriggerSource();
  unsigned long dur = getDurationArg(5000);
  int pattern = getPatternArg(1);
  const bool realActive=buzzActive && buzzWasRealTrigger && millis()-buzzStartMillis<buzzDurationMs;
  if (realActive) {
    dur=Esg06::preserveDuration(millis()-buzzStartMillis,buzzDurationMs,dur);
    // Never replace an active panic with a lower-priority pulse/trigger.
    if (strcmp(esgAlarmEventKind,"panic")==0 && server.arg("event")!="panic") {
      buzzDurationMs=(millis()-buzzStartMillis)+dur;
      Esg12Buzzer::extend(dur);
      esgPeerOk(); return;
    }
  }
  startPattern(pattern, dur);
  classifyRelayEvent();
  buzzWasRealTrigger = strcmp(esgAlarmEventKind, "test") != 0;
  if (buzzWasRealTrigger) ++esgAlarmSequence;
  Serial.print("[BUZZ] Trigger — pattern "); Serial.print(pattern);
  Serial.print(" for "); Serial.print(dur); Serial.println("ms");
  esgPeerOk();
  int idx = lastTriggerSensorIdx;
  String from = (idx >= 0) ? sensors[idx].name + " (" + sensors[idx].id + ")" : "an unnamed sensor";
  if (buzzWasRealTrigger) sendTelegramMessage(String(strcmp(esgAlarmEventKind, "panic") == 0 ? "Manual panic requested" : "Buzzer output requested") + "\n\nSource: " + from);
}

void handleTest() {
  if (!esgPeerAllowed(true)) return;
  if (buzzActive && buzzWasRealTrigger) { server.send(409, "text/plain", "Alarm already active"); return; }
  if (cfg.buzzerPaused || buzzerEStopActive) {
    server.send(409, "text/plain", "Buzzer paused or emergency stop active");
    return;
  }

  unsigned long dur = getDurationArg(5000);
  int pattern = getPatternArg(1);
  if (dur > 5000UL) { server.send(400,"text/plain","Test duration too long"); return; }
  startPattern(pattern, dur);
  esgAlarmEventKind = "test";
  buzzWasRealTrigger = false;
  Serial.println("[BUZZ] Test beep");
  esgPeerOk();
}

void handlePulse() {
  if (!esgPeerAllowed()) return;
  if (server.arg("event") == "test" && buzzActive && buzzWasRealTrigger) { server.send(409, "text/plain", "Alarm already active"); return; }
  if (cfg.buzzerPaused || buzzerEStopActive) {
    server.send(409, "text/plain", "Buzzer paused or emergency stop active");
    return;
  }

  recordTriggerSource();
  unsigned long dur = getDurationArg(10000);
  int pattern = getPatternArg(2);
  const bool realActive=buzzActive && buzzWasRealTrigger && millis()-buzzStartMillis<buzzDurationMs;
  if (realActive) {
    dur=Esg06::preserveDuration(millis()-buzzStartMillis,buzzDurationMs,dur);
    // Never replace an active panic with a lower-priority pulse/trigger.
    if (strcmp(esgAlarmEventKind,"panic")==0 && server.arg("event")!="panic") {
      buzzDurationMs=(millis()-buzzStartMillis)+dur;
      Esg12Buzzer::extend(dur);
      esgPeerOk(); return;
    }
  }
  startPattern(pattern, dur);
  classifyRelayEvent();
  buzzWasRealTrigger = strcmp(esgAlarmEventKind, "test") != 0;
  if (buzzWasRealTrigger) ++esgAlarmSequence;
  Serial.print("[BUZZ] Pulse — pattern "); Serial.print(pattern);
  Serial.print(" for "); Serial.print(dur); Serial.println("ms");
  esgPeerOk();
  int idx = lastTriggerSensorIdx;
  String from = (idx >= 0) ? sensors[idx].name + " (" + sensors[idx].id + ")" : "an unnamed sensor";
  if (buzzWasRealTrigger) sendTelegramMessage(String(strcmp(esgAlarmEventKind, "panic") == 0 ? "Manual panic requested" : "Buzzer output requested") + "\n\nSource: " + from);
}

void handleStop() {
  if (!esgPeerAllowed(true)) return;

  Esg12Buzzer::stop();
  buzzActive = false;
  buzzWasRealTrigger = false;
  Serial.println("[BUZZ] Stopped");
  esgPeerOk();
}

void handleAnnounce() {
  if (!esgPeerAllowed()) return;
  // Never attribute a legacy announcement to a caller-selected address.
  String ip = server.client().remoteIP().toString();
  int idx = findOrCreateSensorSlot(ip);
  if (server.hasArg("name")) sensors[idx].name = server.arg("name").substring(0, 48);
  if (server.hasArg("id")) sensors[idx].id = server.arg("id").substring(0, 32);
  if (server.hasArg("shortPattern")) sensors[idx].shortPattern = server.arg("shortPattern").toInt();
  if (server.hasArg("shortSec")) sensors[idx].shortSec = server.arg("shortSec").toInt();
  if (server.hasArg("longPattern")) sensors[idx].longPattern = server.arg("longPattern").toInt();
  if (server.hasArg("longSec")) sensors[idx].longSec = server.arg("longSec").toInt();
  if (server.hasArg("thresholdSec")) sensors[idx].thresholdSec = server.arg("thresholdSec").toInt();
  sensors[idx].lastAnnounceMillis = millis();
  esgPeerOk();
}

// --- Pause / Resume ---
#if 1
static String esgControlNonce;
static unsigned long esgControlAt = 0;
static String esgControlAction;
static String esgControlRequestNonce;
static bool esgControlSilent = false;
static bool esgControlAuthorized = false;
static void esgControlReply(int code, const char *message) {
  if (!esgControlAuthorized) { server.send(code, "text/plain", message); return; }
  const String status = String(code);
  const String proof = EsgIdentity::sign("esg-control-ack-v1:buzzer:" + esgControlRequestNonce + ":" + esgControlAction + ":" + (esgControlSilent ? "1" : "0") + ":" + status);
  if (proof.length() != 64) { server.send(503, "text/plain", "Proof unavailable"); return; }
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-ESG-Control-Ack", proof);
  server.send(code, "text/plain", message);
}
#else
static void esgControlReply(int code, const char *message) { server.send(code, "text/plain", message); }
#endif
static bool esgControlAuth() {
#if 1
  if (esgControlAuthorized) return true;
#endif
  return checkAuth();
}
static bool esgSilentControl() {
#if 1
  if (esgControlAuthorized) return esgControlSilent;
#endif
  return server.hasArg("silent");
}

void handlePause() {
  if (!esgControlAuth()) return;
  cfg.buzzerPaused = true;
  buzzActive = false;
  buzzWasRealTrigger = false;
  Esg12Buzzer::stop();
  if (!saveConfig()) { esgControlReply(503, "Paused in RAM only; may resume after reboot; storage recovery required"); return; }
  esgControlReply(200, "OK");
  if (!esgSilentControl()) {
    sendTelegramMessage("🔕 Buzzer Paused\n\nThis device will not sound until resumed.");
  }
}
void handleResume() {
  if (!esgControlAuth()) return;
  const bool prior=cfg.buzzerPaused;
  cfg.buzzerPaused = false;
  if (!saveConfig()) { cfg.buzzerPaused=prior; esgControlReply(503, "Persistence failed; pause state unchanged; recovery required"); return; }
  esgControlReply(200, "OK");
  if (!esgSilentControl()) {
    sendTelegramMessage("🔔 Buzzer Resumed");
  }
}

// --- Emergency Stop (5 min, RAM-only, auto-resume) ---
void handleEstopToggle() {
  if (!checkAuth()) return;
  if (!buzzerEStopActive) {
    buzzerEStopActive = true;
    buzzerEStopStartMillis = millis();
  } else {
    buzzerEStopActive = false;
  }
  Esg12Buzzer::mute(cfg.buzzerPaused || buzzerEStopActive);
  server.send(200, "text/plain", "OK");
}

// --- OLED on/off (also settable from dashboard, not just the button) ---
void handleOledOn() { if (!checkAuth()) return; server.send(410,"text/plain","Display hardware removed"); }
void handleOledOff() { if (!checkAuth()) return; server.send(410,"text/plain","Display hardware removed"); }

// ---------------------------------------------------------------------
// Manual sensor management (pull model)
// ---------------------------------------------------------------------
int countManualSensors() {
  int n = 0;
  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) if (strlen(cfg.manualSensors[i].ip) > 0) n++;
  return n;
}

void handleAddSensor() {
  if (!checkAuth()) return;
  if (!server.hasArg("ip")) { server.send(400, "text/plain", "Missing ip"); return; }
  String ip = server.arg("ip");
  String user = server.hasArg("username") ? server.arg("username") : "";
  String pass = server.hasArg("password") ? server.arg("password") : "";
  if (ip.length() == 0 || ip.length() >= 16) { server.send(400, "text/plain", "Invalid IP"); return; }

  int totalNow = countManualSensors() + countConnectedSensors();
  if (totalNow >= MAX_SENSORS) {
    server.send(400, "text/plain", "Max 5 connected sensors reached"); return;
  }
  int freeSlot = -1;
  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
    if (strlen(cfg.manualSensors[i].ip) == 0) { freeSlot = i; break; }
  }
  if (freeSlot < 0) { server.send(400, "text/plain", "Max 5 manual sensors"); return; }

  ip.toCharArray(cfg.manualSensors[freeSlot].ip, sizeof(cfg.manualSensors[freeSlot].ip));
  user.toCharArray(cfg.manualSensors[freeSlot].username, sizeof(cfg.manualSensors[freeSlot].username));
  pass.toCharArray(cfg.manualSensors[freeSlot].password, sizeof(cfg.manualSensors[freeSlot].password));
  if (!saveConfig()) { server.send(503, "text/plain", "Persistence failed; RAM state may have changed"); return; }
  server.send(200, "text/plain", "OK");
}

void handleRemoveSensor() {
  if (!checkAuth()) return;
  if (!server.hasArg("ip")) { server.send(400, "text/plain", "Missing ip"); return; }
  String ip = server.arg("ip");
  for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
    if (ip.equals(String(cfg.manualSensors[i].ip))) {
      memset(&cfg.manualSensors[i], 0, sizeof(ManualSensorEntry));
    }
  }
  if (!saveConfig()) { server.send(503, "text/plain", "Persistence failed; RAM state may have changed"); return; }
  server.send(200, "text/plain", "OK");
}

// ---------------------------------------------------------------------
// Setup page (AP mode only)
// ---------------------------------------------------------------------
static const char SETUP_HTML[] PROGMEM = R"SETUPPAGE(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the ESG Android app and choose Set up a new device. Select the device in the app and follow Wi-Fi setup. This page does not accept Wi-Fi passwords.</p></body></html>)SETUPPAGE";

// ---------------------------------------------------------------------
// Main dashboard — full-width desktop layout matching Sensor Unit style
// ---------------------------------------------------------------------

static const uint8_t ESG_DASHBOARD_GZIP[] PROGMEM = {
  0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0xad, 0x59, 0x7b, 0x53, 0xdb, 0x48,
  0x12, 0xff, 0xdf, 0x9f, 0x42, 0x71, 0xf6, 0x22, 0xeb, 0xb0, 0x84, 0x64, 0x30, 0xc1, 0xf2, 0x23,
  0xc5, 0x02, 0xc9, 0x52, 0x45, 0x1e, 0x15, 0x60, 0x77, 0xaf, 0xae, 0xae, 0xb6, 0xc6, 0xd2, 0xc8,
  0x9e, 0x45, 0x96, 0x74, 0xa3, 0x11, 0xc6, 0x31, 0xae, 0xba, 0xcf, 0x72, 0x1f, 0xed, 0x3e, 0xc9,
  0x75, 0xcf, 0x48, 0xb6, 0x2c, 0x99, 0x05, 0x76, 0x93, 0x87, 0xf1, 0x3c, 0xba, 0xa7, 0xfb, 0xd7,
  0xcf, 0x19, 0x06, 0xaf, 0xfc, 0xd8, 0x13, 0x8b, 0x84, 0x6a, 0x53, 0x31, 0x0b, 0x47, 0x03, 0xfc,
  0xd4, 0x42, 0x12, 0x4d, 0x86, 0x4d, 0x1a, 0x35, 0x61, 0x4c, 0x89, 0x3f, 0x1a, 0xcc, 0xa8, 0x20,
  0x9a, 0x37, 0x25, 0x3c, 0xa5, 0x62, 0xd8, 0xcc, 0x44, 0x60, 0x1e, 0x37, 0xf3, 0xd9, 0x88, 0xcc,
  0xe8, 0xb0, 0x79, 0xc7, 0xe8, 0x3c, 0x89, 0xb9, 0x68, 0x6a, 0x5e, 0x1c, 0x09, 0x1a, 0xc1, 0xae,
  0x39, 0xf3, 0xc5, 0x74, 0xe8, 0xd3, 0x3b, 0xe6, 0x51, 0x53, 0x0e, 0xda, 0x2c, 0x62, 0x82, 0x91,
  0xd0, 0x4c, 0x3d, 0x12, 0xd2, 0xa1, 0x03, 0x2c, 0x04, 0x13, 0x21, 0x1d, 0x9d, 0x5f, 0x7d, 0xd0,
  0x7e, 0xcc, 0xbe, 0x7d, 0xa3, 0x5c, 0xbb, 0x81, 0x2d, 0x83, 0x7d, 0x35, 0x3d, 0x48, 0xc5, 0x02,
  0x7e, 0x34, 0x5c, 0x1e, 0xc7, 0x62, 0x69, 0x9a, 0xe3, 0x89, 0xfb, 0xda, 0xee, 0xda, 0x9e, 0x4d,
  0xfa, 0xa6, 0xe9, 0x11, 0xee, 0xc3, 0xd0, 0x77, 0x7a, 0xce, 0x11, 0x0c, 0xc7, 0x30, 0x70, 0x48,
  0x27, 0xe8, 0xf4, 0x60, 0x20, 0xee, 0xdd, 0xd7, 0xd4, 0x0b, 0xba, 0x81, 0x03, 0x83, 0x59, 0x26,
  0xdc, 0xd7, 0x6f, 0xbd, 0x1e, 0xe9, 0xd9, 0x30, 0xa2, 0x33, 0xd8, 0x67, 0x8f, 0x7b, 0xc7, 0xb8,
  0xc4, 0x29, 0x50, 0xd1, 0xe0, 0x10, 0xfe, 0xc0, 0x88, 0xcc, 0xc6, 0xee, 0xeb, 0xa0, 0xdb, 0xa3,
  0xf6, 0x78, 0xd5, 0xf8, 0xfb, 0x72, 0x1c, 0xdf, 0x9b, 0x29, 0xfb, 0xc6, 0xa2, 0x89, 0x3b, 0x8e,
  0xb9, 0x4f, 0xb9, 0x09, 0x33, 0xfd, 0x19, 0xe1, 0x13, 0x16, 0xb9, 0x76, 0x3f, 0x21, 0xbe, 0x8f,
  0x6b, 0xf6, 0xaa, 0x31, 0x8e, 0xfd, 0xc5, 0x32, 0x00, 0xbd, 0xcd, 0x80, 0xcc, 0x58, 0xb8, 0x70,
  0xd3, 0x45, 0x2a, 0xe8, 0xcc, 0xcc, 0x58, 0xdb, 0x24, 0x49, 0x12, 0x52, 0x53, 0x4d, 0xb4, 0xaf,
  0xe8, 0x24, 0xa6, 0xda, 0xcd, 0x45, 0xfb, 0x6b, 0x3c, 0x8e, 0x45, 0xdc, 0x4e, 0x49, 0x94, 0x9a,
  0x29, 0xe5, 0x2c, 0xe8, 0x8f, 0x89, 0x77, 0x3b, 0xe1, 0x71, 0x16, 0xf9, 0xee, 0x1d, 0xe1, 0x2d,
  0x54, 0xd6, 0xe8, 0x7b, 0x71, 0x18, 0xf3, 0x7c, 0x2c, 0xee, 0x8d, 0x7e, 0xc8, 0x22, 0x6a, 0x4e,
  0x29, 0x9b, 0x4c, 0x85, 0xeb, 0x58, 0x87, 0xdd, 0xb5, 0x10, 0xce, 0x51, 0x82, 0xa2, 0xdd, 0x2b,
  0x9c, 0xdd, 0xde, 0x91, 0x9d, 0x6c, 0x44, 0xd5, 0x48, 0x26, 0xe2, 0x55, 0x03, 0x2d, 0x49, 0xf9,
  0xd2, 0x67, 0x69, 0x12, 0x92, 0x85, 0x1b, 0x84, 0xf4, 0xbe, 0x4f, 0x42, 0x36, 0x89, 0x4c, 0x06,
  0xb2, 0xa5, 0xae, 0x07, 0x56, 0xa3, 0xbc, 0xff, 0x7b, 0x96, 0x0a, 0x16, 0x2c, 0xcc, 0xdc, 0x8e,
  0x6e, 0x9a, 0x10, 0xb0, 0xdf, 0x98, 0x8a, 0x39, 0xa5, 0x51, 0x7f, 0x42, 0x12, 0xd7, 0xe9, 0xac,
  0x99, 0x03, 0x24, 0x42, 0xc4, 0x33, 0x75, 0xfe, 0x5a, 0x98, 0xc3, 0xe4, 0x5e, 0x93, 0x33, 0x35,
  0xa5, 0xd0, 0x68, 0x46, 0x5f, 0xc1, 0xe9, 0x3a, 0xb0, 0x2d, 0x8d, 0x43, 0xe6, 0x6b, 0xb9, 0xc6,
  0xeb, 0x25, 0x93, 0x13, 0x9f, 0x65, 0xa9, 0x64, 0xbb, 0x6a, 0x58, 0x63, 0x4e, 0x22, 0xff, 0x49,
  0xc1, 0xa5, 0x68, 0xb6, 0x24, 0xf0, 0xc1, 0x5d, 0x14, 0x12, 0x38, 0xd1, 0x2f, 0x10, 0xc3, 0xef,
  0xdb, 0x07, 0x74, 0xed, 0xbf, 0xd5, 0x85, 0xa4, 0x33, 0x94, 0x03, 0x8c, 0x3f, 0x25, 0x7e, 0x3c,
  0x07, 0xfc, 0x6c, 0x0d, 0x49, 0xb5, 0xf5, 0xaa, 0x3a, 0xc1, 0x8a, 0x83, 0x60, 0x59, 0x23, 0x06,
  0x6f, 0xdb, 0xa2, 0x8e, 0xe2, 0x88, 0xe6, 0xfb, 0x49, 0x58, 0xdf, 0x0e, 0x1e, 0x58, 0x3f, 0xac,
  0xb3, 0x3e, 0x0c, 0x97, 0xc1, 0x72, 0x8e, 0xf2, 0x2e, 0xf0, 0x46, 0xea, 0x3a, 0x6f, 0x41, 0x0b,
  0x39, 0x9c, 0x2b, 0xb5, 0xde, 0xda, 0x76, 0x3f, 0xa4, 0x02, 0x20, 0x30, 0xd1, 0x56, 0x68, 0x01,
  0xd3, 0xea, 0x48, 0x1c, 0xd2, 0x6c, 0x5c, 0xa6, 0x44, 0xbb, 0x95, 0x5d, 0x0a, 0x65, 0x85, 0x5d,
  0x09, 0x0b, 0xc3, 0xf2, 0x36, 0x67, 0xc7, 0x01, 0x85, 0x6d, 0xa5, 0x69, 0xeb, 0x38, 0xf6, 0x7a,
  0xdb, 0xd6, 0xe6, 0x93, 0x31, 0x69, 0x39, 0x47, 0x6d, 0xe7, 0xb8, 0xdb, 0x76, 0x3a, 0xbd, 0xb6,
  0xe5, 0x1c, 0x6e, 0x7b, 0xb3, 0xc2, 0xb8, 0xe2, 0x06, 0x35, 0xaa, 0x03, 0xa3, 0x3f, 0x9f, 0x82,
  0x91, 0xa5, 0x62, 0x14, 0xb0, 0x9c, 0x73, 0x92, 0xe4, 0x12, 0x57, 0xe0, 0x94, 0xb4, 0x9d, 0x83,
  0x5e, 0xfb, 0xe8, 0x18, 0xff, 0x59, 0xce, 0x51, 0x71, 0xe0, 0xeb, 0xc0, 0x23, 0x5d, 0xd2, 0x2d,
  0x24, 0x56, 0x93, 0xd5, 0xed, 0x87, 0x05, 0x10, 0xd6, 0x3c, 0xaa, 0xb3, 0x3d, 0x04, 0x79, 0xba,
  0xc7, 0x6d, 0xc7, 0x01, 0xbe, 0xdd, 0x12, 0x5f, 0xff, 0xe0, 0xd0, 0xdf, 0xc5, 0xb7, 0xb4, 0xff,
  0xa0, 0x8b, 0x9c, 0x27, 0x9c, 0x6d, 0x1c, 0x18, 0x07, 0x7d, 0xfc, 0x30, 0xc1, 0x7d, 0x61, 0x06,
  0xf4, 0x03, 0xe2, 0x6c, 0x16, 0xa5, 0x2e, 0xa7, 0x09, 0x25, 0xa2, 0x85, 0x01, 0x6b, 0x06, 0x4c,
  0xb4, 0x67, 0x2c, 0x82, 0xa8, 0x6e, 0x75, 0x7a, 0x00, 0x79, 0xdb, 0x09, 0xb8, 0x61, 0xac, 0x23,
  0x10, 0xb8, 0x62, 0x34, 0x2d, 0xbf, 0x47, 0x8c, 0x6d, 0xe5, 0x91, 0x9c, 0xb1, 0x36, 0xed, 0x94,
  0x9d, 0xe2, 0x00, 0x76, 0x09, 0x7a, 0x2f, 0x4c, 0x01, 0xc1, 0x98, 0x06, 0x31, 0x9f, 0xb9, 0x59,
  0x92, 0x50, 0xee, 0x91, 0x94, 0x56, 0xdd, 0xcf, 0x7a, 0xbb, 0xc3, 0xd1, 0xaa, 0x19, 0x23, 0xf7,
  0x50, 0x41, 0x44, 0xfa, 0x02, 0x64, 0x3a, 0x12, 0x85, 0x75, 0xac, 0x3f, 0xce, 0xb4, 0x6e, 0xc4,
  0x6e, 0xb7, 0x5d, 0xfc, 0xb7, 0xec, 0xce, 0x4b, 0x10, 0xea, 0x94, 0x11, 0xc2, 0x4c, 0x50, 0x3a,
  0x47, 0xb3, 0x6e, 0xab, 0xb1, 0xb3, 0x23, 0xc4, 0xd4, 0xce, 0xbb, 0xf2, 0xce, 0xe3, 0x1d, 0x51,
  0x26, 0xc7, 0x40, 0xc8, 0x08, 0xfc, 0x8c, 0xb2, 0x19, 0x54, 0x06, 0xcf, 0x15, 0x64, 0x9c, 0x85,
  0x84, 0xe3, 0x38, 0x2d, 0xf4, 0x15, 0x71, 0xe2, 0x2a, 0x19, 0x78, 0x3c, 0xdf, 0xce, 0x8c, 0xf8,
  0x61, 0x62, 0x9c, 0xb8, 0xf8, 0x21, 0x91, 0x3a, 0xc6, 0x9d, 0xe3, 0x0c, 0x20, 0x8a, 0x96, 0xb8,
  0xec, 0x3a, 0x1a, 0xfc, 0x95, 0xf8, 0xd5, 0xd4, 0xaa, 0xea, 0xbe, 0x89, 0xf5, 0xdd, 0x48, 0x6d,
  0x50, 0x7e, 0xed, 0x1c, 0x74, 0x0e, 0x9d, 0xa0, 0x56, 0xb4, 0x2a, 0x4e, 0x54, 0xd6, 0xf9, 0x08,
  0x74, 0xf6, 0x32, 0x9e, 0xc2, 0xfe, 0x24, 0x66, 0x32, 0x8b, 0x4b, 0xf7, 0x82, 0x2e, 0x21, 0x8e,
  0x5c, 0x88, 0xb5, 0xb4, 0x90, 0xdb, 0x9d, 0xc6, 0x77, 0x50, 0xbc, 0xb6, 0x62, 0xad, 0x94, 0x8f,
  0xd5, 0x26, 0x2b, 0xe1, 0x6c, 0xb9, 0x33, 0x9d, 0xe7, 0x11, 0x6b, 0x1f, 0x74, 0x6c, 0xe8, 0x16,
  0x9e, 0xe0, 0xe2, 0x93, 0xe8, 0x0f, 0x33, 0x4b, 0xf7, 0xe5, 0x99, 0x25, 0x98, 0xec, 0x30, 0x92,
  0xcf, 0x38, 0xf5, 0xa4, 0xa6, 0xca, 0xc9, 0x0b, 0x5b, 0x55, 0x9d, 0x5a, 0xd6, 0xb4, 0x90, 0x8c,
  0x69, 0xf8, 0x54, 0x32, 0xef, 0x3f, 0xf3, 0x90, 0x43, 0xe4, 0xc8, 0xa2, 0x24, 0x13, 0xed, 0x94,
  0x86, 0xb0, 0xbe, 0xae, 0x96, 0x50, 0x0f, 0x0b, 0x97, 0xe8, 0xa1, 0x47, 0x38, 0x7f, 0xc9, 0x23,
  0xec, 0x63, 0xa7, 0x63, 0x3f, 0xe5, 0x11, 0xb9, 0x24, 0x6e, 0x10, 0x7b, 0x59, 0xba, 0x8c, 0x33,
  0x81, 0x5d, 0x8e, 0xac, 0x9b, 0x8f, 0x1a, 0xca, 0x12, 0x31, 0x49, 0xc5, 0x32, 0x89, 0x73, 0x4f,
  0x09, 0xd8, 0x3d, 0xc5, 0x44, 0xbc, 0xe9, 0x45, 0x42, 0x1a, 0x08, 0x59, 0xdd, 0x37, 0xe9, 0x4a,
  0x7e, 0xc3, 0x9c, 0xf2, 0x6b, 0xcb, 0x84, 0x95, 0x8a, 0xef, 0xda, 0xe0, 0xbb, 0xf4, 0x31, 0xbd,
  0x36, 0x2e, 0xb4, 0x51, 0x62, 0x3b, 0x72, 0x8e, 0xea, 0x38, 0x75, 0x0a, 0x67, 0x7f, 0xdc, 0xf7,
  0x0b, 0x73, 0x49, 0x65, 0xbf, 0x99, 0x2c, 0xf2, 0x21, 0x38, 0x7b, 0xbd, 0xed, 0x86, 0x00, 0x3c,
  0x42, 0xeb, 0x60, 0xdd, 0x95, 0x9e, 0x65, 0xb7, 0xf1, 0xaf, 0xd5, 0x5d, 0xa3, 0x60, 0xa5, 0xd3,
  0x52, 0x0a, 0x18, 0x87, 0xb1, 0x77, 0xbb, 0x6a, 0x0c, 0xf6, 0x55, 0xeb, 0x3c, 0xd8, 0x57, 0xfd,
  0x3b, 0x76, 0xa8, 0xa3, 0xc6, 0x40, 0xb5, 0x80, 0xa3, 0x86, 0xa6, 0x0d, 0x7c, 0x76, 0xa7, 0x79,
  0x21, 0x49, 0xd3, 0x61, 0x53, 0xb6, 0x57, 0xd0, 0x8b, 0x43, 0xfa, 0x8e, 0x34, 0xe6, 0x0f, 0x9b,
  0xd0, 0xac, 0x34, 0x8b, 0x45, 0xfc, 0x0e, 0x6c, 0x70, 0x6d, 0x84, 0x44, 0x70, 0x23, 0x70, 0xd4,
  0x26, 0x6c, 0xfc, 0x9b, 0xf5, 0xd6, 0x7d, 0xea, 0xc8, 0x7d, 0x6a, 0x0f, 0xde, 0x10, 0xd6, 0xac,
  0xa0, 0x1b, 0x69, 0x8e, 0x4e, 0xe3, 0x28, 0x42, 0x87, 0x8c, 0x26, 0x96, 0x65, 0x0d, 0xf6, 0x25,
  0xc7, 0xd2, 0x27, 0x8a, 0xb6, 0x96, 0x03, 0xb3, 0x26, 0xfd, 0x02, 0x45, 0x79, 0xcd, 0x02, 0x2b,
  0x74, 0x73, 0x74, 0xf9, 0xf9, 0xe4, 0xec, 0xe2, 0xd3, 0x87, 0x5c, 0xaa, 0x86, 0x52, 0x12, 0xf5,
  0x2a, 0x6b, 0x85, 0x65, 0xa4, 0xa9, 0xf8, 0xa9, 0x00, 0x28, 0x16, 0xb0, 0xb8, 0xc9, 0x05, 0x58,
  0x9a, 0x76, 0x46, 0x97, 0xec, 0x8e, 0x6a, 0x57, 0x70, 0x52, 0x96, 0x6a, 0x6f, 0x34, 0x10, 0x4f,
  0xf0, 0x38, 0x04, 0x96, 0x9d, 0x7c, 0x4b, 0x89, 0xa5, 0x2c, 0x56, 0x39, 0x69, 0x7d, 0xa5, 0x39,
  0x2a, 0xcf, 0xdc, 0x36, 0x47, 0x57, 0x10, 0x7a, 0x91, 0xf6, 0x39, 0x13, 0xe0, 0xdd, 0xb9, 0x8e,
  0x05, 0x30, 0x29, 0x2e, 0xfd, 0xbc, 0x56, 0xeb, 0xae, 0x39, 0x32, 0xcd, 0x0a, 0x0c, 0xcf, 0x3a,
  0xe2, 0x92, 0x45, 0xb7, 0xd4, 0xd7, 0xae, 0x68, 0x04, 0x39, 0x34, 0xad, 0x1e, 0xf2, 0x5d, 0x8e,
  0xf8, 0x18, 0xfb, 0xb4, 0xc2, 0x78, 0x06, 0x53, 0xdf, 0x81, 0xf3, 0x4d, 0x22, 0xd8, 0xac, 0xca,
  0x3b, 0x4b, 0x9e, 0xe2, 0x5c, 0xfe, 0x5a, 0x62, 0x08, 0x85, 0x70, 0x63, 0x1a, 0x95, 0xc9, 0xd7,
  0x5e, 0xc3, 0x59, 0x53, 0x8b, 0x23, 0x2f, 0x64, 0xde, 0x2d, 0xd8, 0x7f, 0xe6, 0xb7, 0xf4, 0x7d,
  0x4e, 0x53, 0xa8, 0xaf, 0xba, 0xd1, 0x1c, 0x7d, 0x95, 0xdf, 0x06, 0xfb, 0x8a, 0xa6, 0xca, 0xa2,
  0x42, 0x96, 0x90, 0x2c, 0x95, 0x54, 0x5f, 0xf0, 0xcb, 0x93, 0x44, 0x13, 0x2a, 0x4e, 0x25, 0x9d,
  0xa0, 0xa9, 0x78, 0xe7, 0x67, 0x9c, 0xa0, 0x27, 0x0e, 0x9d, 0xae, 0x6d, 0xbf, 0x49, 0x08, 0x36,
  0x4d, 0x30, 0x40, 0x76, 0xd7, 0xb0, 0xae, 0x9d, 0x4e, 0xd9, 0xec, 0x05, 0x3c, 0x53, 0xe8, 0x02,
  0x90, 0xf6, 0x8a, 0x85, 0x34, 0xf2, 0x1e, 0x25, 0x2c, 0x02, 0x99, 0x44, 0x35, 0x10, 0x28, 0xb2,
  0xd8, 0x17, 0xf1, 0x64, 0x12, 0x4a, 0xa5, 0xce, 0xa1, 0xe3, 0x98, 0x00, 0xaf, 0x05, 0x04, 0x44,
  0x9c, 0x6c, 0x33, 0xdc, 0xc4, 0xe7, 0x7e, 0x1e, 0x50, 0xcf, 0x08, 0xae, 0x33, 0x79, 0xfb, 0x6f,
  0x6b, 0xbf, 0x30, 0xf3, 0x3d, 0x83, 0xf0, 0xba, 0xa2, 0x50, 0xee, 0x99, 0x58, 0xec, 0x8e, 0xaf,
  0x60, 0xb2, 0x33, 0xb8, 0xca, 0x96, 0x85, 0x15, 0x59, 0x09, 0x35, 0x99, 0xdf, 0x80, 0x44, 0xb6,
  0x33, 0xcd, 0xd1, 0x27, 0x48, 0x46, 0x03, 0x59, 0x47, 0xa4, 0x17, 0x61, 0x6e, 0xba, 0x00, 0x7d,
  0x21, 0x27, 0x7a, 0x74, 0x1a, 0x87, 0x90, 0x1d, 0x86, 0xcd, 0x9f, 0x48, 0x18, 0xe6, 0xb9, 0x0a,
  0x53, 0x9a, 0xe4, 0xf3, 0x14, 0xdf, 0x8b, 0xb3, 0x12, 0x57, 0xe6, 0xd7, 0x78, 0x2a, 0x05, 0xb5,
  0x8b, 0xb3, 0x1a, 0xc7, 0xed, 0x58, 0xa8, 0x1a, 0x31, 0x25, 0x77, 0x20, 0x60, 0x10, 0xb7, 0xd0,
  0x7e, 0xf0, 0x5d, 0xbb, 0xf0, 0xe1, 0x16, 0x2b, 0x91, 0xa9, 0x58, 0xf1, 0x85, 0x40, 0x28, 0xa4,
  0xaf, 0xae, 0xb6, 0x04, 0x9f, 0x5f, 0xa5, 0x90, 0x0c, 0xb7, 0x25, 0xef, 0x58, 0x87, 0x1f, 0x7e,
  0xfa, 0x26, 0x77, 0x3e, 0x1b, 0x0d, 0xc5, 0xfc, 0x0b, 0x08, 0x33, 0x87, 0x5a, 0x57, 0x3e, 0x00,
  0xe7, 0x9a, 0x1a, 0xbe, 0x23, 0x41, 0xb8, 0xe5, 0xeb, 0x95, 0x03, 0x0b, 0xb2, 0x3f, 0x81, 0xd4,
  0x2f, 0x2c, 0x60, 0x88, 0xd4, 0x4d, 0xe2, 0x43, 0x45, 0x50, 0xde, 0xf4, 0x57, 0x81, 0xba, 0x8c,
  0xa1, 0xc7, 0xd2, 0x6e, 0xe0, 0xf5, 0xa5, 0xa4, 0x07, 0xc1, 0x71, 0x45, 0x6e, 0xe2, 0xc3, 0x2d,
  0xec, 0xd9, 0x10, 0x7d, 0xa2, 0xf3, 0x35, 0x40, 0x5a, 0xcb, 0xe9, 0xec, 0x19, 0x65, 0xf6, 0xcf,
  0x80, 0xe9, 0x23, 0x48, 0xe5, 0x74, 0xd4, 0x63, 0xdb, 0x9f, 0x80, 0xea, 0x24, 0x13, 0xd3, 0x12,
  0x54, 0x52, 0xcb, 0xa7, 0xa0, 0x2a, 0x74, 0x28, 0x5d, 0x2e, 0xa0, 0x9f, 0x29, 0x23, 0xb8, 0x3b,
  0x19, 0x42, 0x0e, 0x15, 0x84, 0x8b, 0x3c, 0x89, 0xe2, 0xd7, 0xea, 0x49, 0x4f, 0x64, 0x21, 0x16,
  0xb4, 0xe0, 0x99, 0x29, 0x60, 0x7c, 0xd6, 0xd2, 0xdf, 0x13, 0x4f, 0xc4, 0x7c, 0xa1, 0x01, 0x53,
  0x2a, 0x34, 0xf5, 0x6c, 0xf8, 0x4e, 0x37, 0x0c, 0x75, 0x54, 0xa0, 0x56, 0xe5, 0x22, 0x9e, 0x57,
  0xec, 0xfe, 0x8a, 0x13, 0x35, 0xfd, 0x76, 0x14, 0x8b, 0x52, 0xd6, 0xca, 0xe7, 0xd6, 0x25, 0x47,
  0xb6, 0x51, 0xeb, 0xa2, 0xa3, 0x46, 0x45, 0xc1, 0x19, 0xa4, 0x1e, 0x67, 0x89, 0x18, 0x35, 0x40,
  0x4e, 0xc8, 0xd0, 0x3f, 0x0c, 0x81, 0x60, 0x04, 0x2f, 0xa6, 0x50, 0x31, 0x22, 0x61, 0x41, 0x2a,
  0x3e, 0x0f, 0x29, 0x7e, 0xfd, 0x71, 0x71, 0xe1, 0xb7, 0x18, 0xb4, 0xbf, 0x8d, 0x20, 0x8b, 0x54,
  0x46, 0x94, 0x8c, 0x5a, 0x33, 0x63, 0xa9, 0x48, 0xc5, 0xf0, 0x87, 0x96, 0x2e, 0xe7, 0x74, 0xa3,
  0x2f, 0x2c, 0xbc, 0x4b, 0x9f, 0xe6, 0x4f, 0xa5, 0x33, 0x18, 0xcb, 0xd3, 0x2f, 0x19, 0xf4, 0x73,
  0xd0, 0x57, 0xb6, 0x74, 0x6c, 0xea, 0x60, 0x9f, 0x17, 0x52, 0xc2, 0xaf, 0xa1, 0x2a, 0x40, 0x5b,
  0xdc, 0x12, 0xd6, 0x6f, 0x02, 0x49, 0x7f, 0x13, 0x43, 0x50, 0xba, 0x98, 0x6d, 0x19, 0xc3, 0x51,
  0x99, 0x9c, 0xd3, 0x19, 0x5c, 0x95, 0x0a, 0x0e, 0xed, 0x0e, 0xf4, 0x99, 0x46, 0x7f, 0xd5, 0x20,
  0xe9, 0x22, 0xf2, 0xb4, 0xb5, 0x70, 0xd0, 0x3a, 0x8b, 0x56, 0xd2, 0xc6, 0xbe, 0xd0, 0x58, 0x02,
  0x3c, 0x4a, 0xc6, 0x38, 0x11, 0xc3, 0x25, 0xf4, 0x6c, 0xd3, 0xd8, 0x77, 0xf5, 0x2f, 0x9f, 0xaf,
  0xae, 0xf5, 0x36, 0xbc, 0x40, 0xc9, 0x1b, 0x84, 0xab, 0x53, 0xce, 0x63, 0xae, 0xb7, 0x55, 0xaf,
  0x95, 0xba, 0x4b, 0xfd, 0x57, 0x13, 0x9a, 0x3f, 0xf3, 0x42, 0xea, 0xa0, 0xbb, 0xba, 0xa3, 0xaf,
  0x56, 0x7d, 0x60, 0x05, 0x46, 0x45, 0xb6, 0xaf, 0x86, 0x43, 0xe8, 0xac, 0x69, 0x00, 0xcd, 0xbc,
  0x6f, 0x2c, 0x81, 0xb3, 0x95, 0x53, 0xfe, 0x53, 0xcf, 0xf5, 0x36, 0xaf, 0x21, 0x0e, 0xf4, 0x7f,
  0x0d, 0x75, 0x7c, 0x23, 0x65, 0x9e, 0x2c, 0x8d, 0xfb, 0x70, 0x77, 0x9d, 0xcf, 0x4d, 0x6c, 0xd8,
  0xcd, 0x8c, 0x63, 0x5d, 0x83, 0x5e, 0xc3, 0xd7, 0xfb, 0x48, 0x8f, 0x5c, 0x87, 0xf8, 0x01, 0xea,
  0x14, 0x12, 0xf3, 0x21, 0x99, 0x13, 0x26, 0xb4, 0x80, 0x0a, 0x6f, 0x0a, 0x0a, 0xc1, 0x3e, 0xa3,
  0x0f, 0x12, 0xbc, 0xe2, 0x56, 0x7c, 0x6b, 0x88, 0x29, 0xb8, 0xb7, 0x16, 0x41, 0x48, 0x9e, 0xa3,
  0xf0, 0x2d, 0xb5, 0x97, 0x4b, 0xf0, 0x5b, 0xc6, 0xc3, 0x43, 0x4b, 0xff, 0xe9, 0xfa, 0xfa, 0x8b,
  0xa6, 0xef, 0x71, 0x79, 0x43, 0xcf, 0x52, 0x78, 0x5f, 0xe1, 0x54, 0x64, 0x3c, 0xd2, 0x78, 0xbf,
  0x51, 0x03, 0x0d, 0x5d, 0x31, 0x31, 0x96, 0x82, 0x2f, 0x96, 0x8a, 0x93, 0x42, 0x11, 0x6c, 0x22,
  0x4d, 0xad, 0x9f, 0x41, 0x1b, 0xaf, 0x23, 0x87, 0x00, 0xfc, 0x14, 0xa2, 0xb0, 0xbf, 0x02, 0xa5,
  0x40, 0x2c, 0x0a, 0x34, 0x72, 0x07, 0xb5, 0x66, 0x34, 0x4d, 0xc9, 0x84, 0x3e, 0x3c, 0x80, 0xbf,
  0x43, 0xd9, 0xf6, 0x61, 0xfb, 0xaa, 0x76, 0x4e, 0x5e, 0xe1, 0xf3, 0xa3, 0x76, 0x2b, 0xba, 0xac,
  0x1a, 0x66, 0xf5, 0x07, 0x7a, 0xd7, 0xd4, 0xfc, 0xde, 0x12, 0x6f, 0xca, 0x59, 0x2e, 0x6e, 0x84,
  0xde, 0xae, 0xaa, 0xb0, 0x6e, 0x58, 0x77, 0x24, 0xcc, 0x68, 0x9b, 0xe1, 0x1c, 0xd6, 0xd0, 0x62,
  0x46, 0x0a, 0x1c, 0x3d, 0x3c, 0xbc, 0x62, 0x46, 0x8e, 0x7a, 0x2e, 0xd6, 0x39, 0x3e, 0x05, 0xc8,
  0xdf, 0x2c, 0x40, 0xcf, 0x70, 0x71, 0x86, 0x01, 0xb3, 0x8d, 0x39, 0x34, 0x3f, 0x14, 0xee, 0x10,
  0x41, 0xac, 0xb7, 0xe5, 0x29, 0x43, 0x7d, 0x4f, 0xb9, 0xca, 0xcd, 0xd7, 0x8b, 0xd3, 0x78, 0x96,
  0x80, 0x5a, 0x91, 0x68, 0x45, 0xc6, 0x9e, 0xfe, 0x06, 0x02, 0x76, 0xe7, 0x22, 0x33, 0xd6, 0x28,
  0x60, 0x01, 0xf6, 0x9f, 0x07, 0xc3, 0x63, 0xca, 0xab, 0x0a, 0x95, 0x2b, 0x9f, 0xa2, 0xa2, 0xb2,
  0xe6, 0xae, 0x75, 0x4f, 0xe4, 0x14, 0xa6, 0xff, 0x2d, 0xe5, 0xd3, 0x9d, 0x8a, 0x63, 0x4d, 0x7e,
  0x44, 0xe7, 0x39, 0x9c, 0x03, 0x3a, 0xa7, 0xe9, 0x63, 0x6a, 0xa5, 0xa8, 0x73, 0x51, 0x5a, 0x76,
  0x6f, 0x49, 0x36, 0x9a, 0xab, 0x82, 0x9e, 0x61, 0xad, 0x50, 0x37, 0x32, 0xfd, 0x8f, 0x75, 0x6f,
  0xec, 0x54, 0x5e, 0xd5, 0x9c, 0x5c, 0xf9, 0x0c, 0x35, 0x95, 0x75, 0x74, 0x5b, 0x79, 0x52, 0x53,
  0x3e, 0x7b, 0x78, 0x48, 0x2c, 0x08, 0xf1, 0x89, 0x98, 0x0e, 0x9c, 0x4e, 0x05, 0x09, 0x64, 0xa0,
  0xed, 0x41, 0x25, 0xdc, 0x93, 0xa5, 0x50, 0x2b, 0x54, 0x82, 0xfa, 0xf0, 0xef, 0x0c, 0x1c, 0xdf,
  0x7f, 0x04, 0x20, 0x78, 0x3a, 0x9d, 0x02, 0x40, 0xd0, 0x9c, 0xf3, 0xc7, 0x1d, 0x23, 0x7b, 0x11,
  0x48, 0xaa, 0x53, 0x90, 0x20, 0x29, 0xf7, 0x7f, 0x11, 0x40, 0x6b, 0xa7, 0xc2, 0x34, 0x8b, 0x12,
  0xcb, 0xba, 0xb4, 0x2b, 0xa8, 0xf5, 0x7d, 0xe5, 0xd1, 0xcf, 0x08, 0x6d, 0xbb, 0x5f, 0xe2, 0xe2,
  0x0f, 0x8b, 0xbc, 0xf6, 0x7b, 0x1a, 0x47, 0xe0, 0xbd, 0x72, 0x0d, 0x20, 0x97, 0x57, 0x74, 0x80,
  0xbc, 0x5c, 0x6b, 0x7c, 0x0b, 0x27, 0x21, 0x9a, 0x2b, 0x17, 0x77, 0x7d, 0x43, 0x85, 0x97, 0xf6,
  0x0a, 0x95, 0x7e, 0xa7, 0xef, 0xb5, 0x7c, 0x0b, 0x2b, 0xf5, 0x9c, 0x70, 0xfa, 0x33, 0xa4, 0x71,
  0xd0, 0x0d, 0xb8, 0x40, 0x85, 0xde, 0xd3, 0xb5, 0xff, 0xfd, 0xe7, 0xbf, 0x10, 0xa6, 0x9a, 0xdc,
  0xc3, 0x7c, 0x98, 0x36, 0x4d, 0x7d, 0x23, 0x86, 0xba, 0xec, 0xd6, 0xe4, 0x18, 0xc3, 0xe1, 0x27,
  0x80, 0xd1, 0x1d, 0x94, 0xf9, 0xab, 0xcf, 0x37, 0x9f, 0xf0, 0x4a, 0xaf, 0xbb, 0x2d, 0xb5, 0x40,
  0xb9, 0xbc, 0x60, 0xf9, 0xef, 0xf4, 0x2f, 0x27, 0x37, 0x57, 0xe7, 0x67, 0x50, 0x5f, 0xbe, 0x9e,
  0x9f, 0x9c, 0xfd, 0xa3, 0xcc, 0xb6, 0xce, 0xf4, 0x84, 0x73, 0xb2, 0xb0, 0x58, 0x2a, 0x7f, 0x02,
  0xa7, 0x54, 0xdd, 0x8b, 0x8d, 0x77, 0xeb, 0xaf, 0xb9, 0xbf, 0xb9, 0xf6, 0x9a, 0x8d, 0xbc, 0xcc,
  0x56, 0xf8, 0x00, 0x29, 0xdc, 0x53, 0x40, 0x6a, 0x81, 0xb7, 0x5f, 0xd0, 0x27, 0x82, 0x7a, 0x44,
  0x42, 0xdc, 0x15, 0xdf, 0xe0, 0xab, 0xf7, 0x29, 0xbc, 0x7a, 0x97, 0x80, 0x86, 0x4b, 0x6b, 0x4d,
  0xbd, 0x4c, 0xde, 0x6e, 0xe1, 0xc2, 0xf3, 0x6a, 0x18, 0x65, 0x61, 0xf8, 0xee, 0x23, 0x11, 0x53,
  0x2b, 0x08, 0x63, 0x48, 0xc7, 0xa5, 0xc5, 0xfd, 0x23, 0x1b, 0x00, 0x9c, 0x81, 0x7a, 0x00, 0x59,
  0xd9, 0xa8, 0x32, 0x66, 0xd6, 0x0f, 0x20, 0x50, 0xc8, 0x7d, 0xd9, 0x40, 0xc0, 0x73, 0x4c, 0x01,
  0x01, 0xb8, 0x44, 0x19, 0x44, 0x63, 0x99, 0x6c, 0x9b, 0xec, 0xe4, 0xf2, 0xe4, 0xeb, 0x47, 0xbd,
  0x9f, 0xa8, 0xde, 0xe0, 0x93, 0x0c, 0x06, 0x7c, 0x3f, 0xd1, 0x40, 0x91, 0xbe, 0x2f, 0xca, 0xd3,
  0xc0, 0x55, 0xce, 0xae, 0x24, 0x63, 0x1a, 0xa6, 0x74, 0xc3, 0xbd, 0xb0, 0x44, 0x8d, 0x7f, 0x6e,
  0x98, 0x1d, 0x07, 0xcc, 0xa3, 0x5d, 0x07, 0xc0, 0xaf, 0xcb, 0xca, 0x27, 0xd4, 0xc4, 0x3d, 0xbd,
  0xbe, 0xf8, 0xf9, 0x7c, 0x07, 0xbb, 0x1d, 0xbc, 0x0a, 0x3e, 0x18, 0x15, 0xb5, 0x3a, 0xf3, 0xe6,
  0x8d, 0xf2, 0x71, 0xa3, 0xb6, 0x92, 0x3b, 0x7f, 0xbf, 0x4c, 0x5b, 0xae, 0x47, 0x48, 0x09, 0x3d,
  0x5c, 0x65, 0x76, 0x88, 0x93, 0x48, 0x93, 0xc7, 0xfd, 0x6f, 0xc6, 0x72, 0xdb, 0x34, 0xdb, 0x7a,
  0x7c, 0x7e, 0xff, 0xfe, 0xf2, 0xe2, 0x13, 0x28, 0x52, 0xd9, 0xb4, 0x0b, 0xa4, 0xc2, 0xa0, 0x8f,
  0x40, 0xb5, 0x6a, 0x6c, 0x2a, 0x12, 0xa4, 0x36, 0xec, 0xb4, 0x38, 0x88, 0xd4, 0xca, 0x67, 0xdb,
  0x07, 0x36, 0xf6, 0x76, 0xf8, 0xd8, 0xa7, 0x9a, 0x54, 0xe8, 0x83, 0xf1, 0x9d, 0x0f, 0x2e, 0xd7,
  0xf8, 0xab, 0xfc, 0xff, 0x03, 0x24, 0xa0, 0xb8, 0x75, 0xda, 0x1f, 0x00, 0x00
};


void handleRoot() {
  if (apMode) {
    server.send_P(200, "text/html; charset=utf-8", SETUP_HTML);
    return;
  }
  if (!checkAuth()) return;
  // Authentication and AP-mode checks above remain unchanged. The app asks
  // gzip-only dashboard; the small setup page remains uncompressed.
  server.sendHeader(F("X-Frame-Options"), F("DENY"));
  server.sendHeader(F("ETag"), F("W/\"esg-d8e4da0c74ca761d8118f62e5cd01476eb49f6ffa51c353afe687be8d0f563b8\""));

    server.sendHeader(F("Vary"), F("Accept-Encoding"));

  if (server.header("If-None-Match").equals(F("W/\"esg-d8e4da0c74ca761d8118f62e5cd01476eb49f6ffa51c353afe687be8d0f563b8\""))) {

    server.sendHeader(F("Cache-Control"), F("no-store"));

    server.send(304);

    return;

  }
  server.sendHeader(F("Cache-Control"), F("no-store"));
  if (Esg06::acceptsGzip(server.header("Accept-Encoding"))) {
    server.sendHeader(F("Content-Encoding"), F("gzip"));
    server.send_P(200, PSTR("text/html; charset=utf-8"),
      reinterpret_cast<const char*>(ESG_DASHBOARD_GZIP), sizeof(ESG_DASHBOARD_GZIP));
    return;
  }
  server.send_P(406, PSTR("text/plain"), PSTR("Dashboard requires gzip-capable browser or ESG app"));
}

void handleInfoOptions() {


  server.send(204);
}

static String esgJsonEscape(const String &value) {
  String out;
  out.reserve(value.length() + 8);
  const char hex[] = "0123456789abcdef";
  for (unsigned int i = 0; i < value.length(); ++i) {
    unsigned char c = (unsigned char)value[i];
    if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
    else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
    else { out += (char)c; }
  }
  return out;
}

void handleInfo() {
  // Unauthenticated discovery reveals type only, never live status, identities,
  // network topology, history or heap. Authenticated dashboard retains its API.
  if (!strlen(cfg.dashUsername) || !strlen(cfg.dashPassword) ||
      !(server.authenticate(cfg.dashUsername, cfg.dashPassword) || (!apMode && !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::homeLan(server) && server.authenticate("esg-family", EsgFamily::token())))) {
    server.send(200, "application/json", "{\"deviceType\":\"buzzer\",\"authenticationRequired\":true}");
    return;
  }
  String json = "{";
  // Reserved upfront so the ~30 "+=" concatenations below reuse this one
  // buffer instead of repeatedly reallocating — this handler is hit every
  // ~3 seconds by the dashboard, and the resulting heap churn from dozens
  // of tiny reallocations per call was fragmenting the heap badly enough
  // to crash the device every few minutes. 1800 bytes comfortably covers
  // the worst case (5 sensors + 5 manual sensors + history arrays).
  json.reserve(1800);
  json += "\"name\":\"" + esgJsonEscape(String(cfg.name)) + "\",";
  json += "\"id\":\"" + esgJsonEscape(String(cfg.id)) + "\",";
  json += "\"firmwareVersion\":\"" + String(FIRMWARE_VERSION) + "\",";
  json += "\"persistenceBlocked\":" + String((configRecoveryRequired || configWritesBlocked) ? "true" : "false") + ",";
  json += "\"buildId\":\"" + String(ESG_BUILD_ID) + "\",";
  json += "\"buildRole\":\"buzzer\",";
  json += "\"cpuMHz\":" + String(ESP.getCpuFreqMHz()) + ",";
#if 1
  json += "\"peerAuthMode\":\"provisioned-hmac-candidate\",";
#else
  json += "\"peerAuthMode\":\"unprovisioned-blocked\",";
#endif
  json += "\"freeHeapBytes\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"uptimeSeconds\":" + String(millis() / 1000UL) + ",";
  json += "\"testMode\":" + String(buzzerTestModeActive ? "true" : "false") + ",";
  json += "\"currentMode\":\"" + esgJsonEscape(String(cfg.currentMode)) + "\",";
  json += "\"alarmEventKind\":\"" + String(esgAlarmEventKind) + "\",";
  json += "\"buzzActive\":" + String(buzzActive ? "true" : "false") + ",";
  json += "\"buzzerPaused\":" + String(cfg.buzzerPaused ? "true" : "false") + ",";
  json += "\"estopActive\":" + String(buzzerEStopActive ? "true" : "false") + ",";
  json += "\"oledOn\":" + String("false") + ",";
  json += "\"displaySkin\":0,";
  json += "\"displaySkinName\":\"None\",";
  json += "\"displaySkinCount\":" + String(0) + ",";
  json += "\"telegramConfigured\":" + String(isTelegramConfigured() ? "true" : "false") + ",";
  json += "\"telegramEnabled\":" + String(cfg.telegramEnabled ? "true" : "false") + ",";
  json += "\"telegramPending\":" + String(esgNotifyQueue.count()) + ",";
  json += "\"telegramExpired\":" + String(esgNotifyExpired) + ",";
  json += "\"currentPattern\":" + String(currentPattern) + ",";
  json += "\"lastBuzzSecAgo\":" + String(lastBuzzMillis > 0 ? (long)((millis() - lastBuzzMillis) / 1000) : -1) + ",";
  json += "\"recentCallers\":[";
  {
    bool firstCaller = true;
    for (int i = 0; i < MAX_CALLERS; i++) {
      if (recentCallers[i].ip.length() == 0) continue;
      if (!firstCaller) json += ",";
      firstCaller = false;
      json += "{\"ip\":\"" + esgJsonEscape(recentCallers[i].ip) + "\",\"name\":\"" + esgJsonEscape(recentCallers[i].name) +
              "\",\"id\":\"" + esgJsonEscape(recentCallers[i].id) + "\",\"epoch\":" + String(recentCallers[i].epoch) + "}";
    }
  }
  json += "],";
  json += "\"wifiConnected\":" + String(WiFi.status() == WL_CONNECTED ? "true" : "false") + ",";
  json += "\"currentSsid\":\"" + esgJsonEscape(WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String("--")) + "\",";
  json += "\"dashboardIp\":\"" + (WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString() : String("--")) + "\",";
  json += "\"loginEnabled\":" + String(strlen(cfg.dashUsername) > 0 ? "true" : "false") + ",";
  json += "\"sensors\":[";
  {
    bool first = true;
    for (int i = 0; i < MAX_SENSORS; i++) {
      if (sensors[i].ip.length() == 0) continue;
      if (!first) json += ",";
      first = false;
      json += "{";
      json += "\"ip\":\"" + esgJsonEscape(sensors[i].ip) + "\",";
      json += "\"name\":\"" + esgJsonEscape(sensors[i].name) + "\",";
      json += "\"id\":\"" + esgJsonEscape(sensors[i].id) + "\",";
      json += "\"shortPattern\":" + String(sensors[i].shortPattern) + ",";
      json += "\"shortSec\":" + String(sensors[i].shortSec) + ",";
      json += "\"longPattern\":" + String(sensors[i].longPattern) + ",";
      json += "\"longSec\":" + String(sensors[i].longSec) + ",";
      json += "\"thresholdSec\":" + String(sensors[i].thresholdSec) + ",";
      json += "\"lastAnnounceSecAgo\":" + String(sensors[i].lastAnnounceMillis > 0 ? (long)((millis() - sensors[i].lastAnnounceMillis) / 1000) : -1);
      json += "}";
    }
  }
  json += "],";
  json += "\"manualSensors\":[";
  {
    bool first = true;
    for (int i = 0; i < MAX_MANUAL_SENSORS; i++) {
      if (strlen(cfg.manualSensors[i].ip) == 0) continue;
      if (!first) json += ",";
      first = false;
      json += "{\"ip\":\"" + esgJsonEscape(String(cfg.manualSensors[i].ip)) + "\"}";
    }
  }
  json += "],";

  // Diagnostics
  json += "\"sessionStartEpoch\":" + String((long)cfg.sessionStartEpoch) + ",";
  {
    String hs = "[", he = "[";
    int count = cfg.historyCount;
    int shown = (count < 5) ? count : 5;
    for (int n = 0; n < shown; n++) {
      int idx = ((count - 1 - n) % 5 + 5) % 5;
      if (n > 0) { hs += ","; he += ","; }
      hs += String((long)cfg.historyStart[idx]);
      he += String((long)cfg.historyEnd[idx]);
    }
    hs += "]"; he += "]";
    json += "\"historyStart\":" + hs + ",";
    json += "\"historyEnd\":" + he + ",";
  }
  {
    String wh = "[";
    int count = cfg.wifiReconnectCount;
    int shown = (count < 5) ? count : 5;
    for (int n = 0; n < shown; n++) {
      int idx = ((count - 1 - n) % 5 + 5) % 5;
      if (n > 0) wh += ",";
      wh += String((long)cfg.wifiReconnectLog[idx]);
    }
    wh += "]";
    json += "\"wifiHistory\":" + wh;
  }
  json += "}";
  server.send(200, "application/json", json);
}

void handleSetInfo() {
  if (!checkAuth()) return;
  for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="name" && arg!="id") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!server.hasArg("name") || !server.hasArg("id")) {
    server.send(400, "text/plain", "Missing fields"); return;
  }
  String n = server.arg("name");
  String i = server.arg("id");
  if (!Esg17::cleanText(n) || !Esg17::cleanText(i) || n.length() == 0 || n.length() >= sizeof(cfg.name) || i.length()==0 || i.length() >= sizeof(cfg.id)) {
    server.send(400, "text/plain", "Invalid"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  n.toCharArray(cfg.name, sizeof(cfg.name));
  i.toCharArray(cfg.id, sizeof(cfg.id));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  Serial.println("[CONFIG] Identity updated via dashboard.");
  server.send(200, "text/plain", "OK");
}

// --- Telegram config endpoints (added BZ06) — same request shape as
// the Sensor Unit's /settelegram, so the app's existing "push this bot
// token/chat ID to every selected device" flow works against both
// device types without any per-type branching.
static bool esg08Clean(const String &v) {
  for (unsigned i=0;i<v.length();++i) { const unsigned char c=v[i]; if(c<32 || c==127) return false; }
  return true;
}
void handleSetTelegram() {
  if (!checkAuth()) return;
  for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="token" && arg!="chatid") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!server.hasArg("token") || !server.hasArg("chatid")) {
    server.send(400, "text/plain", "Missing fields"); return;
  }
  String token = server.arg("token");
  String chatid = server.arg("chatid");
  if (!esg08Clean(token) || !esg08Clean(chatid) || chatid.length()==0 || token.length() == 0 || token.length() >= sizeof(cfg.telegramBotToken) ||
      chatid.length() >= sizeof(cfg.telegramChatId)) {
    server.send(400, "text/plain", "Too long"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  token.toCharArray(cfg.telegramBotToken, sizeof(cfg.telegramBotToken));
  chatid.toCharArray(cfg.telegramChatId, sizeof(cfg.telegramChatId));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
  sendTelegramMessage("✅ Telegram Bot Configuration Updated\n\nThis message confirms the new token/chat ID works.");
}

void handleRemoveTelegram() {
  if (!checkAuth()) return;
  // Clear credentials only after verified persistence; no speculative disconnect notification.
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  cfg.telegramBotToken[0] = '\0';
  cfg.telegramChatId[0] = '\0';
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}

// POST /mute, /unmute — same route names as the Sensor Unit's own
// Telegram mute endpoints, so the app's existing DeviceApiService
// calls work against both device types unchanged.
void handleMuteTelegram() {
  if (!checkAuth()) return;
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  cfg.telegramEnabled = false;
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}
void handleUnmuteTelegram() {
  if (!checkAuth()) return;
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  cfg.telegramEnabled = true;
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}
void handleTestModeOn() {
  if (!checkAuth()) return;
  buzzerTestModeActive = true;
  server.send(200, "text/plain", "OK");
}
void handleTestModeOff() {
  if (!checkAuth()) return;
  buzzerTestModeActive = false;
  server.send(200, "text/plain", "OK");
}
void handleIdentify() { if (!checkAuth()) return; server.send(410,"text/plain","Display hardware removed"); }
// Manages the 2 EXTRA Telegram recipients (the primary one is
// configured via the Telegram Bot setup already in place). Mirrors
// the Sensor Unit's /setextrarecipients exactly.
void handleSetExtraRecipients() {
  if (!checkAuth()) return;
  for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="chatid2" && arg!="chatid3") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  String chatid2 = server.hasArg("chatid2") ? server.arg("chatid2") : String(cfg.telegramChatId2);
  String chatid3 = server.hasArg("chatid3") ? server.arg("chatid3") : String(cfg.telegramChatId3);
  if (!esg08Clean(chatid2) || !esg08Clean(chatid3) || chatid2.length() >= sizeof(cfg.telegramChatId2) ||
      chatid3.length() >= sizeof(cfg.telegramChatId3)) {
    server.send(400, "text/plain", "Too long"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  chatid2.toCharArray(cfg.telegramChatId2, sizeof(cfg.telegramChatId2));
  chatid3.toCharArray(cfg.telegramChatId3, sizeof(cfg.telegramChatId3));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK");
}
// Records which mode the app just applied — same purpose as the Sensor
// Unit's /setmode, purely a label for /info to report back later.
void handleApplyMode() {
  if (!checkAuth()) return;
  if (server.args() != 1 || !server.hasArg("value")) { server.send(400,"text/plain","Missing mode"); return; }
  const String value = server.arg("value");
  if (value != "off" && value != "home" && value != "red_alert" && value != "test") { server.send(400,"text/plain","Invalid mode"); return; }
  const bool changed = String(cfg.currentMode) != value;
  const bool paused = value == "off";
  const bool priorPaused=cfg.buzzerPaused;
  char priorMode[sizeof(cfg.currentMode)]; memcpy(priorMode,cfg.currentMode,sizeof(priorMode));
  cfg.buzzerPaused = paused;
  value.toCharArray(cfg.currentMode, sizeof(cfg.currentMode));
  if (!saveConfig()) {
    cfg.buzzerPaused=priorPaused; memcpy(cfg.currentMode,priorMode,sizeof(priorMode));
    server.send(503,"text/plain","Persistence failed; live mode unchanged; recovery required"); return;
  }
  if (paused) { Esg12Buzzer::stop(); buzzActive = false; buzzWasRealTrigger = false; }
  buzzerTestModeActive = value == "test";
  server.send(200,"text/plain","OK");
  if (changed) sendTelegramMessage("Mode Activated: " + value);
}
void handleSetMode() { handleApplyMode(); }

void handleSetWifi() {
  if (apMode) {
#if !1 || !1
    server.send(403,"text/plain","USB provisioning required"); return;
#endif
  }
  if (!checkAuth()) return;
  for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="ssid" && arg!="password") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!server.hasArg("ssid")) { server.send(400, "text/plain", "Missing ssid"); return; }
  String ssid = server.arg("ssid");
  String password = server.arg("password");
  if (!esg08Clean(ssid) || !esg08Clean(password) || ssid.length() == 0 || ssid.length() >= sizeof(cfg.wifiSSID) || password.length() >= sizeof(cfg.wifiPassword)) {
    server.send(400, "text/plain", "Invalid"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  ssid.toCharArray(cfg.wifiSSID, sizeof(cfg.wifiSSID));
  password.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  server.send(200, "text/plain", "OK - restarting");
  delay(400);
  ESP.restart();
}

void handleSetAuth() {
  // Network changes require current per-device login.
  if (!checkAuth()) return;
  for(unsigned i=0;i<server.args();++i) {
    const String arg=server.argName(i);
    if (arg!="username" && arg!="password") { server.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (server.argName(j)==arg) { server.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  String user = server.hasArg("username") ? server.arg("username") : "";
  String pass = server.hasArg("password") ? server.arg("password") : "";
  if (!esg08Clean(user) || !esg08Clean(pass) || user.length() == 0 || pass.length() < 12 || user.length() >= sizeof(cfg.dashUsername) || pass.length() >= sizeof(cfg.dashPassword)) {
    server.send(400, "text/plain", "Too long"); return;
  }
  Esg17::LiveConfigGuard<BuzzerConfig> configGuard(cfg);
  if (!configGuard.ready()) { server.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
  pass.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
  if (!saveConfig()) { server.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  Serial.println(user.length() ? "[CONFIG] Dashboard login enabled." : "[CONFIG] Dashboard login disabled.");
  server.send(200, "text/plain", "OK");
}

void recordShutdownTimestamp() {
  time_t t = time(nullptr);
  if (t > 100000 && cfg.sessionStartEpoch > 0) {
    cfg.lastAliveEpoch = (uint32_t)t;
    if (!saveConfig()) { server.send(503, "text/plain", "Persistence failed; RAM state may have changed"); return; }
  }
}

void handleRestart() {
  if (!checkAuth()) return;
  recordShutdownTimestamp();
  server.send(200, "text/plain", "Restarting");
  delay(300);
  ESP.restart();
}

void handleFactoryReset() {
  if (!checkAuth()) return;
  if (!cfg.buzzerPaused || buzzActive) { server.send(409, "text/plain", "Pause and stop Buzzer before reset"); return; }
  // Notify while the existing bot credentials are still available. The
  // message is a request, not a persistence confirmation.
  sendTelegramMessage("Factory reset requested. Verify persistence and restart on the device.");
  Esg17::LiveConfigGuard<BuzzerConfig> resetGuard(cfg);
  if(!resetGuard.ready()){server.send(503,"text/plain","Insufficient memory; reset not attempted");return;}
  setFactoryConfig();
  if(!saveConfig()){server.send(503,"text/plain","Reset not committed; live configuration restored");return;}
  resetGuard.commit();
  server.send(200, "text/plain", "Reset persisted; restarting");
  delay(300);
  ESP.restart();
}

// ---------------------------------------------------------------------
// Serial commands
// ---------------------------------------------------------------------
#if 1 && __has_include("esg_ota_public_key.h")
#define ESG_MAINTENANCE_ROLE "buzzer"
#include "esg_maintenance_ota.h"
static bool esgMaintenanceSafe() { return !Esg13Direct::enabled() && !Esg14::active() && cfg.buzzerPaused && !buzzActive && !apMode && WiFi.status()==WL_CONNECTED; }
#endif
void checkSerialCommands() {
  if (!Serial.available()) return;
  String line;
  if (!Esg06::readSerialLine(line)) return;
#if __has_include("esg_ota_public_key.h")
  if (line == "OTAIDENTITY") { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); return; }
#endif
  if (line == "STATUS") { EsgRuntime::printStatus(); return; }
  Serial.println(F("Diagnostic only: STATUS or OTAIDENTITY"));
}

// ---------------------------------------------------------------------
// WiFi connect with AP fallback (first-time setup)
// ---------------------------------------------------------------------
bool wifiConnectingMode = false; // true = have saved creds but not connected yet, retrying in background

static void attemptConnect(bool waitAtBoot = false) {
  Serial.print("[WIFI] Connecting to "); Serial.println(cfg.wifiSSID);
  WiFi.persistent(false);
  WiFi.mode(Esg14::active()?WIFI_AP_STA:WIFI_STA);
  const bool esgDhcpEnabled = WiFi.config(IPAddress(0,0,0,0), IPAddress(0,0,0,0), IPAddress(0,0,0,0));
  Serial.printf("[ESG-NET] DHCP configuration: %s\n", esgDhcpEnabled ? "OK" : "FAILED");
  // Disables WiFi modem-sleep power-saving — see the matching comment in
  // the Sensor Unit's wifi.cpp for the full explanation. This is the
  // most likely real fix for the "Buzzer Unit Unreachable" / "Back
  // Online" message pairs arriving a minute or so apart, which usually
  // isn't the Buzzer actually losing power — it's the radio's own
  // power-save mode missing a beacon.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  EsgConnectivity::prepare(cfg.wifiSSID);
  WiFi.setAutoReconnect(!Esg14::active());
  WiFi.begin(cfg.wifiSSID, cfg.wifiPassword);
  unsigned long start = millis();
  while (waitAtBoot && WiFi.status() != WL_CONNECTED && millis() - start < 20000) {
    delay(300);
    Serial.print(".");
  }
  Serial.println();

  if (WiFi.status() == WL_CONNECTED) {
    apMode = false;
    wifiConnectingMode = false;
    Serial.print("[WIFI] Connected. IP: ");
    Serial.println(WiFi.localIP());
    configTime(BUZZ_NTP_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
  } else {
    wifiConnectingMode = true;
    Serial.println("[WIFI] Not connected yet, will keep retrying in the background (no auto-setup-mode).");
  }
}

// Manually switch to setup (Access Point) mode right now — used by
// rapid power-cycle detection and a long-press of the physical button.
// Unlike a failed connection attempt, this is a deliberate request, so
// it's the ONLY thing allowed to actually start the AP.
void forceApMode() {
  if(Esg14::active()){WiFi.softAPdisconnect(true);Esg14::active()=false;}
  esg14RouterLoss=Esg14Policy::Loss();esg14LeaseSeen=false;
  if(Esg13Direct::enabled()){Serial.println(F("[DIRECT BENCH] Setup AP disabled; restore normal firmware for setup"));return;}
  Serial.println("[WIFI] Manual override — starting setup (Access Point) mode.");
  apMode = true;
  wifiConnectingMode = false;
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  const String setupSsid = String(AP_SSID) + "-" + String(ESP.getChipId(), HEX);
  if (!WiFi.softAP(setupSsid.c_str(), AP_PASSWORD)) {
    apMode = false;
    wifiConnectingMode = true;
    Serial.println("[WIFI] Setup AP start failed; restart to retry");
    return;
  }
  EsgSetupCode::begin();
  Serial.println(F("[SETUP] App claim available for 10 minutes on unconfigured device"));
  Serial.print("[WIFI] Setup mode. Connect to '");
  Serial.print(setupSsid);
  Serial.print("' then browse to: ");
  Serial.println(WiFi.softAPIP());
}

// ---------------------------------------------------------------------
// Rapid power-cycle detection — lets you manually force setup (Access
// Point) mode with NO USB, just the physical power connection: unplug/
// replug power 3 times quickly. Does NOT use RTC memory (it does not
// survive a genuine power loss on ESP8266 — only resets/deep-sleep
// while VCC stays up). Uses a dedicated flash address well past the
// main BuzzerConfig region (BUZZ_EEPROM_SIZE=700) so it never collides.
//
// Logic: every boot increments a counter. If the device stays powered
// continuously for 10s without another reboot, the counter resets to
// 0 — a normal boot (or an occasional power blip) always clears it
// long before it could reach the trigger count. Only a deliberate
// rapid unplug-replug sequence racks it up to 3.
// ---------------------------------------------------------------------





void connectWifi() {
  if (strlen(cfg.wifiSSID) == 0) {
    // Truly nothing to retry with, legitimate brand-new-device case.
    Serial.println("[WIFI] No saved WiFi, going to setup mode.");
    forceApMode();
    return;
  }
  attemptConnect(false); // Start the server and local loop without the 20-second router wait.
}

// Call every loop() iteration. Keeps retrying the saved network forever
// while disconnected — NEVER automatically falls back to AP mode (a
// device running on an inverter may need to wait out a multi-hour power
// cut before the router itself comes back).
#define WIFI_RETRY_INTERVAL_MS 30000UL
void retryWifiIfNeeded() {
#if 1 && 1
  if(!apMode && cfg.wifiSSID[0] && EsgPeer::keyCount()==1) {
    const uint32_t now=millis();const bool lease=EsgConnectivity::hasLease() && WiFi.SSID()==cfg.wifiSSID;
    if(Esg14::active()) {
      if(lease){
        if(!esg14LeaseSeen){esg14LeaseSeen=true;esg14LeaseAt=now;}
        if(Esg14Policy::canDropAP(Esg14Policy::elapsed(now,esg14LeaseAt,Esg14Policy::stableMs),buzzActive,WiFi.softAPgetStationNum())){
          WiFi.softAPdisconnect(true);WiFi.mode(WIFI_STA);WiFi.setAutoReconnect(true);Esg14::active()=false;esg14RouterLoss=Esg14Policy::Loss();
          Serial.println(F("[HANDOVER] Router recovered; private AP retired"));
        }
      }else esg14LeaseSeen=false;
      // While sounding, do not initiate a router association which may retune the radio.
      if(!lease && buzzActive)return;
    } else if(esg14RouterLoss.due(now,lease) && !EsgConnectivity::state().scanning && Esg14Policy::elapsed(now,esg14ApAttempt,Esg14Policy::outageMs)) {
      esg14ApAttempt=now;
      if(Esg14::startAP(EsgPeer::keyAt(0))){Esg14::active()=true;esg14LeaseSeen=false;Serial.println(F("[HANDOVER] Private peer AP started; station recovery retained"));}
    }
  }
#endif
  if (apMode) return; // manual override — never auto-leave this
  if (!wifiConnectingMode && !EsgConnectivity::hasLease()) {
    wifiConnectingMode = true; // was connected, just dropped
    Serial.println("[WIFI] Connection dropped — will retry.");
  }
  if (EsgConnectivity::hasLease()) {
    if (wifiConnectingMode) {
      wifiConnectingMode = false;
      configTime(BUZZ_NTP_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
    }
    return;
  }
  if (!wifiConnectingMode) return; // still connected, nothing to do
  if (strlen(cfg.wifiSSID) == 0) return;

  if (!EsgConnectivity::shouldRetryStation()) return;
  Serial.println("[WIFI] Retrying connection...");
  attemptConnect();
}

void logWifiEvent() {
  time_t t = time(nullptr);
  if (t <= 100000) return; // only log once time is meaningful
  int idx = cfg.wifiReconnectCount % 5;
  cfg.wifiReconnectLog[idx] = (uint32_t)t;
  cfg.wifiReconnectCount++;
  saveConfig();
}

// ---------------------------------------------------------------------
// Optional locally provisioned public key. No private key belongs in firmware.
#if __has_include("esg_ota_public_key.h")
#include "esg_ota_public_key.h"
#include <Updater.h>
#include <WiFiClientSecureBearSSL.h>
static BearSSL::PublicKey esgOtaKey(ESG_OTA_PUBLIC_KEY);
static BearSSL::HashSHA256 esgOtaHash;
static BearSSL::SigningVerifier esgOtaVerifier(&esgOtaKey);
#endif

void setup() {
#if __has_include("esg_ota_public_key.h")
  Update.installSignature(&esgOtaHash, &esgOtaVerifier);
#endif
  digitalWrite(PIN_BUZZER, LOW);
  pinMode(PIN_BUZZER, OUTPUT);
  static_assert(PIN_BUZZER<16,"Buzzer output must be GPIO0..15");
  Esg12Buzzer::begin(PIN_BUZZER);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Serial.begin(115200);
  delay(200);
  if(!EsgRuntime::begin()){
    Esg12Buzzer::stop(); Serial.println(F("[RECOVERY] Identity unavailable")); return;
  }
  Serial.printf("[ESG-BUILD] %s buzzer CPU=%u MHz\n", ESG_BUILD_ID, ESP.getCpuFreqMHz());
  EEPROM.begin(BUZZ_EEPROM_SIZE);
  loadConfig();
  if(configRecoveryRequired) {
    Serial.println(F("[RECOVERY] Buzzer output disabled; USB backup/restore required")); return;
  }

  // Push previous session into uptime history before starting a new one.
  if (cfg.sessionStartEpoch > 0 && cfg.lastAliveEpoch >= cfg.sessionStartEpoch) {
    int idx = cfg.historyCount % 5;
    cfg.historyStart[idx] = cfg.sessionStartEpoch;
    cfg.historyEnd[idx] = cfg.lastAliveEpoch;
    cfg.historyCount++;
    Serial.println("[MAIN] Recorded previous session into uptime history.");
  }
  cfg.sessionStartEpoch = 0; // set once NTP syncs this session
  if(!saveConfig()) Serial.println(F("[STORAGE] Boot history save failed"));

  if (Esg13Direct::enabled()) {
    // No normal dashboard, enrollment, OTA or administrative routes are registered.
    apMode=false;wifiConnectingMode=false;
    const uint8_t *peer=EsgPeer::keyCount()==1?EsgPeer::keyAt(0):nullptr;
    if(!Esg13Direct::accessPoint(peer)){Serial.println(F("[DIRECT BENCH] AP rejected; restart after checking provisioning"));return;}
    server.collectHeaders("X-ESG-Nonce","X-ESG-Mac");
    server.on("/peer/challenge",HTTP_GET,esgPeerChallenge);
    server.on("/trigger",HTTP_GET,handleTrigger);
    server.on("/pulse",HTTP_GET,handlePulse);
    server.on("/test",HTTP_GET,handleTest);
    server.on("/stop",HTTP_GET,handleStop);
    server.on("/announce",HTTP_GET,handleAnnounce);
    if(EsgRuntime::privateKey()->isEC()) server.getServer().setECCert(EsgRuntime::certificate(),BR_KEYTYPE_EC,EsgRuntime::privateKey());
    else server.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
    server.getServer().setCache(&esgLanTlsSessions);
    server.getServer().setBufferSizes(4421,1109);
    server.begin();esg13DirectReady=true;
    Serial.println(F("[DIRECT BENCH] Private peer HTTPS AP ready; Internet/setup/OTA unavailable"));
    return;
  }
  connectWifi();
  if (!apMode) logWifiEvent(); // initial connect counts as an event too


#if 1
#if 1
  // Fresh or physically requested AP provisioning. No factory login and no HTTP fallback.
  server.on("/pair/family", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    if ((apMode) || Esg13Direct::enabled() || Esg14::active() || !cfg.wifiSSID[0] || !cfg.dashUsername[0] || !cfg.dashPassword[0] ||
        !EsgFamily::homeLan(server) || server.args()!=1 || server.arg("mode")!="local" ||
        !Esg06::mutationAllowed(server,WiFi.localIP().toString())) {
      server.send(403,"text/plain","Home LAN required"); return;
    }
    server.sendHeader("Cache-Control","no-store");
    server.send(200,"text/plain",String("buzzer:esg-family:")+EsgFamily::token());
  });
  server.on("/pair/enroll", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    if (!(apMode)) { server.send(403, "text/plain", "Setup AP required"); return; }
    // The one-time code is checked only inside the private HTTPS server.
    if (cfg.wifiSSID[0] != 0 || server.args() != 1 || server.arg("code") != "auto" || server.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(server,WiFi.softAPIP().toString()) || !EsgSetupCode::claim(server.client().remoteIP())) {
      server.send(403, "text/plain", "Setup claim rejected or expired"); return;
    }
    const char hexDigits[] = "0123456789abcdef";
    String key;
    if (!key.reserve(64)) { server.send(503, "text/plain", "Enrollment unavailable"); return; }
    for (size_t i = 0; i < sizeof(EsgRuntime::identityKey); ++i) {
      const uint8_t value = EsgRuntime::identityKey[i];
      key += hexDigits[value >> 4]; key += hexDigits[value & 15];
    }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", String("buzzer:") + key);
  });
  server.on("/pair/wifi-scan", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    if (!(apMode) || WiFi.status() == WL_CONNECTED) { server.send(403, "text/plain", "setup only"); return; }
    server.sendHeader("Cache-Control", "no-store");
    if (!EsgConnectivity::requestSetupScan()) { server.send(202, "text/plain", "pending"); return; }
    server.send(200, "text/plain", EsgConnectivity::setupScanText());
  });
  server.on("/pair/setup", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    Serial.printf("[TLS] Buzzer setup GET reached; heap=%lu; maxblock=%lu\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
    if (!(apMode)) { server.send(403, "text/plain", "Setup AP required"); return; }
    const String epoch = EsgIdentity::bootEpoch();
    server.sendHeader("Cache-Control", "no-store");
    server.send(epoch.length() == 32 ? 200 : 503, "text/plain", epoch);
  });
  server.on("/pair/setup", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    static bool committed = false;
    if (committed || !(apMode) || cfg.wifiSSID[0] != 0 || server.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(server,WiFi.softAPIP().toString()) || !EsgSetupCode::claimActive(server.client().remoteIP())) { server.send(403, "text/plain", "Setup AP required"); return; }
    if (server.args() != 7 || !server.hasArg("ssid") || !server.hasArg("wifiPassword") ||
        !server.hasArg("username") || !server.hasArg("loginPassword") || !server.hasArg("name") ||
        !server.hasArg("epoch") || !server.hasArg("mac")) { server.send(400, "text/plain", "Invalid setup fields"); return; }
    const String ssid = server.arg("ssid"), wifiPass = server.arg("wifiPassword");
    const String user = server.arg("username"), login = server.arg("loginPassword"), name = server.arg("name");
    const String epoch = server.arg("epoch");
    auto clean = [](const String &value) {
      for (size_t i = 0; i < value.length(); ++i) {
        const uint8_t c = (uint8_t)value[i];
        if (c < 32 || c == 127) return false;
      }
      return true;
    };
    if (ssid.length() == 0 || ssid.length() >= sizeof(cfg.wifiSSID) || wifiPass.length() >= sizeof(cfg.wifiPassword) ||
        user.length() == 0 || user.length() >= sizeof(cfg.dashUsername) || user.indexOf(':') >= 0 ||
        login.length() < 12 || login.length() >= sizeof(cfg.dashPassword) || name.length() == 0 || name.length() >= sizeof(cfg.name) ||
        !clean(ssid) || !clean(wifiPass) || !clean(user) || !clean(login) || !clean(name)) {
      server.send(400, "text/plain", "Invalid setup values"); return;
    }
    if (!EsgIdentity::validNonce(epoch) || epoch != EsgIdentity::bootEpoch()) { server.send(403, "text/plain", "Expired setup challenge"); return; }
    auto field = [](const String &value) { return String(value.length()) + ":" + value; };
    const String message = String("esg-setup-v1:buzzer:") + epoch + field(ssid) + field(wifiPass) + field(user) + field(login) + field(name);
    if (!EsgIdentity::equalMac(server.arg("mac"), EsgIdentity::sign(message))) { server.send(403, "text/plain", "Setup authentication failed"); return; }
    Esg17::LiveConfigGuard<BuzzerConfig> setupGuard(cfg);
    if (!setupGuard.ready()) { server.send(503,"text/plain","Setup memory unavailable"); return; }
    ssid.toCharArray(cfg.wifiSSID, sizeof(cfg.wifiSSID));
    wifiPass.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
    user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
    login.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
    name.toCharArray(cfg.name, sizeof(cfg.name));
    if (!saveConfig()) { server.send(503, "text/plain", "Setup persistence failed"); return; }
    setupGuard.commit();
    committed = true;
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", "Setup persisted; restarting");
    delay(500);
    ESP.restart();
  });
#endif
  server.on("/pair/proof", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    String proof = EsgIdentity::proof("buzzer", server.arg("nonce"));
    if (server.args() != 1 || proof.length() != 64) { server.send(400, "text/plain", "Invalid challenge"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", proof);
  });
#endif
#if 1
  server.on("/pair/alarm", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    String n = server.arg("nonce");
    if (server.args() != 2 || !EsgIdentity::validNonce(n) || !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-alarm-query-v1:buzzer:" + n))) { server.send(403, "text/plain", "Authentication required"); return; }
    String active = (buzzActive && buzzWasRealTrigger) ? "1" : "0";
    String count = String((uint32_t)(esgAlarmSequence));
    String proof = EsgIdentity::alarmProof("buzzer", n, active, count);
    if (proof.length() != 64) { server.send(503, "text/plain", "Proof unavailable"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", active + "|" + count + "|" + proof);
  });
#endif
#if 1
  server.on("/pair/alarm/v2", HTTP_GET, []() { if(!esg14AdminAllowed())return;
    const String n = server.arg("nonce");
    if (server.args() != 2 || !EsgIdentity::validNonce(n) ||
        !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-alarm-query-v2:buzzer:" + n))) {
      server.send(403, "text/plain", "Authentication required"); return;
    }
    const String epoch = EsgIdentity::bootEpoch();
    const String active = (buzzActive && buzzWasRealTrigger) ? "1" : "0";
    const String count = String((uint32_t)(esgAlarmSequence));
    const String proof = EsgIdentity::sign("esg-alarm-v2:buzzer:" + n + ":" + epoch + ":" + active + ":" + count);
    if (epoch.length() != 32 || proof.length() != 64) { server.send(503, "text/plain", "Proof unavailable"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", epoch + "|" + active + "|" + count + "|" + proof);
  });
#endif
#if 1
  server.on("/pair/control/challenge", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    const String client = server.arg("client");
    if (server.args() != 2 || !EsgIdentity::validNonce(client) ||
        !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-control-challenge-v1:buzzer:" + client))) {
      server.send(403, "text/plain", "Authentication required"); return;
    }
    if (esgControlNonce.length() && millis() - esgControlAt < 8000UL) { server.send(409, "text/plain", "Challenge busy"); return; }
    uint8_t raw[16]; ESP.random(raw, sizeof(raw));
    const char hex[] = "0123456789abcdef";
    esgControlNonce = "";
    if (!esgControlNonce.reserve(32)) { server.send(503, "text/plain", "Nonce unavailable"); return; }
    for (size_t i=0; i<sizeof(raw); ++i) { esgControlNonce += hex[raw[i]>>4]; esgControlNonce += hex[raw[i]&15]; }
    esgControlAt = millis();
    const String proof = EsgIdentity::sign("esg-control-server-v1:buzzer:" + client + ":" + esgControlNonce);
    if (proof.length() != 64) { esgControlNonce = ""; server.send(503, "text/plain", "Proof unavailable"); return; }
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "text/plain", esgControlNonce + "|" + proof);
  });
  server.on("/pair/control", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    const String action = server.arg("action");
    const String silent = server.arg("quiet");
    const String nonce = server.arg("nonce");
    if (server.args() != 4 || (action != "pause" && action != "resume") || (silent != "0" && silent != "1") ||
        !EsgIdentity::validNonce(nonce) || nonce != esgControlNonce || millis() - esgControlAt >= 8000UL ||
        !EsgIdentity::equalMac(server.arg("proof"), EsgIdentity::sign("esg-control-request-v1:buzzer:" + nonce + ":" + action + ":" + silent))) {
      server.send(403, "text/plain", "Authentication required"); return;
    }
    esgControlNonce = "";
    esgControlRequestNonce = nonce; esgControlAction = action; esgControlSilent = silent == "1";
    esgControlAuthorized = true;
    if (action == "pause") handlePause(); else if (action == "resume") handleResume(); else {}
    esgControlAuthorized = false; esgControlRequestNonce = ""; esgControlAction = "";
  });
#endif
  server.on("/", HTTP_GET, [](){if(!esg14AdminAllowed())return; handleRoot();});
  server.collectHeaders("X-ESG-Nonce", "X-ESG-Mac", "Accept-Encoding", "If-None-Match", "Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
#if 1
  server.on("/peer/challenge", HTTP_GET, esgPeerChallenge);
#endif
  server.on("/trigger", HTTP_GET, handleTrigger);
  server.on("/test", HTTP_GET, handleTest);
  server.on("/test", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleTest();});
  server.on("/pulse", HTTP_GET, handlePulse);
  server.on("/stop", HTTP_GET, handleStop);
  server.on("/stop", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleStop();});
  server.on("/info", HTTP_GET, [](){if(!esg14AdminAllowed())return; handleInfo();});
  server.on("/info", HTTP_OPTIONS, [](){if(!esg14AdminAllowed())return; handleInfoOptions();});
  server.on("/setinfo", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetInfo();});
  server.on("/setwifi", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetWifi();});
  server.on("/setauth", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetAuth();});
  server.on("/announce", HTTP_GET, handleAnnounce);
  server.on("/addsensor", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleAddSensor();});
  server.on("/removesensor", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleRemoveSensor();});
  server.on("/pause", HTTP_POST, [](){if(!esg14AdminAllowed())return; handlePause();});
  server.on("/resume", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleResume();});
  server.on("/settelegram", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetTelegram();});
  server.on("/removetelegram", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleRemoveTelegram();});
  server.on("/mute", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleMuteTelegram();});
  server.on("/testmode/on", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleTestModeOn();});
  server.on("/testmode/off", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleTestModeOff();});
  server.on("/applymode", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleApplyMode();});
  server.on("/setmode", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetMode();});
  server.on("/setextrarecipients", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetExtraRecipients();});
  server.on("/identify", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleIdentify();});
  server.on("/unmute", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleUnmuteTelegram();});
  server.on("/estop/toggle", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleEstopToggle();});
  server.on("/oled/on", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleOledOn();});
  server.on("/oled/off", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleOledOff();});
  server.on("/restart", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleRestart();});
  server.on("/factoryreset", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleFactoryReset();});

  // Unsigned network OTA blocked; wired service recovery only until signing is provisioned.
  server.on("/pair/peer", HTTP_POST, [](){
    if(!checkAuth())return;
    if(!(!buzzActive && !apMode && cfg.buzzerPaused && WiFi.status()==WL_CONNECTED && !Esg14::active() && !Esg13Direct::enabled())){server.send(409,"text/plain","Disarm or pause before linking");return;}
    if(server.args()!=2||!server.hasArg("key")||!server.hasArg("publicKey")){server.send(400,"text/plain","Invalid peer fields");return;}
    const String keyText=server.arg("key"),pubText=server.arg("publicKey");
    if(keyText.length()!=64||pubText.length()>1024||pubText.length()%2 ||pubText.length()!=0){server.send(400,"text/plain","Invalid key size");return;}
    auto hex=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    uint8_t peerKey[32];
    auto decode=[&](const String &s,uint8_t *out)->bool{for(unsigned i=0;i<s.length()/2;++i){int a=hex(s[2*i]),b=hex(s[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t((a<<4)|b);}return true;};
    if(!decode(keyText,peerKey)){server.send(400,"text/plain","Invalid key encoding");return;}
    int slot=EsgRuntime::appendPeer(peerKey,nullptr,0);memset(peerKey,0,sizeof(peerKey));
    if(slot<1){server.send(409,"text/plain","Peer rejected or storage unavailable");return;}
    server.sendHeader("Cache-Control","no-store");server.send(200,"text/plain",String("PEER_SAVED_REBOOT_REQUIRED:")+slot);
  });
  server.on("/update", HTTP_ANY, []() { if(!esg14AdminAllowed())return; server.send(503, "text/plain", "Legacy OTA disabled"); });
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::registerRoute(server, [](){ return esgMaintenanceSafe(); }, [](){
    return (server.method()==HTTP_GET || Esg06::mutationAllowed(server,server.client().localIP().toString())) &&
      strlen(cfg.dashUsername) && strlen(cfg.dashPassword) && server.authenticate(cfg.dashUsername,cfg.dashPassword);
  });
#endif
#if 1
  if(EsgRuntime::privateKey()->isEC()) server.getServer().setECCert(EsgRuntime::certificate(),BR_KEYTYPE_EC,EsgRuntime::privateKey());
  else server.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
  server.getServer().setCache(&esgLanTlsSessions);
  // Setup requests are short. Reserve enough space for normal TLS ClientHello
  // and provisioning records while leaving heap for BearSSL RSA handshake.
  // Keep full default buffers on the normal LAN dashboard/OTA path.
  const bool setupAtBoot = (apMode);
  // ESG-TLS-LAN-v1: reuse the existing setup buffer profile on both AP and LAN.
  server.getServer().setBufferSizes(4096 + 325, 1024 + 85);
  Serial.printf("[ESG-TLS] rx=4421 tx=1109 mode=%s heap=%lu maxblock=%lu\n",
      setupAtBoot ? "AP" : "LAN",
      static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
  Serial.printf("[TLS] Buzzer RSA key=%s; setup buffers=%s; heap=%lu; maxblock=%lu\n",
                EsgRuntime::privateKey()->isRSA() ? "YES" : "NO", setupAtBoot ? "reduced" : "reduced",
                (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
#endif
  server.begin();
#if 1
  Serial.println("[WEB] HTTPS server started on port 443 (TLS setup fix v1).");
#else
  Serial.println("[WEB] HTTP development server started on port 80.");
#endif
  Serial.println("[MAIN] Commands: RESETLOGIN");

}

// V2 authenticated fresh-address response; V1 broadcast retained only for old Sensors.
#if 1 && 1
static void answerPeerDiscovery() {
  static WiFiUDP discovery;
  static bool started=false, tried=false, replied=false;
  static uint32_t tryAt=0, replyAt=0;
  static IPAddress previousIp, previousMask;
  if (apMode || !EsgConnectivity::hasLease()) {
    if (started) discovery.stop();
    started=false; tried=false; replied=false; return;
  }
  const IPAddress own=WiFi.localIP(), mask=WiFi.subnetMask();
  if (own!=previousIp || mask!=previousMask) {
    if (started) discovery.stop();
    started=false; tried=false; replied=false; previousIp=own; previousMask=mask;
  }
  const uint32_t now=millis();
  if (!started) {
    if (tried && Esg07::elapsed(now,tryAt)<3000UL) return;
    tried=true; tryAt=now; started=discovery.begin(42172)!=0;
  }
  if (!started) return;
  const int size=discovery.parsePacket();
  if (size<=0) return;
  char buffer[160];
  if (size>=(int)sizeof(buffer)) { while (discovery.available()) discovery.read(); return; }
  const int count=discovery.read(reinterpret_cast<uint8_t*>(buffer),size);
  const IPAddress source=discovery.remoteIP();
  if (count!=size || discovery.remotePort()!=42173 ||
      !Esg07::onLink(static_cast<uint32_t>(source),static_cast<uint32_t>(own),static_cast<uint32_t>(mask)) ||
      (replied && Esg07::elapsed(now,replyAt)<200UL) || ESP.getFreeHeap()<10000UL) return;
  buffer[count]=0;
  const String packet(buffer), prefix="esg-peer-find-v2:";
  if (!packet.startsWith(prefix) || packet.length()<prefix.length()+32+1+7+65) return;
  const String nonce=packet.substring(prefix.length(),prefix.length()+32);
  if (!EsgPeer::isHex(nonce,32)) return;
  const String query=prefix+nonce+":"+source.toString();
  if (packet.length()!=query.length()+65 || !packet.startsWith(query+"|")) return;
  const int key=EsgPeer::matchingKey(query,packet.substring(query.length()+1));
  if (key<0) return;
  const String message=String("esg-peer-found-v2:")+nonce+":"+source.toString()+":"+own.toString();
  const String proof=EsgPeer::macFor(key,message);
  if (!EsgPeer::isHex(proof,64)) return;
  const String response=message+"|"+proof;
  replied=true; replyAt=now;
  if (discovery.beginPacket(source,42173)) {
    discovery.write(reinterpret_cast<const uint8_t*>(response.c_str()),response.length());
    discovery.endPacket();
  }
}
#endif

#if 1 && 1
static void announcePeerAddress() {
  static WiFiUDP discovery;
  static unsigned long lastSent = 0;
  if (apMode || WiFi.status() != WL_CONNECTED || millis()-lastSent < 3000UL) return;
  lastSent = millis();
  const String address = WiFi.localIP().toString();
  const String payload = "esg-peer-address-v1:" + address;
  const String packet = payload + "|" + EsgPeer::mac(payload);
  if (discovery.beginPacket(IPAddress(255,255,255,255), 42173)) {
    discovery.write(reinterpret_cast<const uint8_t*>(packet.c_str()), packet.length());
    discovery.endPacket();
  }
  discovery.stop();
}
#endif

void loop() {
  if(!EsgRuntime::ready()){Esg12Buzzer::stop();EsgRuntime::service();return;}
  if(configRecoveryRequired) {
    Esg12Buzzer::stop();
    String command;
    if(Esg06::readSerialLine(command)) {
      if(command=="RECOVERY_STATUS") Serial.println(F("CONFIG_INVALID BUZZER_DISABLED NO_WRITES"));
      else if(command=="RECOVERY_REBOOT") ESP.restart();
      else {
        uint8_t version=0; String tag;
        if(Esg06::migrationCommand(command,version,tag)) {
          const bool ok=migratePhysicalBuzzer(version,tag.c_str());
          Serial.println(ok?F("MIGRATION_COMMITTED_REBOOT_REQUIRED"):F("MIGRATION_REJECTED_NO_CONFIRMED_COMMIT"));
        } else Serial.println(F("Physical recovery only: RECOVERY_MIGRATE_V<number>:<verified old tag>"));
      }
    }
    delay(10); return;
  }
  updateBuzzer();
  checkButton();
  checkEstopAutoResume();
  if(Esg13Direct::enabled()) {

    if(esg13DirectReady && WiFi.getMode()==WIFI_AP && static_cast<uint32_t>(WiFi.softAPIP())!=0) server.handleClient();
    updateBuzzer(); checkButton(); checkEstopAutoResume(); checkSerialCommands();
    const uint8_t expired=esgNotifyQueue.expire(millis());
    if(expired)esgNotifyExpired=UINT32_MAX-esgNotifyExpired<expired?UINT32_MAX:esgNotifyExpired+expired;
    yield();return;
  }
  retryWifiIfNeeded();             // Keeps trying the saved network forever if disconnected — never auto-AP


#if 1
  // Log setup heap health, not credentials. A route log confirms HTTP
  // was reached; idle logging alone does not prove successful TLS.
  static unsigned long lastTlsHeapLog = 0;
  if ((apMode) && millis() - lastTlsHeapLog >= 5000UL) {
    lastTlsHeapLog = millis();
    Serial.printf("[TLS] Buzzer setup idle; heap=%lu; maxblock=%lu; frag=%u%%\n",
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize(),
                  (unsigned int)ESP.getHeapFragmentation());
  }
#endif
  // ESG network recovery: rebind on interface/IP transition, never downgrade TLS.
  {
    static bool esgSeenInterface = false;
    static uint8_t esgPreviousInterface = 0;
    static uint32_t esgPreviousAddress = 0;
    static uint32_t esg14PreviousStation=0;
    static unsigned long esgLastNetLog = 0;
    const bool esgAp = (apMode || Esg14::active());
    const IPAddress esgIp = esgAp ? WiFi.softAPIP() : WiFi.localIP();
    const uint32_t esgAddress = static_cast<uint32_t>(esgIp);
    const uint8_t esgInterface = esgAp ? (esgAddress ? 1 : 0) :
        ((WiFi.status() == WL_CONNECTED && esgAddress != 0) ? 2 : 0);
    const uint32_t esgActiveAddress = esgInterface ? esgAddress : 0;
    const uint32_t esg14Station=EsgConnectivity::hasLease()?static_cast<uint32_t>(WiFi.localIP()):0;
    if (!esgSeenInterface || esgInterface != esgPreviousInterface || esgActiveAddress != esgPreviousAddress || esg14Station!=esg14PreviousStation) {
      esg14PreviousStation=esg14Station;
      esgSeenInterface = true;
      esgPreviousInterface = esgInterface;
      esgPreviousAddress = esgActiveAddress;
      {
        // begin() closes the old listener and reopens on the configured port.
        // Do not call the application route registration routine again.
        server.stop();
        if (esgInterface != 0) server.begin();
      }
      Serial.printf("[ESG-NET] interface=%u ip=%s mask=%s gateway=%s mac=%s heap=%lu maxblock=%lu\n",
          static_cast<unsigned>(esgInterface), esgIp.toString().c_str(),
          WiFi.subnetMask().toString().c_str(), WiFi.gatewayIP().toString().c_str(), WiFi.macAddress().c_str(),
          static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
    if (millis() - esgLastNetLog >= 60000UL) {
      esgLastNetLog = millis();
      Serial.printf("[ESG-NET] status=%d ip=%s heap=%lu maxblock=%lu\n", static_cast<int>(WiFi.status()),
          esgIp.toString().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
  EsgConnectivity::poll(apMode || Esg14::active());
  // A saved SSID is treated conservatively as commissioned. Never reopen AP on a router outage; use existing physical recovery.
  EsgConnectivity::pollSetupScan(apMode);
#if 1
  {
    static unsigned long esgTlsLastProbe = 0;
    static bool esgTlsProbeSeen = false;
    if (apMode && server.getServer().hasClient() && (!esgTlsProbeSeen || millis() - esgTlsLastProbe >= 1000UL)) {
      esgTlsProbeSeen = true;
      esgTlsLastProbe = millis();
      Serial.printf("[ESG-TLS] pending TCP; heap=%lu maxblock=%lu\n",
          static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
#endif
  const uint32_t esgServeStart = millis();
  server.handleClient();
  const uint32_t esgServeElapsed = millis() - esgServeStart;
  static uint32_t esgLastSlowServeLog = 0;
  if (esgServeElapsed >= 1000UL &&
      (esgLastSlowServeLog == 0 || millis() - esgLastSlowServeLog >= 10000UL)) {
    esgLastSlowServeLog = millis();
    Serial.printf("[ESG-PERF] role=buzzer webMs=%lu heap=%lu maxblock=%lu\n",
        (unsigned long)esgServeElapsed, (unsigned long)ESP.getFreeHeap(),
        (unsigned long)ESP.getMaxFreeBlockSize());
  }
#if 1
  esgLanHint(apMode || (Esg14::active() && !EsgConnectivity::hasLease()));
#endif
#if 1 && 1
  answerPeerDiscovery();
  #if !1
  announcePeerAddress(); // mixed-version compatibility, not used by new Sensor
  #endif
#endif
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::tick(esgMaintenanceSafe());
#endif
  updateBuzzer();
  checkButton();
  checkSerialCommands();
  checkEstopAutoResume();

  static unsigned long lastPruneCheck = 0;
  if (millis() - lastPruneCheck > 5000) {
    lastPruneCheck = millis();
    pruneStaleSensors();
  }

  // Diagnostics: mark session start once NTP syncs, periodic alive-save
  if (!sessionMarked) {
    time_t t = time(nullptr);
    if (t > 100000) {
      cfg.sessionStartEpoch = (uint32_t)t;
      cfg.lastAliveEpoch = (uint32_t)t;
      saveConfig();
      sessionMarked = true;
      Serial.println("[MAIN] NTP time synced — diagnostics now active.");
    } else if (millis() - lastNtpWarnMillis > 30000) {
      lastNtpWarnMillis = millis();
      Serial.println("[MAIN] NTP not synced yet — Diagnostics will stay blank until it syncs.");
    }
  } else if (millis() - lastAliveSaveMillis > ALIVE_SAVE_INTERVAL_MS) {
    lastAliveSaveMillis = millis();
    time_t t = time(nullptr);
    if (t > 100000) {
      cfg.lastAliveEpoch = (uint32_t)t;
      saveConfig();
    }
  }

  if (!apMode) {
    static bool wasConnected = false, bootNoticeQueued = false;
    bool nowConnected = EsgConnectivity::hasLease();
    if(nowConnected && !bootNoticeQueued && !Esg14::active() && !Esg13Direct::enabled()) {
      bootNoticeQueued=true;
      sendTelegramMessage("✅ A Buzzer device is back online\n\nDashboard: https://" + WiFi.localIP().toString());
    }
    // Actual reconnection attempts are now handled by retryWifiIfNeeded()
    // at the top of loop() — this block just watches for a disconnected
    // -> connected transition so it can log it into WiFi Connection
    // History (Diagnostics), same as before.
    if (nowConnected && !wasConnected) {
      Serial.println("[WIFI] Reconnected.");
      logWifiEvent();
    }
    wasConnected = nowConnected;
  }
  if (!isTelegramConfigured() || !cfg.telegramEnabled) esgNotifyQueue.clear();
  else {
    const uint8_t expired=esgNotifyQueue.expire(millis());
    if(expired) {
      esgNotifyExpired=UINT32_MAX-esgNotifyExpired<expired?UINT32_MAX:esgNotifyExpired+expired;
      Serial.println(F("[TELEGRAM] Queued notifications expired without confirmed delivery"));
    }
  }
  // Normal build defers network sends while sounding. A dedicated bench build
  // may attempt priority events during the alarm with hardware-timed output.
  // DNS/TLS/HTTP still block remote command handling; never certify this
  // option without measuring STOP, E-stop and watchdog response.
  bool notifyWindow=!buzzActive;
#if ESG12_BENCH_ACTIVE_TELEGRAM
  if (buzzActive && buzzWasRealTrigger && !cfg.buzzerPaused && !buzzerEStopActive && esgNotifyQueue.priorityPending()) notifyWindow=true;
#endif
  if (isTelegramConfigured() && cfg.telegramEnabled && !apMode && notifyWindow && WiFi.status()==WL_CONNECTED && esgNotifyQueue.pending()) {
    const uint32_t notifyStart = millis();
    const int outcome=esgNotifyQueue.tick(cfg.telegramBotToken,cfg.telegramChatId,cfg.telegramChatId2,cfg.telegramChatId3);
    const uint32_t notifyElapsed = millis() - notifyStart;
    updateBuzzer();
    if (notifyElapsed >= 1000UL) {
      Serial.printf("[ESG-PERF] role=buzzer notifyMs=%lu heap=%lu\n",
          (unsigned long)notifyElapsed, (unsigned long)ESP.getFreeHeap());
    }
    if(outcome!=0) Serial.println(outcome>0?"[TELEGRAM] Delivery confirmed":"[TELEGRAM] Delivery failed or uncertain; not replayed");
  }
}
