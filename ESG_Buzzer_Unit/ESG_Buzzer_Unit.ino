#include "esg_connectivity.h"
#include "esg_runtime_provision.h"
#include "esg_part15_policy.h"
#include "esg_live_config_guard.h"
#include "esg_part06_journal.h"
#include "esg_atomic_record.h"
#include "esg_part06_legacy.h"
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
#include "esg_part13_direct.h"
#include "esg_part14_auto.h"
#include "esg_oled_brand.h"
#include <WiFiClientSecure.h> // Telegram integration (added BZ06)
#include "telegram_trust_anchor.h"
#include "esg_part01_notify.h"
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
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
#include "esg_part06_alarm_state.h"
#include "esg_part06_serial.h"
#define ESG_BUILD_ID "ESG-RUNTIME-BUZZER"
#define FIRMWARE_VERSION "1.2.0" // Buzzer Unit firmware version — exposed in /info for the app's OTA update-check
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
  BuzzerConfig backup{};
  if(configJournal.recover(backup) && memcmp(backup.magic,BUZZ_MAGIC,4)==0 && backup.checksum==computeConfigChecksum(backup)){
    cfg=backup;if(!configRecord.commit(cfg))configWritesBlocked=true;return;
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
#define PIN_OLED_SDA    D2
#define PIN_OLED_SCL    D1

#define SCREEN_WIDTH  128
#define SCREEN_HEIGHT 64
#define OLED_ADDR     0x3C

#define AP_SSID     "ESG-Buzzer"
#define AP_PASSWORD "12345678"
#define ESTOP_DURATION_MS (5UL * 60UL * 1000UL) // 5 minutes
#define ALIVE_SAVE_INTERVAL_MS (21600000UL)      // 6 hours

Adafruit_SSD1306 oled(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
static bool oledAvailable = false;
static bool beginOledWithAttempts(uint8_t maxAttempts) {
  Wire.begin(PIN_OLED_SDA, PIN_OLED_SCL);
  const uint8_t addresses[] = {OLED_ADDR, 0x3D};
  for (uint8_t attempt = 0; attempt < maxAttempts; ++attempt) {
    for (uint8_t address : addresses) {
      Wire.beginTransmission(address);
      if (Wire.endTransmission() == 0 && oled.begin(SSD1306_SWITCHCAPVCC, address)) {
        oled.clearDisplay();
        oled.display();
        Serial.println("[OLED] SSD1306 ready");
        return true;
      }
    }
    if (attempt + 1 < maxAttempts) delay(300);
  }
  Serial.println("[OLED] No SSD1306 response at 0x3C/0x3D");
  return false;
}
static bool beginOled() { return beginOledWithAttempts(4); }
#if 1
#include "esg_identity_protocol.h"
#endif
#if 1
#include <ESP8266WebServerSecure.h>
#include <WiFiUdp.h>
#include "esg_runtime_provision.h"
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
bool oledOn = true;
bool lastButtonState = HIGH;
unsigned long lastButtonChangeMillis = 0;
const unsigned long DEBOUNCE_MS = 250;

enum DisplayState { DISP_BOOT_IP, DISP_IDLE, DISP_ALERT };
DisplayState dispState = DISP_BOOT_IP;
unsigned long bootIpShownAt = 0;

// ---------------------------------------------------------------------
// Small drawing helpers
// ---------------------------------------------------------------------
static void drawCenteredText(const char* s, int y, uint8_t size, uint16_t color) {
  oled.setTextSize(size);
  oled.setTextColor(color);
  int16_t x1, y1; uint16_t w, h;
  oled.getTextBounds(s, 0, y, &x1, &y1, &w, &h);
  oled.setCursor((SCREEN_WIDTH - w) / 2, y);
  oled.print(s);
}

static void drawDashedHLine(int x, int y, int w, int on, int off, uint16_t color) {
  int i = 0;
  while (i < w) {
    int seg = min(on, w - i);
    oled.drawFastHLine(x + i, y, seg, color);
    i += on + off;
  }
}

static void drawWifiIcon(int x, int y, bool ok) {
  uint16_t c = SSD1306_WHITE;
  oled.fillCircle(x + 6, y + 8, 1, c);
  if (!ok) {
    oled.drawLine(x, y, x + 12, y + 8, c);
    oled.drawLine(x + 12, y, x, y + 8, c);
    return;
  }
  for (int i = 0; i < 3; i++) {
    int r = 3 + i * 3;
    oled.drawCircleHelper(x + 6, y + 8, r, 0x3, c);
  }
}

static String cachedSensorListText = "";
static unsigned long lastListBuildMillis = 0;

String buildSensorListText() {
  unsigned long now = millis();
  if (now - lastListBuildMillis < 1000 && lastListBuildMillis != 0) return cachedSensorListText;
  lastListBuildMillis = now;

  String list = "";
  for (int i = 0; i < MAX_SENSORS; i++) {
    if (sensors[i].ip.length() == 0) continue;
    if (list.length() > 0) list += ", ";
    String nm = sensors[i].name.length() ? sensors[i].name : String("Sensor");
    list += nm;
    if (sensors[i].id.length()) list += " (" + sensors[i].id + ")";
  }
  cachedSensorListText = list;
  return list;
}

// ---------------------------------------------------------------------
// BOOT screen
// ---------------------------------------------------------------------
void drawBootIpScreen() {
  const bool connected = WiFi.status() == WL_CONNECTED;
  const String ip = connected ? WiFi.localIP().toString() : String("");
  EsgOled::network(oled, "BUZZER UNIT", connected, ip.c_str());
}

// ---------------------------------------------------------------------
// IDLE / "Listening" screen
// ---------------------------------------------------------------------
static void formatUptime(unsigned long ms, char *buf, size_t bufSize) {
  unsigned long s = ms / 1000;
  if (s < 1000) { snprintf(buf, bufSize, "%lus", s); return; }
  unsigned long m = s / 60;
  if (m < 1000) { snprintf(buf, bufSize, "%lum", m); return; }
  unsigned long h = m / 60;
  if (h < 1000) { snprintf(buf, bufSize, "%luh", h); return; }
  unsigned long d = h / 24;
  snprintf(buf, bufSize, "%lud", d);
}

// ---------------------------------------------------------------------
// Idle-screen skins — parallel to the Sensor Unit's own reading-screen
// skins (same 10-name set, same visual language), applied here to
// whatever the Buzzer Unit's idle screen actually has to show: uptime,
// WiFi, connected-sensor count/names, and listening/silenced state.
// Selected the same way — persisted in cfg.displaySkin, changed via
// /setskin, applied immediately with no restart.
// ---------------------------------------------------------------------
#define DISPLAY_SKIN_COUNT 60

static const char* SKIN_NAMES[DISPLAY_SKIN_COUNT] = {
  "Classic Numeric",
  "Bar Gauge",
  "Radar Sweep",
  "Minimal Shield",
  "Security HUD",
  "Sonar Pulse",
  "Retro Terminal",
  "Grid Dashboard",
  "Analog Gauge",
  "Big Digit",
  "Heartbeat Monitor",
  "Tachometer",
  "Thermometer",
  "Equalizer Bars",
  "VU Meter",
  "Digital Matrix",
  "CRT Scanlines",
  "Orbit Monitor",
  "Ripple Wave",
  "Compass Dial",
  "Pixel Guard",
  "Matrix Rain",
  "Fingerprint Scan",
  "Combination Lock",
  "Flame Alert",
  "Frost Idle",
  "Lightning Pulse",
  "Star Field",
  "Hourglass Timer",
  "Constellation",
  "Breathing Circle",
  "Ink Ripple",
  "Moon Phases",
  "Aurora Waves",
  "Cassette Reels",
  "Tuning Dial",
  "Holo Grid",
  "Orbital Rings Pro",
  "Celestial Drift",
  "Night Guardian",
  "Floating Particles",
  "Growing Tree",
  "Falling Leaves",
  "VHS Static",
  "Pixel Arcade",
  "Data Stream",
  "Sleepy Cat",
  "Robot Buddy",
  "Swiss Grid",
  "Orbiting Planets",
  "Soft Pulse Dot",
  "Raindrop Ripples",
  "Dot Matrix Print",
  "Cyberpunk Terminal",
  "Watchdog",
  "Minimalist Gauge",
  "Corporate Ticker",
  "Blueprint",
  "Zen Garden",
  "Polar Aurora",
};

const char* getSkinName(uint8_t skin) {
  if (skin >= DISPLAY_SKIN_COUNT) return SKIN_NAMES[0];
  return SKIN_NAMES[skin];
}

// Cached WiFi signal bar count (0-4), refreshed at most every 5s —
// shared by every skin that wants to show signal strength, so none of
// them need their own separate RSSI-polling timer.
static int getSignalBars(bool wifiOk) {
  static int cachedBars = 0;
  static unsigned long lastRssiCheckMillis = 0;
  unsigned long now = millis();
  if (now - lastRssiCheckMillis >= 5000 || lastRssiCheckMillis == 0) {
    lastRssiCheckMillis = now;
    int rssi = wifiOk ? WiFi.RSSI() : -100;
    if (rssi > -55) cachedBars = 4;
    else if (rssi > -65) cachedBars = 3;
    else if (rssi > -75) cachedBars = 2;
    else if (rssi > -85) cachedBars = 1;
    else cachedBars = 0;
  }
  return cachedBars;
}

// Skin 0 — Classic Numeric. The original always-on layout: header bar
// with uptime, WiFi + connected-sensor-count row, scrolling sensor name
// marquee, listening/silenced status with animated dots, signal bars.
static void skinDrawClassic(unsigned long now) {
  oled.fillRect(0, 0, SCREEN_WIDTH, 12, SSD1306_WHITE);
  drawCenteredText("BUZZER UNIT", 2, 1, SSD1306_BLACK);
  char up[10];
  formatUptime(now, up, sizeof(up));
  int16_t x1, y1; uint16_t w, h;
  oled.setTextSize(1);
  oled.getTextBounds(up, 0, 0, &x1, &y1, &w, &h);
  oled.setTextColor(SSD1306_BLACK);
  oled.setCursor(SCREEN_WIDTH - w - 3, 2);
  oled.print(up);

  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  drawWifiIcon(4, 16, wifiOk);

  int connectedCount = countConnectedSensors();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(22, 16);
  oled.print("Sensors: ");
  oled.print(connectedCount);
  oled.print("/5");

  if (buzzerEStopActive) {
    oled.setCursor(2, 16 + 12);
    oled.print("** PAUSED / E-STOP **");
  }

  int marqueeY = 30;
  oled.setTextWrap(false);
  if (connectedCount == 0) {
    drawCenteredText("No sensors connected", marqueeY, 1, SSD1306_WHITE);
  } else if (connectedCount == 1) {
    String list = buildSensorListText();
    oled.setTextSize(1);
    oled.getTextBounds(list.c_str(), 0, 0, &x1, &y1, &w, &h);
    int marqueeW = SCREEN_WIDTH - 4;
    while (list.length() > 3 && (int)w > marqueeW) {
      list = list.substring(0, list.length() - 4) + "...";
      oled.getTextBounds(list.c_str(), 0, 0, &x1, &y1, &w, &h);
    }
    drawCenteredText(list.c_str(), marqueeY, 1, SSD1306_WHITE);
  } else {
    String list = buildSensorListText();
    oled.setTextSize(1);
    oled.getTextBounds(list.c_str(), 0, 0, &x1, &y1, &w, &h);
    int marqueeW = SCREEN_WIDTH - 4;
    oled.setTextColor(SSD1306_WHITE);
    if ((int)w <= marqueeW) {
      drawCenteredText(list.c_str(), marqueeY, 1, SSD1306_WHITE);
    } else {
      int gap = 24;
      int total = w + gap;
      int offset = (int)((now / 40) % (unsigned long)total);
      int x1pos = 2 - offset;
      oled.setCursor(x1pos, marqueeY);
      oled.print(list);
      int x2pos = x1pos + total;
      if (x2pos < SCREEN_WIDTH) {
        oled.setCursor(x2pos, marqueeY);
        oled.print(list);
      }
    }
  }

  drawDashedHLine(0, 52, SCREEN_WIDTH, 2, 2, SSD1306_WHITE);
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(2, 54);
  const bool esgShowLanIp = !cfg.buzzerPaused && !buzzerEStopActive && (now / 3000UL) % 2 == 1;
  if (esgShowLanIp) {
    if (WiFi.status() == WL_CONNECTED && static_cast<uint32_t>(WiFi.localIP()) != 0) {
      oled.print(WiFi.localIP().toString());
    } else {
      oled.print(EsgConnectivity::statusText());
    }
  } else {
  oled.print(cfg.buzzerPaused || buzzerEStopActive ? "SILENCED" : "LISTENING");
  }
  int dots = esgShowLanIp ? 0 : (now / 400) % 4;
  for (int i = 0; i < dots; i++) oled.print('.');

  int cachedBars = getSignalBars(wifiOk);
  for (int i = 0; i < 4; i++) {
    int bx = SCREEN_WIDTH - 2 - (4 - i) * 3;
    int bh = 2 + i * 2;
    if (i < cachedBars) oled.fillRect(bx, 62 - bh, 2, bh, SSD1306_WHITE);
    else oled.drawRect(bx, 62 - bh, 2, bh, SSD1306_WHITE);
  }
}

// Skin 1 — Bar Gauge. Connected-sensor count shown as a fill bar
// (X/5), signal strength as a second smaller bar — a quick-glance
// "how much is connected / how strong is WiFi" pair of gauges.
static void skinDrawBarGauge(unsigned long now) {
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  drawCenteredText(listening ? "LISTENING" : "SILENCED", 2, 1, SSD1306_WHITE);
  drawDashedHLine(0, 12, SCREEN_WIDTH, 2, 2, SSD1306_WHITE);

  int connectedCount = countConnectedSensors();
  char buf[16];
  snprintf(buf, sizeof(buf), "Sensors %d/5", connectedCount);
  drawCenteredText(buf, 18, 1, SSD1306_WHITE);

  int barX = 6, barY = 30, barW = SCREEN_WIDTH - 12, barH = 12;
  oled.drawRoundRect(barX, barY, barW, barH, 3, SSD1306_WHITE);
  int fillW = (int)((barW - 4) * (connectedCount / 5.0f));
  if (fillW > 0) oled.fillRoundRect(barX + 2, barY + 2, fillW, barH - 4, 2, SSD1306_WHITE);

  int bars = getSignalBars(wifiOk);
  drawCenteredText("Signal", 46, 1, SSD1306_WHITE);
  int sigBarX = SCREEN_WIDTH / 2 - 20, sigBarY = 56, sigBarW = 40, sigBarH = 6;
  oled.drawRoundRect(sigBarX, sigBarY, sigBarW, sigBarH, 2, SSD1306_WHITE);
  int sigFill = (int)((sigBarW - 4) * (bars / 4.0f));
  if (sigFill > 0) oled.fillRoundRect(sigBarX + 2, sigBarY + 2, sigFill, sigBarH - 4, 1, SSD1306_WHITE);
}

// Skin 2 — Radar Sweep. Same rotating-line-in-rings visual as the
// Sensor Unit, but the "blips" are the connected sensors — one dot per
// connected sensor, spaced evenly around the sweep.
static void skinDrawRadarSweep(unsigned long now) {
  const int cx = 64, cy = 32, maxR = 24;
  oled.drawCircle(cx, cy, maxR, SSD1306_WHITE);
  oled.drawCircle(cx, cy, maxR * 2 / 3, SSD1306_WHITE);
  oled.drawFastHLine(cx - maxR, cy, maxR * 2, SSD1306_WHITE);
  oled.drawFastVLine(cx, cy - maxR, maxR * 2, SSD1306_WHITE);

  float angle = fmod(millis() / 3000.0f, 1.0f) * 2.0f * PI;
  int lx = cx + (int)(cos(angle) * maxR);
  int ly = cy + (int)(sin(angle) * maxR);
  oled.drawLine(cx, cy, lx, ly, SSD1306_WHITE);

  int connectedCount = countConnectedSensors();
  for (int i = 0; i < connectedCount; i++) {
    float a = (2.0f * PI * i) / 5.0f; // fixed 5 evenly-spaced slots, matching MAX_SENSORS
    int bx = cx + (int)(cos(a) * (maxR * 2 / 3));
    int by = cy + (int)(sin(a) * (maxR * 2 / 3));
    oled.fillCircle(bx, by, 2, SSD1306_WHITE);
  }

  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 56, 1, SSD1306_WHITE);
}

// Skin 3 — Minimal Shield. A big bell/speaker glyph that's solid when
// listening and outlined-only when silenced — the buzzer's equivalent
// of the Sensor Unit's open/closed padlock.
static void skinDrawMinimalShield(unsigned long now) {
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  const int cx = 64, cy = 24;
  if (listening) {
    oled.fillTriangle(cx - 14, cy + 10, cx + 14, cy + 10, cx, cy - 14, SSD1306_WHITE);
    oled.fillCircle(cx, cy + 14, 4, SSD1306_WHITE);
  } else {
    oled.drawTriangle(cx - 14, cy + 10, cx + 14, cy + 10, cx, cy - 14, SSD1306_WHITE);
    oled.drawCircle(cx, cy + 14, 4, SSD1306_WHITE);
    oled.drawLine(cx - 16, cy - 16, cx + 16, cy + 16, SSD1306_WHITE); // slash through it
  }

  int connectedCount = countConnectedSensors();
  char buf[16];
  snprintf(buf, sizeof(buf), "%d sensor%s linked", connectedCount, connectedCount == 1 ? "" : "s");
  drawCenteredText(buf, 50, 1, SSD1306_WHITE);
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  drawWifiIcon(4, 4, wifiOk);
}

// Skin 4 — Security HUD. Same viewfinder-corner treatment as the
// Sensor Unit, sensor count as the big central readout.
static void skinDrawSecurityHud(unsigned long now) {
  const int m = 4, len = 10;
  oled.drawFastHLine(m, m, len, SSD1306_WHITE); oled.drawFastVLine(m, m, len, SSD1306_WHITE);
  oled.drawFastHLine(SCREEN_WIDTH - m - len, m, len, SSD1306_WHITE); oled.drawFastVLine(SCREEN_WIDTH - m - 1, m, len, SSD1306_WHITE);
  oled.drawFastHLine(m, SCREEN_HEIGHT - m - 1, len, SSD1306_WHITE); oled.drawFastVLine(m, SCREEN_HEIGHT - m - len, len, SSD1306_WHITE);
  oled.drawFastHLine(SCREEN_WIDTH - m - len, SCREEN_HEIGHT - m - 1, len, SSD1306_WHITE); oled.drawFastVLine(SCREEN_WIDTH - m - 1, SCREEN_HEIGHT - m - len, len, SSD1306_WHITE);

  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  if (listening && (millis() / 500) % 2 == 0) oled.fillCircle(SCREEN_WIDTH - 12, 12, 3, SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(16, 6);
  oled.print(listening ? "LISTENING" : "SILENCED");

  int connectedCount = countConnectedSensors();
  char buf[6];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 22, 3, SSD1306_WHITE);
  drawCenteredText("sensors linked", 50, 1, SSD1306_WHITE);
}

// Skin 5 — Sonar Pulse. Pulsing rings around the connected-sensor
// count, pulsing faster while actively sounding an alert (handled
// separately by drawAlertScreen — this is purely the idle look).
static void skinDrawSonarPulse(unsigned long now) {
  const int cx = 64, cy = 28, maxR = 22;
  float phase = fmod((float)(millis() % 2000UL) / 2000.0f, 1.0f);
  for (int ring = 0; ring < 3; ring++) {
    float r = fmod(phase + ring / 3.0f, 1.0f) * maxR;
    if (r > 2) oled.drawCircle(cx, cy, (int)r, SSD1306_WHITE);
  }
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);

  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 54, 1, SSD1306_WHITE);
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  drawWifiIcon(4, 4, wifiOk);
}

// Skin 6 — Retro Terminal. Bracketed status lines, matching the Sensor
// Unit's terminal styling exactly for a consistent "family" look.
static void skinDrawRetroTerminal(unsigned long now) {
  oled.drawRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);

  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setCursor(4, 4);
  oled.print("[");
  oled.print(listening ? "LISTENING" : "SILENCED ");
  oled.print("]");

  oled.setCursor(4, 16);
  int connectedCount = countConnectedSensors();
  char buf[20];
  snprintf(buf, sizeof(buf), "[SENSORS %d/5]", connectedCount);
  oled.print(buf);

  oled.setCursor(4, 28);
  char up[10];
  formatUptime(now, up, sizeof(up));
  oled.print("[UPTIME ");
  oled.print(up);
  oled.print("]");

  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  oled.setCursor(4, 40);
  oled.print("[NET ");
  oled.print(wifiOk ? "OK" : "--");
  oled.print("]");

  oled.setCursor(4, 52);
  oled.print("> ready");
  if ((millis() / 500) % 2 == 0) oled.fillRect(4 + 7 * 6, 52, 6, 8, SSD1306_WHITE);
}

// Skin 7 — Grid Dashboard. Four quadrants: Sensors | Status | WiFi | Uptime.
static void skinDrawGridDashboard(unsigned long now) {
  const int midX = SCREEN_WIDTH / 2, midY = SCREEN_HEIGHT / 2;
  oled.drawFastVLine(midX, 0, SCREEN_HEIGHT, SSD1306_WHITE);
  oled.drawFastHLine(0, midY, SCREEN_WIDTH, SSD1306_WHITE);
  oled.drawRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, SSD1306_WHITE);

  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);

  oled.setCursor(4, 4);
  oled.print("SENSORS");
  int connectedCount = countConnectedSensors();
  oled.setCursor(4, 18);
  oled.print(connectedCount);
  oled.print("/5");

  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setCursor(midX + 4, 4);
  oled.print("STATUS");
  oled.setCursor(midX + 4, 18);
  oled.print(listening ? "READY" : "OFF");

  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  oled.setCursor(4, midY + 4);
  oled.print("WIFI");
  drawWifiIcon(6, midY + 16, wifiOk);

  oled.setCursor(midX + 4, midY + 4);
  oled.print("UPTIME");
  char up[10];
  formatUptime(now, up, sizeof(up));
  oled.setCursor(midX + 4, midY + 18);
  oled.print(up);
}

// Skin 8 — Analog Gauge. Needle position reflects how many of the 5
// sensor slots are filled — a half-circle dial instead of a number.
static void skinDrawAnalogGauge(unsigned long now) {
  const int cx = 64, cy = 46, r = 34;
  for (int a = 180; a <= 360; a += 6) {
    float rad = a * PI / 180.0f;
    int x1 = cx + (int)(cos(rad) * r), y1 = cy + (int)(sin(rad) * r);
    int x2 = cx + (int)(cos(rad) * (r - 3)), y2 = cy + (int)(sin(rad) * (r - 3));
    oled.drawLine(x1, y1, x2, y2, SSD1306_WHITE);
  }

  int connectedCount = countConnectedSensors();
  float ratio = connectedCount / 5.0f;
  float needleAngle = (180.0f + ratio * 180.0f) * PI / 180.0f;
  int nx = cx + (int)(cos(needleAngle) * (r - 6));
  int ny = cy + (int)(sin(needleAngle) * (r - 6));
  oled.drawLine(cx, cy, nx, ny, SSD1306_WHITE);
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);

  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 54, 1, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2);
  oled.print(listening ? "LISTEN" : "OFF");
}

// Skin 9 — Big Digit. Enormous connected-sensor count, minimal chrome.
static void skinDrawBigDigit(unsigned long now) {
  int connectedCount = countConnectedSensors();
  char buf[4];
  snprintf(buf, sizeof(buf), "%d", connectedCount);
  drawCenteredText(buf, 14, 4, SSD1306_WHITE);
  drawCenteredText("sensors linked", 50, 1, SSD1306_WHITE);

  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1);
  oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2);
  oled.print(listening ? "ON" : "OFF");
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  oled.setCursor(SCREEN_WIDTH - 26, 2);
  oled.print(wifiOk ? "NET" : "---");
}

// Skin 10 — Heartbeat Monitor. ECG-style waveform, spiking when the
// buzzer actively sounds rather than at a fixed trigger.
static void skinDrawHeartbeat(unsigned long now) {
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2);
  oled.print(listening ? "LISTEN" : "OFF");
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  int16_t x1, y1; uint16_t w, h;
  oled.getTextBounds(buf, 0, 0, &x1, &y1, &w, &h);
  oled.setCursor(SCREEN_WIDTH - w - 2, 2);
  oled.print(buf);

  const int baseY = 40;
  int prevX = 0, prevY = baseY;
  unsigned long phase = millis() / 12;
  for (int x = 0; x <= SCREEN_WIDTH; x += 2) {
    unsigned long t = (x + phase) % 40;
    int y = baseY;
    if (buzzActive) {
      if (t == 18) y = baseY - 18;
      else if (t == 20) y = baseY + 8;
      else if (t == 22) y = baseY - 4;
    } else {
      if (t == 18) y = baseY - 6;
    }
    oled.drawLine(prevX, prevY, x, y, SSD1306_WHITE);
    prevX = x; prevY = y;
  }
  drawDashedHLine(0, 52, SCREEN_WIDTH, 2, 2, SSD1306_WHITE);
}

// Skin 11 — Tachometer. Needle position reflects connected-sensor ratio.
static void skinDrawTachometer(unsigned long now) {
  const int cx = 64, cy = 38, r = 30;
  const float startDeg = 135, sweepDeg = 270;
  for (int i = 0; i <= 20; i++) {
    float a = (startDeg + sweepDeg * i / 20.0f) * PI / 180.0f;
    oled.drawLine(cx + (int)(cos(a) * r), cy + (int)(sin(a) * r),
                  cx + (int)(cos(a) * (r - 4)), cy + (int)(sin(a) * (r - 4)), SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  float ratio = connectedCount / 5.0f;
  float needleA = (startDeg + sweepDeg * ratio) * PI / 180.0f;
  oled.drawLine(cx, cy, cx + (int)(cos(needleA) * (r - 8)), cy + (int)(sin(needleA) * (r - 8)), SSD1306_WHITE);
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 56, 1, SSD1306_WHITE);
}

// Skin 12 — Thermometer. Fill level reflects connected-sensor ratio.
static void skinDrawThermometer(unsigned long now) {
  const int tubeX = 30, tubeTop = 4, tubeBottom = 50, tubeW = 8;
  const int bulbCy = tubeBottom + 6, bulbR = 7;
  oled.drawRoundRect(tubeX, tubeTop, tubeW, tubeBottom - tubeTop, 4, SSD1306_WHITE);
  oled.drawCircle(tubeX + tubeW / 2, bulbCy, bulbR, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  float fillRatio = connectedCount / 5.0f;
  int fillH = (int)((tubeBottom - tubeTop - 4) * fillRatio);
  oled.fillCircle(tubeX + tubeW / 2, bulbCy, bulbR - 2, SSD1306_WHITE);
  if (fillH > 0) oled.fillRoundRect(tubeX + 2, tubeBottom - 2 - fillH, tubeW - 4, fillH, 2, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(48, 6); oled.print(listening ? "LISTEN" : "OFF");
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  oled.setCursor(48, 20); oled.print(buf);
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  drawWifiIcon(48, 36, wifiOk);
}

// Skin 13 — Equalizer Bars. Bars snap to full height while sounding.
static void skinDrawEqualizer(unsigned long now) {
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  drawCenteredText(listening ? "LISTENING" : "OFF", 2, 1, SSD1306_WHITE);
  const int barCount = 12, barW = 6, gap = 2, baseY = 50, maxH = 32;
  int totalW = barCount * (barW + gap) - gap;
  int startX = (SCREEN_WIDTH - totalW) / 2;
  for (int i = 0; i < barCount; i++) {
    unsigned long seed = (millis() / 90) + i * 37;
    int h = buzzActive ? (maxH - (int)((seed * 7) % 6)) : (6 + (int)((seed * 13) % (maxH - 10)));
    oled.fillRect(startX + i * (barW + gap), baseY - h, barW, h, SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 55, 1, SSD1306_WHITE);
}

// Skin 14 — VU Meter. Needle bounces, base position from sensor ratio.
static void skinDrawVuMeter(unsigned long now) {
  const int cx = 64, cy = 54, r = 40;
  for (int a = 200; a <= 340; a += 10) {
    float rad = a * PI / 180.0f;
    oled.drawLine(cx + (int)(cos(rad) * r), cy + (int)(sin(rad) * r),
                  cx + (int)(cos(rad) * (r - 4)), cy + (int)(sin(rad) * (r - 4)), SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  float baseRatio = connectedCount / 5.0f;
  float jitter = buzzActive ? (sin(millis() / 60.0f) * 0.06f) : (sin(millis() / 260.0f) * 0.03f);
  float ratio = baseRatio + jitter;
  if (ratio < 0) ratio = 0; if (ratio > 1) ratio = 1;
  float needleA = (200 + 140 * ratio) * PI / 180.0f;
  oled.drawLine(cx, cy, cx + (int)(cos(needleA) * (r - 8)), cy + (int)(sin(needleA) * (r - 8)), SSD1306_WHITE);
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2); oled.print(listening ? "LISTEN" : "OFF");
}

// Skin 15 — Digital Matrix. Sensor/WiFi/listening state as a raw readout.
static void skinDrawDigitalMatrix(unsigned long now) {
  oled.drawRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(4, 4);
  oled.print("STATE: ");
  oled.print(listening ? "ON" : "OFF");
  int connectedCount = countConnectedSensors();
  char big[6];
  snprintf(big, sizeof(big), "%d/5", connectedCount);
  drawCenteredText(big, 20, 2, SSD1306_WHITE);
  bool wifiOk = (WiFi.status() == WL_CONNECTED);
  oled.setCursor(4, 42);
  oled.print("NET:");
  oled.print(wifiOk ? "1" : "0");
  oled.print(" BUZ:");
  oled.print(buzzActive ? "1" : "0");
  char up[10];
  formatUptime(now, up, sizeof(up));
  oled.setCursor(4, 52);
  oled.print("UP:");
  oled.print(up);
}

// Skin 16 — CRT Scanlines.
static void skinDrawCrtScanlines(unsigned long now) {
  int connectedCount = countConnectedSensors();
  char buf[6];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 16, 3, SSD1306_WHITE);
  for (int y = 0; y < SCREEN_HEIGHT; y += 2) oled.drawFastHLine(0, y, SCREEN_WIDTH, SSD1306_WHITE);
  drawCenteredText(buf, 16, 3, SSD1306_WHITE);
  oled.drawRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(4, 4); oled.print(listening ? "LISTENING" : "SILENCED");
}

// Skin 17 — Orbit Monitor. One dot per connected sensor, orbiting.
static void skinDrawOrbitMonitor(unsigned long now) {
  const int cx = 64, cy = 30, r = 22;
  oled.drawCircle(cx, cy, r, SSD1306_WHITE);
  oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  for (int i = 0; i < connectedCount; i++) {
    float speed = 2400.0f - i * 200.0f;
    float angle = fmod(millis() / speed + (i * 0.3f), 1.0f) * 2.0f * PI;
    oled.fillCircle(cx + (int)(cos(angle) * r), cy + (int)(sin(angle) * r), 2, SSD1306_WHITE);
  }
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 56, 1, SSD1306_WHITE);
}

// Skin 18 — Ripple Wave.
static void skinDrawRippleWave(unsigned long now) {
  const int cx = 64, cy = 32, maxR = 28;
  unsigned long cycleMs = 2400;
  for (int i = 0; i < 4; i++) {
    float phase = fmod((millis() + i * (cycleMs / 4)) / (float)cycleMs, 1.0f);
    int r = (int)(phase * maxR);
    if (r > 1 && r < maxR) oled.drawCircle(cx, cy, r, SSD1306_WHITE);
  }
  if (buzzActive) oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
  else oled.drawCircle(cx, cy, 2, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 56, 1, SSD1306_WHITE);
}

// Skin 19 — Compass Dial.
static void skinDrawCompassDial(unsigned long now) {
  const int cx = 64, cy = 34, r = 24;
  oled.drawCircle(cx, cy, r, SSD1306_WHITE);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(cx - 3, cy - r - 9); oled.print("N");
  oled.setCursor(cx - 3, cy + r + 1); oled.print("S");
  oled.setCursor(cx - r - 9, cy - 4); oled.print("W");
  oled.setCursor(cx + r + 1, cy - 4); oled.print("E");
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  unsigned long periodMs = listening ? 3000UL : 8000UL;
  float angle = fmod(millis() / (float)periodMs, 1.0f) * 2.0f * PI;
  oled.drawLine(cx, cy, cx + (int)(cos(angle) * (r - 4)), cy + (int)(sin(angle) * (r - 4)), SSD1306_WHITE);
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  char buf[6];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 58, 1, SSD1306_WHITE);
}

// Skin 20 — Pixel Guard.
static void skinDrawPixelGuard(unsigned long now) {
  const int bx = 48, by = 6, s = 4;
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  bool solid = !buzzActive || (millis() / 300) % 2 == 0;
  if (solid) oled.fillRect(bx + s * 2, by, s * 4, s * 3, SSD1306_WHITE);
  else oled.drawRect(bx + s * 2, by, s * 4, s * 3, SSD1306_WHITE);
  if (solid) oled.fillRect(bx, by + s * 3, s * 8, s * 5, SSD1306_WHITE);
  else oled.drawRect(bx, by + s * 3, s * 8, s * 5, SSD1306_WHITE);
  if (listening) {
    oled.fillRect(bx + s * 3, by + s, s, s, SSD1306_BLACK);
    oled.fillRect(bx + s * 4, by + s, s, s, SSD1306_BLACK);
  }
  int connectedCount = countConnectedSensors();
  char buf[16];
  snprintf(buf, sizeof(buf), "%d linked", connectedCount);
  drawCenteredText(buf, 50, 1, SSD1306_WHITE);
}

// Skin 21 — Matrix Rain.
static void skinDrawMatrixRain(unsigned long now) {
  const int cols = 16, colW = SCREEN_WIDTH / cols;
  for (int c = 0; c < cols; c++) {
    unsigned long seed = c * 97 + 13;
    int y = (int)((millis() / (10 + (seed % 15)) + seed * 5) % (SCREEN_HEIGHT + 10)) - 10;
    oled.drawFastVLine(c * colW + colW / 2, y, 5, SSD1306_WHITE);
  }
  oled.fillRect(14, 22, 100, 20, SSD1306_BLACK);
  oled.drawRect(14, 22, 100, 20, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 28, 1, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2); oled.print(listening ? "ON" : "OFF");
}

// Skin 22 — Fingerprint Scan.
static void skinDrawFingerprintScan(unsigned long now) {
  const int cx = 64, cy = 30;
  for (int i = 0; i < 5; i++) {
    int r = 6 + i * 4;
    oled.drawCircleHelper(cx, cy, r, 0b0110, SSD1306_WHITE);
    oled.drawCircleHelper(cx, cy, r, 0b1001, SSD1306_WHITE);
  }
  if (buzzActive) oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 56, 1, SSD1306_WHITE);
}

// Skin 23 — Combination Lock.
static void skinDrawCombinationLock(unsigned long now) {
  const int cx = 64, cy = 32, r = 26;
  oled.drawCircle(cx, cy, r, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  float rotation = listening ? (millis() / 4000.0f) : 0.0f;
  for (int i = 0; i < 20; i++) {
    float a = (2 * PI * i / 20.0f) + rotation;
    oled.drawLine(cx + (int)(cos(a) * r), cy + (int)(sin(a) * r),
                  cx + (int)(cos(a) * (r - (i % 5 == 0 ? 6 : 3))), cy + (int)(sin(a) * (r - (i % 5 == 0 ? 6 : 3))), SSD1306_WHITE);
  }
  oled.fillTriangle(cx - 4, cy - r - 6, cx + 4, cy - r - 6, cx, cy - r + 2, SSD1306_WHITE);
  int connectedCount = countConnectedSensors();
  char buf[6];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, cy - 4, 1, SSD1306_WHITE);
  drawCenteredText(listening ? "ACTIVE" : "LOCKED", 56, 1, SSD1306_WHITE);
}

// Skin 24 — Flame Alert. Most striking while actively sounding.
static void skinDrawFlameAlert(unsigned long now) {
  const int cx = 64, baseY = 46;
  unsigned long t = millis() / 120;
  int flick = (t % 3) - 1;
  oled.fillTriangle(cx - 14, baseY, cx + 14, baseY, cx + flick, baseY - 30, SSD1306_WHITE);
  if (!buzzActive) {
    oled.fillTriangle(cx - 7, baseY - 4, cx + 7, baseY - 4, cx + flick, baseY - 18, SSD1306_BLACK);
  }
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 52, 1, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2); oled.print(listening ? "ON" : "OFF");
}

// Skin 25 — Frost Idle.
static void skinDrawFrostIdle(unsigned long now) {
  const int cx = 64, cy = 28, r = 18;
  for (int i = 0; i < 6; i++) {
    float a = i * PI / 3.0f;
    int ex = cx + (int)(cos(a) * r), ey = cy + (int)(sin(a) * r);
    oled.drawLine(cx, cy, ex, ey, SSD1306_WHITE);
    int mx = cx + (int)(cos(a) * r * 0.6f), my = cy + (int)(sin(a) * r * 0.6f);
    float b1 = a + 0.5f, b2 = a - 0.5f;
    oled.drawLine(mx, my, mx + (int)(cos(b1) * 5), my + (int)(sin(b1) * 5), SSD1306_WHITE);
    oled.drawLine(mx, my, mx + (int)(cos(b2) * 5), my + (int)(sin(b2) * 5), SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 54, 1, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2); oled.print(listening ? "ON" : "OFF");
}

// Skin 26 — Lightning Pulse.
static void skinDrawLightningPulse(unsigned long now) {
  const int cx = 64;
  bool flash = buzzActive && (millis() / 300) % 2 == 0;
  int pts[5][2] = {{cx - 6, 4}, {cx + 4, 20}, {cx - 4, 20}, {cx + 8, 44}, {cx - 2, 26}};
  for (int i = 0; i < 4; i++) {
    oled.drawLine(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], SSD1306_WHITE);
    if (flash) oled.drawLine(pts[i][0] + 1, pts[i][1], pts[i + 1][0] + 1, pts[i + 1][1], SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 50, 1, SSD1306_WHITE);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2); oled.print(listening ? "ON" : "OFF");
}

// Skin 27 — Star Field.
static void skinDrawStarField(unsigned long now) {
  const int starCount = 18;
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  for (int i = 0; i < starCount; i++) {
    unsigned long seed = i * 733 + 91;
    int x = (seed * 37) % SCREEN_WIDTH;
    int y = 2 + (int)((seed * 53) % 44);
    unsigned long twinklePeriod = buzzActive ? 300 : 900;
    bool on = ((millis() + seed) / twinklePeriod) % 2 == 0;
    if (on) oled.drawPixel(x, y, SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  char buf[6];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  drawCenteredText(buf, 50, 2, SSD1306_WHITE);
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2); oled.print(listening ? "ON" : "OFF");
}

// Skin 28 — Hourglass Timer.
static void skinDrawHourglassTimer(unsigned long now) {
  const int cx = 64, topY = 4, midY = 28, botY = 52, halfW = 16;
  oled.drawLine(cx - halfW, topY, cx + halfW, topY, SSD1306_WHITE);
  oled.drawLine(cx - halfW, topY, cx, midY, SSD1306_WHITE);
  oled.drawLine(cx + halfW, topY, cx, midY, SSD1306_WHITE);
  oled.drawLine(cx, midY, cx - halfW, botY, SSD1306_WHITE);
  oled.drawLine(cx, midY, cx + halfW, botY, SSD1306_WHITE);
  oled.drawLine(cx - halfW, botY, cx + halfW, botY, SSD1306_WHITE);
  unsigned long cycleMs = 6000;
  float phase = fmod(millis() / (float)cycleMs, 1.0f);
  int topFill = (int)((midY - topY - 2) * (1.0f - phase));
  if (topFill > 0) {
    int w = (int)(halfW * ((float)topFill / (midY - topY)));
    oled.fillRect(cx - w, topY + 1, w * 2, topFill, SSD1306_WHITE);
  }
  int botFill = (int)((botY - midY - 2) * phase);
  if (botFill > 0) {
    int w = (int)(halfW * ((float)botFill / (botY - midY)));
    oled.fillRect(cx - w, botY - 1 - botFill, w * 2, botFill, SSD1306_WHITE);
  }
  int connectedCount = countConnectedSensors();
  oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE);
  oled.setCursor(2, 2);
  bool listening = !(cfg.buzzerPaused || buzzerEStopActive);
  oled.print(listening ? "ON" : "OFF");
  char buf[6];
  snprintf(buf, sizeof(buf), "%d/5", connectedCount);
  oled.setCursor(SCREEN_WIDTH - 24, 2);
  oled.print(buf);
}

// Skin 29 — Constellation. One node per possible sensor slot (0..4),
// filled solid when that slot is actually connected — the buzzer's
// version of this skin is literally accurate (each point IS a sensor
// slot), unlike the Sensor Unit's purely decorative version.
static void skinDrawConstellation(unsigned long now) {
  const int pts[5][2] = {{20, 12}, {50, 6}, {90, 14}, {100, 36}, {40, 36}};
  int connectedCount = countConnectedSensors();
  for (int i = 0; i < 5; i++) {
    if (i < connectedCount) oled.fillCircle(pts[i][0], pts[i][1], 3, SSD1306_WHITE);
    else oled.drawCircle(pts[i][0], pts[i][1], 3, SSD1306_WHITE);
    int next = (i + 1) % 5;
    oled.drawLine(pts[i][0], pts[i][1], pts[next][0], pts[next][1], SSD1306_WHITE);
  }
  char buf[10];
  snprintf(buf, sizeof(buf), "%d/5 linked", connectedCount);
  drawCenteredText(buf, 50, 1, SSD1306_WHITE);
}

// =====================================================================
// PREMIUM PACK — pure ambient art, mirrors the Sensor Unit's premium
// skins exactly (same visual concepts) so a matched pair looks
// consistent. No text, no state badges.
// =====================================================================

static void skinDrawBreathingCircle(unsigned long now) {
  const int cx = 64, cy = 32;
  float phase = (now % 4000) / 4000.0f;
  float breath = (sin(phase * 2 * PI) + 1.0f) / 2.0f;
  int r = 10 + (int)(breath * 16);
  oled.drawCircle(cx, cy, r, SSD1306_WHITE);
  oled.drawCircle(cx, cy, r > 2 ? r - 3 : 0, SSD1306_WHITE);
}

static void skinDrawInkRipple(unsigned long now) {
  const int cx = 64, cy = 32, maxR = 34;
  const unsigned long cycleMs = 3000;
  for (int i = 0; i < 3; i++) {
    unsigned long offset = (cycleMs / 3) * i;
    float phase = ((now + offset) % cycleMs) / (float)cycleMs;
    int r = (int)(phase * maxR);
    if (r > 1) oled.drawCircle(cx, cy, r, SSD1306_WHITE);
  }
}

static void skinDrawMoonPhases(unsigned long now) {
  const int cx = 64, cy = 32, r = 20;
  const unsigned long cycleMs = 24000;
  float phase = (now % cycleMs) / (float)cycleMs;
  oled.fillCircle(cx, cy, r, SSD1306_WHITE);
  float shadowX = cos(phase * 2 * PI);
  int shadowW = (int)(r * 2 * fabs(shadowX));
  oled.fillRect(shadowX < 0 ? cx - r : cx, cy - r, shadowW, r * 2, SSD1306_BLACK);
}

static void skinDrawAuroraWaves(unsigned long now) {
  const float layers[3][3] = {
    {18.0f, 6.0f, 40.0f},
    {32.0f, 9.0f, 65.0f},
    {46.0f, 5.0f, 90.0f},
  };
  for (int layer = 0; layer < 3; layer++) {
    float baseY = layers[layer][0], amp = layers[layer][1], speed = layers[layer][2];
    int prevX = 0, prevY = (int)baseY;
    for (int x = 0; x <= 128; x += 3) {
      float t = (x / speed) + (now / (speed * 30.0f));
      int y = (int)(baseY + sin(t) * amp);
      if (x > 0) oled.drawLine(prevX, prevY, x, y, SSD1306_WHITE);
      prevX = x; prevY = y;
    }
  }
}

static void skinDrawCassetteReels(unsigned long now) {
  const int cy = 32, r = 16, leftX = 34, rightX = 94;
  float angle = (now / 800.0f);
  oled.drawLine(leftX + r - 2, cy, rightX - r + 2, cy, SSD1306_WHITE);
  int centers[2] = {leftX, rightX};
  for (int w = 0; w < 2; w++) {
    int cx = centers[w];
    oled.drawCircle(cx, cy, r, SSD1306_WHITE);
    oled.drawCircle(cx, cy, 4, SSD1306_WHITE);
    for (int i = 0; i < 5; i++) {
      float a = angle + (i * 2 * PI / 5);
      oled.drawLine(cx, cy, cx + (int)(cos(a) * (r - 2)), cy + (int)(sin(a) * (r - 2)), SSD1306_WHITE);
    }
  }
}

static void skinDrawTuningDial(unsigned long now) {
  const int cx = 64, cy = 50, r = 40;
  const float startDeg = 200, sweepDeg = 140;
  for (int i = 0; i <= 14; i++) {
    float a = (startDeg + sweepDeg * i / 14.0f) * PI / 180.0f;
    int len = (i % 2 == 0) ? 7 : 4;
    oled.drawLine(cx + (int)(cos(a) * r), cy + (int)(sin(a) * r),
                  cx + (int)(cos(a) * (r - len)), cy + (int)(sin(a) * (r - len)), SSD1306_WHITE);
  }
  float phase = (sin(now / 2200.0f) + 1.0f) / 2.0f;
  float needleA = (startDeg + sweepDeg * phase) * PI / 180.0f;
  oled.drawLine(cx, cy, cx + (int)(cos(needleA) * (r - 5)), cy + (int)(sin(needleA) * (r - 5)), SSD1306_WHITE);
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);
}

static void skinDrawHoloGrid(unsigned long now) {
  const int horizonY = 14, vanishX = 64;
  oled.drawLine(vanishX, horizonY, 0, 64, SSD1306_WHITE);
  oled.drawLine(vanishX, horizonY, 128, 64, SSD1306_WHITE);
  float scroll = (now % 1200) / 1200.0f;
  for (int i = 0; i < 6; i++) {
    float t = (i + scroll) / 6.0f;
    int y = horizonY + (int)(t * t * (64 - horizonY));
    int halfW = (int)(t * (128 - vanishX));
    oled.drawLine(vanishX - halfW, y, vanishX + halfW, y, SSD1306_WHITE);
  }
}

static void skinDrawOrbitalRingsPremium(unsigned long now) {
  const int cx = 64, cy = 32;
  const int radii[3] = {10, 20, 30};
  const float speeds[3] = {1800.0f, 3400.0f, 5200.0f};
  oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
  for (int i = 0; i < 3; i++) {
    oled.drawCircle(cx, cy, radii[i], SSD1306_WHITE);
    float a = (now / speeds[i]) * 2 * PI;
    oled.fillCircle(cx + (int)(cos(a) * radii[i]), cy + (int)(sin(a) * radii[i]), 2, SSD1306_WHITE);
  }
}

static void skinDrawCelestialDrift(unsigned long now) {
  const int cx = 64, cy = 32;
  const int starCount = 14;
  float rotation = now / 9000.0f;
  for (int i = 0; i < starCount; i++) {
    unsigned long seed = i * 977 + 131;
    float baseAngle = (seed % 360) * PI / 180.0f;
    float dist = 8 + (seed % 26);
    float a = baseAngle + rotation;
    int x = cx + (int)(cos(a) * dist);
    int y = cy + (int)(sin(a) * dist * 0.6f);
    bool on = ((now + seed) / (400 + (seed % 300))) % 2 == 0;
    if (on) oled.drawPixel(x, y, SSD1306_WHITE);
  }
}

static void skinDrawNightGuardian(unsigned long now) {
  const int cx = 64, cy = 30;
  float breath = (sin(now / 1600.0f) + 1.0f) / 2.0f;
  int glowR = 26 + (int)(breath * 4);
  oled.drawCircle(cx, cy, glowR, SSD1306_WHITE);
  float flap = sin(now / 500.0f);
  int wingDrop = (int)(flap * 6);
  oled.fillTriangle(cx - 3, cy - 4, cx + 3, cy - 4, cx, cy + 8, SSD1306_WHITE);
  oled.drawLine(cx - 3, cy - 2, cx - 24, cy - 2 + wingDrop, SSD1306_WHITE);
  oled.drawLine(cx - 24, cy - 2 + wingDrop, cx - 14, cy + 6, SSD1306_WHITE);
  oled.drawLine(cx - 14, cy + 6, cx - 3, cy, SSD1306_WHITE);
  oled.drawLine(cx + 3, cy - 2, cx + 24, cy - 2 + wingDrop, SSD1306_WHITE);
  oled.drawLine(cx + 24, cy - 2 + wingDrop, cx + 14, cy + 6, SSD1306_WHITE);
  oled.drawLine(cx + 14, cy + 6, cx + 3, cy, SSD1306_WHITE);
}

static void skinDrawFloatingParticles(unsigned long now) {
  const int count = 9;
  for (int i = 0; i < count; i++) {
    unsigned long seed = i * 733 + 91;
    float speedX = 6.0f + (seed % 5);
    float speedY = 3.0f + ((seed / 5) % 4);
    float dirX = (seed % 2 == 0) ? 1.0f : -1.0f;
    float dirY = ((seed / 2) % 2 == 0) ? 1.0f : -1.0f;
    float t = now / 1000.0f;
    int x = ((int)(seed % 128) + (int)(t * speedX * dirX));
    int y = ((int)((seed * 7) % 64) + (int)(t * speedY * dirY));
    x = ((x % 128) + 128) % 128;
    y = ((y % 64) + 64) % 64;
    oled.drawPixel(x, y, SSD1306_WHITE);
    if ((seed % 3) == 0) oled.drawPixel(x + 1, y, SSD1306_WHITE);
  }
}

static void skinDrawGrowingTree(unsigned long now) {
  const int baseX = 64, baseY = 58;
  float sway = sin(now / 1800.0f) * 3.0f;
  oled.drawLine(baseX, baseY, baseX, baseY - 24, SSD1306_WHITE);
  struct Branch { int fromY; int len; float swayMul; };
  Branch branches[4] = {{baseY - 8, 14, 0.6f}, {baseY - 14, 16, 0.9f}, {baseY - 19, 14, 1.2f}, {baseY - 23, 10, 1.5f}};
  for (int i = 0; i < 4; i++) {
    float s = sway * branches[i].swayMul;
    int fx = baseX, fy = branches[i].fromY;
    oled.drawLine(fx, fy, fx - branches[i].len + (int)s, fy - branches[i].len / 2, SSD1306_WHITE);
    oled.drawLine(fx, fy, fx + branches[i].len + (int)s, fy - branches[i].len / 2, SSD1306_WHITE);
  }
}

static void skinDrawFallingLeaves(unsigned long now) {
  const int count = 5;
  for (int i = 0; i < count; i++) {
    unsigned long seed = i * 611 + 47;
    float fallSpeed = 10.0f + (seed % 6);
    unsigned long cycleMs = (unsigned long)((64.0f + 20) / fallSpeed * 1000);
    unsigned long offset = (cycleMs / count) * i;
    float phase = ((now + offset) % cycleMs) / (float)cycleMs;
    int y = (int)(phase * (64 + 20)) - 10;
    int baseX = (int)(seed % 118) + 5;
    int x = baseX + (int)(sin(phase * 6 * PI) * 10);
    oled.drawLine(x, y - 2, x + 2, y, SSD1306_WHITE);
    oled.drawLine(x + 2, y, x, y + 2, SSD1306_WHITE);
    oled.drawLine(x, y + 2, x - 2, y, SSD1306_WHITE);
    oled.drawLine(x - 2, y, x, y - 2, SSD1306_WHITE);
  }
}

static void skinDrawVhsStatic(unsigned long now) {
  for (int y = 4; y < 60; y += 3) {
    oled.drawLine(0, y, 128, y, SSD1306_WHITE);
  }
  unsigned long cycle = now % 5000;
  int glitchY = (int)((cycle / 5000.0f) * 64);
  unsigned long jitterSeed = now / 80;
  int jitterX = (int)(jitterSeed % 7) - 3;
  oled.fillRect(jitterX, glitchY, 128, 4, SSD1306_BLACK);
  oled.drawLine(jitterX, glitchY, jitterX + 128, glitchY, SSD1306_WHITE);
}

static void skinDrawPixelArcade(unsigned long now) {
  bool on = ((now / 500) % 2) == 0;
  if (on) {
    const int cornerLen = 14, inset = 3;
    int corners[4][2] = {{inset, inset}, {128 - inset, inset}, {inset, 64 - inset}, {128 - inset, 64 - inset}};
    for (int c = 0; c < 4; c++) {
      int cx = corners[c][0], cy = corners[c][1];
      int dx = (c % 2 == 0) ? 1 : -1;
      int dy = (c < 2) ? 1 : -1;
      oled.drawLine(cx, cy, cx + cornerLen * dx, cy, SSD1306_WHITE);
      oled.drawLine(cx, cy, cx, cy + cornerLen * dy, SSD1306_WHITE);
      oled.drawLine(cx, cy + dy, cx + cornerLen * dx, cy + dy, SSD1306_WHITE);
      oled.drawLine(cx + dx, cy, cx + dx, cy + cornerLen * dy, SSD1306_WHITE);
    }
  }
  const int cx = 64, cy = 32;
  oled.fillRect(cx - 1, cy - 1, 3, 3, SSD1306_WHITE);
  oled.drawPixel(cx - 3, cy, SSD1306_WHITE);
  oled.drawPixel(cx + 3, cy, SSD1306_WHITE);
  oled.drawPixel(cx, cy - 3, SSD1306_WHITE);
  oled.drawPixel(cx, cy + 3, SSD1306_WHITE);
}

static void skinDrawDataStream(unsigned long now) {
  const int columns = 12;
  for (int c = 0; c < columns; c++) {
    int x = c * (128 / columns) + 4;
    unsigned long seed = c * 419 + 61;
    float speed = 24.0f + (seed % 20);
    unsigned long cycleMs = (unsigned long)((64.0f + 16) / speed * 1000);
    unsigned long offset = (seed % cycleMs);
    float phase = ((now + offset) % cycleMs) / (float)cycleMs;
    int headY = (int)(phase * (64 + 16)) - 8;
    for (int t = 0; t < 4; t++) {
      int y = headY - t * 3;
      if (y >= 0 && y < 64 && (t == 0 || (seed + t) % 2 == 0)) {
        oled.drawPixel(x, y, SSD1306_WHITE);
      }
    }
  }
}

static void skinDrawSleepyCat(unsigned long now) {
  const int cx = 64, cy = 40;
  float breath = sin(now / 1400.0f);
  int bodyR = 20 + (int)(breath * 1.5f);
  oled.drawCircle(cx, cy, bodyR, SSD1306_WHITE);
  const int headX = cx - 6, headY = cy - 18;
  oled.drawCircle(headX, headY, 9, SSD1306_WHITE);
  oled.drawLine(headX - 7, headY - 5, headX - 3, headY - 13, SSD1306_WHITE);
  oled.drawLine(headX - 3, headY - 13, headX - 1, headY - 6, SSD1306_WHITE);
  oled.drawLine(headX + 2, headY - 8, headX + 5, headY - 14, SSD1306_WHITE);
  oled.drawLine(headX + 5, headY - 14, headX + 7, headY - 7, SSD1306_WHITE);
  bool eyesClosed = (now % 5000) > 4700;
  if (eyesClosed) {
    oled.drawLine(headX - 4, headY, headX - 1, headY, SSD1306_WHITE);
    oled.drawLine(headX + 2, headY, headX + 5, headY, SSD1306_WHITE);
  } else {
    oled.drawPixel(headX - 3, headY, SSD1306_WHITE);
    oled.drawPixel(headX + 3, headY, SSD1306_WHITE);
  }
  oled.drawLine(cx + bodyR - 4, cy + 4, cx + bodyR + 4, cy - 6, SSD1306_WHITE);
}

static void skinDrawRobotBuddy(unsigned long now) {
  const int cx = 64, cy = 34, headW = 34, headH = 26;
  float sway = sin(now / 900.0f) * 4.0f;
  int antX = cx, antY = cy - headH / 2;
  oled.drawLine(antX, antY, antX + (int)sway, antY - 12, SSD1306_WHITE);
  oled.drawCircle(antX + (int)sway, antY - 14, 2, SSD1306_WHITE);
  oled.drawRoundRect(cx - headW / 2, cy - headH / 2, headW, headH, 5, SSD1306_WHITE);
  bool eyesClosed = (now % 4000) > 3800;
  int eyeY = cy - 2;
  if (eyesClosed) {
    oled.drawLine(cx - 9, eyeY, cx - 4, eyeY, SSD1306_WHITE);
    oled.drawLine(cx + 4, eyeY, cx + 9, eyeY, SSD1306_WHITE);
  } else {
    oled.fillCircle(cx - 7, eyeY, 3, SSD1306_WHITE);
    oled.fillCircle(cx + 7, eyeY, 3, SSD1306_WHITE);
  }
  oled.drawLine(cx - 6, cy + 8, cx + 6, cy + 8, SSD1306_WHITE);
  oled.fillCircle(cx - headW / 2 - 2, cy, 1, SSD1306_WHITE);
  oled.fillCircle(cx + headW / 2 + 2, cy, 1, SSD1306_WHITE);
}

static void skinDrawSwissGrid(unsigned long now) {
  const int cols = 6, rows = 3, cellW = 128 / cols, cellH = 64 / rows;
  for (int r = 0; r < rows; r++) {
    for (int c = 0; c < cols; c++) {
      oled.drawRect(c * cellW, r * cellH, cellW - 2, cellH - 2, SSD1306_WHITE);
    }
  }
  int totalCells = cols * rows;
  int idx = (int)((now / 1500) % totalCells);
  int ar = idx / cols, ac = idx % cols;
  oled.fillRect(ac * cellW, ar * cellH, cellW - 2, cellH - 2, SSD1306_WHITE);
}

static void skinDrawOrbitingPlanets(unsigned long now) {
  const int cx = 64, cy = 32, orbitRx = 40, orbitRy = 16;
  oled.fillCircle(cx, cy, 6, SSD1306_WHITE);
  for (int i = 0; i < 36; i += 2) {
    float a = i * 10 * PI / 180.0f;
    oled.drawPixel(cx + (int)(cos(a) * orbitRx), cy + (int)(sin(a) * orbitRy), SSD1306_WHITE);
  }
  float a = now / 4000.0f;
  int px = cx + (int)(cos(a) * orbitRx);
  int py = cy + (int)(sin(a) * orbitRy);
  oled.fillCircle(px, py, 3, SSD1306_WHITE);
}

static void skinDrawSoftPulseDot(unsigned long now) {
  const int cx = 64, cy = 32;
  oled.fillCircle(cx, cy, 3, SSD1306_WHITE);
  const unsigned long cycleMs = 2600;
  float phase = (now % cycleMs) / (float)cycleMs;
  int haloR = 3 + (int)(phase * 24);
  if (phase < 0.85f) oled.drawCircle(cx, cy, haloR, SSD1306_WHITE);
}

static void skinDrawRaindropRipples(unsigned long now) {
  const int drops = 3;
  const unsigned long cycleMs = 2400;
  for (int i = 0; i < drops; i++) {
    unsigned long seed = i * 853 + 29;
    unsigned long offset = (cycleMs / drops) * i;
    float phase = ((now + offset) % cycleMs) / (float)cycleMs;
    int landX = 24 + (int)(seed % 80);
    int landY = 16 + (int)((seed * 3) % 32);
    if (phase < 0.35f) {
      int dropY = (int)(phase / 0.35f * landY);
      oled.drawLine(landX, dropY > 3 ? dropY - 3 : 0, landX, dropY, SSD1306_WHITE);
    } else {
      float rp = (phase - 0.35f) / 0.65f;
      int r = (int)(rp * 18);
      if (r > 0) oled.drawCircle(landX, landY, r, SSD1306_WHITE);
    }
  }
}

static void skinDrawDotMatrixPrint(unsigned long now) {
  const unsigned long cycleMs = 3500;
  float phase = (now % cycleMs) / (float)cycleMs;
  int headY = (int)(phase * 64);
  for (int y = 4; y <= headY; y += 6) {
    for (int x = 8; x < 120; x += 8) {
      unsigned long seed = (x * 7 + y * 13);
      if ((seed % 3) != 0) oled.drawPixel(x, y, SSD1306_WHITE);
    }
  }
  oled.drawLine(0, headY, 128, headY, SSD1306_WHITE);
}

static void skinDrawCyberpunkTerminal(unsigned long now) {
  const int inset = 5, bracketLen = 16;
  int corners[4][2] = {{inset, inset}, {128 - inset, inset}, {inset, 64 - inset}, {128 - inset, 64 - inset}};
  for (int c = 0; c < 4; c++) {
    int cx = corners[c][0], cy = corners[c][1];
    int dx = (c % 2 == 0) ? 1 : -1;
    int dy = (c < 2) ? 1 : -1;
    oled.drawLine(cx, cy, cx + bracketLen * dx, cy, SSD1306_WHITE);
    oled.drawLine(cx, cy, cx, cy + bracketLen * dy, SSD1306_WHITE);
  }
  const int mx = 64, my = 32;
  oled.drawLine(mx, my - 6, mx + 6, my, SSD1306_WHITE);
  oled.drawLine(mx + 6, my, mx, my + 6, SSD1306_WHITE);
  oled.drawLine(mx, my + 6, mx - 6, my, SSD1306_WHITE);
  oled.drawLine(mx - 6, my, mx, my - 6, SSD1306_WHITE);
  int scanY = (int)((now % 2000) / 2000.0f * 64);
  oled.drawLine(inset, scanY, 128 - inset, scanY, SSD1306_WHITE);
}

static void skinDrawWatchdog(unsigned long now) {
  const int hx = 54, hy = 30;
  oled.drawCircle(hx, hy, 10, SSD1306_WHITE);
  oled.drawLine(hx - 8, hy - 6, hx - 12, hy - 16, SSD1306_WHITE);
  oled.drawLine(hx - 12, hy - 16, hx - 3, hy - 9, SSD1306_WHITE);
  oled.drawLine(hx + 6, hy - 8, hx + 11, hy - 17, SSD1306_WHITE);
  oled.drawLine(hx + 11, hy - 17, hx + 9, hy - 6, SSD1306_WHITE);
  oled.drawLine(hx + 8, hy + 2, hx + 16, hy + 4, SSD1306_WHITE);
  oled.drawLine(hx + 16, hy + 4, hx + 16, hy + 8, SSD1306_WHITE);
  oled.drawLine(hx + 16, hy + 8, hx + 7, hy + 7, SSD1306_WHITE);
  oled.fillCircle(hx + 1, hy - 2, 1, SSD1306_WHITE);
  oled.drawLine(hx - 8, hy + 8, hx - 22, hy + 16, SSD1306_WHITE);
  oled.drawLine(hx - 22, hy + 16, hx - 24, hy + 34, SSD1306_WHITE);
  oled.drawLine(hx - 24, hy + 34, hx + 10, hy + 34, SSD1306_WHITE);
  oled.drawLine(hx + 10, hy + 34, hx + 8, hy + 8, SSD1306_WHITE);
  float wag = sin(now / 550.0f) * 14.0f;
  oled.drawLine(hx - 22, hy + 18, hx - 22 + (int)wag, hy + 4, SSD1306_WHITE);
}

static void skinDrawMinimalistGauge(unsigned long now) {
  const int cx = 64, cy = 36, r = 26;
  const float startDeg = 160, sweepDeg = 220;
  for (int i = 0; i <= 60; i++) {
    float a = (startDeg + sweepDeg * i / 60.0f) * PI / 180.0f;
    int x = cx + (int)(cos(a) * r), y = cy + (int)(sin(a) * r);
    oled.drawPixel(x, y, SSD1306_WHITE);
  }
  float phase = (sin(now / 2600.0f) + 1.0f) / 2.0f;
  float needleA = (startDeg + sweepDeg * phase) * PI / 180.0f;
  oled.drawLine(cx, cy, cx + (int)(cos(needleA) * (r - 4)), cy + (int)(sin(needleA) * (r - 4)), SSD1306_WHITE);
  oled.fillCircle(cx, cy, 2, SSD1306_WHITE);
}

static void skinDrawCorporateTicker(unsigned long now) {
  oled.drawLine(0, 34, 128, 34, SSD1306_WHITE);
  int scrollOffset = (int)((now / 30) % 160);
  const int barCount = 16, spacing = 10;
  for (int i = -1; i < barCount; i++) {
    int x = i * spacing - scrollOffset + 160;
    x = ((x % 160) + 160) % 160 - 16;
    unsigned long seed = (x / spacing) * 331 + 71;
    int h = 3 + (int)(seed % 20);
    bool up = (seed % 2) == 0;
    if (up) oled.drawLine(x, 34, x, 34 - h, SSD1306_WHITE);
    else oled.drawLine(x, 34, x, 34 + h, SSD1306_WHITE);
  }
}

static void skinDrawBlueprint(unsigned long now) {
  for (int x = 0; x < 128; x += 16) oled.drawLine(x, 0, x, 64, SSD1306_WHITE);
  for (int y = 0; y < 64; y += 16) oled.drawLine(0, y, 128, y, SSD1306_WHITE);
  const int pts[6][2] = {{44, 44}, {44, 24}, {64, 10}, {84, 24}, {84, 44}, {44, 44}};
  const unsigned long cycleMs = 3000;
  float phase = (now % cycleMs) / (float)cycleMs;
  float totalSegs = 5.0f;
  float drawnSegs = phase * totalSegs;
  for (int i = 0; i < 5; i++) {
    if (drawnSegs >= i + 1) {
      oled.drawLine(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], SSD1306_WHITE);
    } else if (drawnSegs > i) {
      float segPhase = drawnSegs - i;
      int mx = pts[i][0] + (int)((pts[i + 1][0] - pts[i][0]) * segPhase);
      int my = pts[i][1] + (int)((pts[i + 1][1] - pts[i][1]) * segPhase);
      oled.drawLine(pts[i][0], pts[i][1], mx, my, SSD1306_WHITE);
    }
  }
}

static void skinDrawZenGarden(unsigned long now) {
  float drift = now / 3000.0f;
  for (int row = 0; row < 8; row++) {
    int y = row * 8 + 4;
    int prevX = 0, prevY = y;
    for (int x = 0; x <= 128; x += 4) {
      float t = (x / 20.0f) + drift + row * 0.3f;
      int wy = y + (int)(sin(t) * 3);
      if (x > 0) oled.drawLine(prevX, prevY, x, wy, SSD1306_WHITE);
      prevX = x; prevY = wy;
    }
  }
  oled.fillCircle(96, 20, 5, SSD1306_BLACK);
  oled.drawCircle(96, 20, 5, SSD1306_WHITE);
}

static void skinDrawPolarAurora(unsigned long now) {
  const int ribbons = 5;
  for (int i = 0; i < ribbons; i++) {
    float baseX = 14 + i * 25;
    float speed = 1400.0f + i * 260.0f;
    int prevX = (int)baseX, prevY = 0;
    for (int y = 0; y <= 64; y += 4) {
      float t = (y / 12.0f) + (now / speed) + i;
      int x = (int)(baseX + sin(t) * 10);
      if (y > 0) oled.drawLine(prevX, prevY, x, y, SSD1306_WHITE);
      prevX = x; prevY = y;
    }
  }
}

void drawIdleScreen(unsigned long now) {
  oled.clearDisplay();
  switch (cfg.displaySkin) {
    case 1: skinDrawBarGauge(now); break;
    case 2: skinDrawRadarSweep(now); break;
    case 3: skinDrawMinimalShield(now); break;
    case 4: skinDrawSecurityHud(now); break;
    case 5: skinDrawSonarPulse(now); break;
    case 6: skinDrawRetroTerminal(now); break;
    case 7: skinDrawGridDashboard(now); break;
    case 8: skinDrawAnalogGauge(now); break;
    case 9: skinDrawBigDigit(now); break;
    case 10: skinDrawHeartbeat(now); break;
    case 11: skinDrawTachometer(now); break;
    case 12: skinDrawThermometer(now); break;
    case 13: skinDrawEqualizer(now); break;
    case 14: skinDrawVuMeter(now); break;
    case 15: skinDrawDigitalMatrix(now); break;
    case 16: skinDrawCrtScanlines(now); break;
    case 17: skinDrawOrbitMonitor(now); break;
    case 18: skinDrawRippleWave(now); break;
    case 19: skinDrawCompassDial(now); break;
    case 20: skinDrawPixelGuard(now); break;
    case 21: skinDrawMatrixRain(now); break;
    case 22: skinDrawFingerprintScan(now); break;
    case 23: skinDrawCombinationLock(now); break;
    case 24: skinDrawFlameAlert(now); break;
    case 25: skinDrawFrostIdle(now); break;
    case 26: skinDrawLightningPulse(now); break;
    case 27: skinDrawStarField(now); break;
    case 28: skinDrawHourglassTimer(now); break;
    case 29: skinDrawConstellation(now); break;
    case 30: skinDrawBreathingCircle(now); break;
    case 31: skinDrawInkRipple(now); break;
    case 32: skinDrawMoonPhases(now); break;
    case 33: skinDrawAuroraWaves(now); break;
    case 34: skinDrawCassetteReels(now); break;
    case 35: skinDrawTuningDial(now); break;
    case 36: skinDrawHoloGrid(now); break;
    case 37: skinDrawOrbitalRingsPremium(now); break;
    case 38: skinDrawCelestialDrift(now); break;
    case 39: skinDrawNightGuardian(now); break;
    case 40: skinDrawFloatingParticles(now); break;
    case 41: skinDrawGrowingTree(now); break;
    case 42: skinDrawFallingLeaves(now); break;
    case 43: skinDrawVhsStatic(now); break;
    case 44: skinDrawPixelArcade(now); break;
    case 45: skinDrawDataStream(now); break;
    case 46: skinDrawSleepyCat(now); break;
    case 47: skinDrawRobotBuddy(now); break;
    case 48: skinDrawSwissGrid(now); break;
    case 49: skinDrawOrbitingPlanets(now); break;
    case 50: skinDrawSoftPulseDot(now); break;
    case 51: skinDrawRaindropRipples(now); break;
    case 52: skinDrawDotMatrixPrint(now); break;
    case 53: skinDrawCyberpunkTerminal(now); break;
    case 54: skinDrawWatchdog(now); break;
    case 55: skinDrawMinimalistGauge(now); break;
    case 56: skinDrawCorporateTicker(now); break;
    case 57: skinDrawBlueprint(now); break;
    case 58: skinDrawZenGarden(now); break;
    case 59: skinDrawPolarAurora(now); break;
    default: skinDrawClassic(now); break;
  }
  oled.display();
}

// ---------------------------------------------------------------------
// ALERT screen
// ---------------------------------------------------------------------
void drawAlertScreen(unsigned long now) {
  bool flashOn = ((now / 220) % 2) == 0;
  oled.clearDisplay();

  uint16_t bg = flashOn ? SSD1306_WHITE : SSD1306_BLACK;
  uint16_t fg = flashOn ? SSD1306_BLACK : SSD1306_WHITE;
  if (flashOn) oled.fillRect(0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, bg);

  int bl = 8;
  oled.drawFastHLine(0, 0, bl, fg);        oled.drawFastVLine(0, 0, bl, fg);
  oled.drawFastHLine(SCREEN_WIDTH - bl, 0, bl, fg);
  oled.drawFastVLine(SCREEN_WIDTH - 1, 0, bl, fg);
  oled.drawFastHLine(0, SCREEN_HEIGHT - 1, bl, fg);
  oled.drawFastVLine(0, SCREEN_HEIGHT - bl, bl, fg);
  oled.drawFastHLine(SCREEN_WIDTH - bl, SCREEN_HEIGHT - 1, bl, fg);
  oled.drawFastVLine(SCREEN_WIDTH - 1, SCREEN_HEIGHT - bl, bl, fg);

  drawCenteredText("! ALERT !", 4, 2, fg);

  String nameLine, idLine;
  if (lastTriggerSensorIdx >= 0 && sensors[lastTriggerSensorIdx].ip.length() > 0) {
    nameLine = sensors[lastTriggerSensorIdx].name.length() ? sensors[lastTriggerSensorIdx].name : String("Sensor");
    idLine = sensors[lastTriggerSensorIdx].id;
  } else {
    nameLine = (currentPattern == 1) ? "Motion Detected" : "Sustained Activity";
    idLine = "";
  }
  if (nameLine.length() > 20) nameLine = nameLine.substring(0, 20);
  if (idLine.length() > 20) idLine = idLine.substring(0, 20);
  if (idLine.equalsIgnoreCase(nameLine)) idLine = "";

  drawCenteredText(nameLine.c_str(), 30, 1, fg);
  if (idLine.length() > 0) drawCenteredText(idLine.c_str(), 42, 1, fg);

  unsigned long remain = 0;
  if (now - buzzStartMillis < buzzDurationMs) {
    remain = (buzzDurationMs - (now - buzzStartMillis)) / 1000 + 1;
  }
  oled.setTextSize(1);
  oled.setTextColor(fg);
  oled.setCursor(3, 56);
  const char* patNames[] = {"", "CONT ", "SLOW ", "FAST ", "BURST"};
  oled.print((currentPattern >= 1 && currentPattern <= PATTERN_COUNT) ? patNames[currentPattern] : "----");
  char rem[10];
  snprintf(rem, sizeof(rem), "%lus", remain);
  int16_t x1, y1; uint16_t w, h;
  oled.getTextBounds(rem, 0, 0, &x1, &y1, &w, &h);
  oled.setCursor(SCREEN_WIDTH - w - 3, 56);
  oled.print(rem);

  oled.display();
}

unsigned long identifyUntilMillis = 0; // set by /identify handler; 0 = not identifying

void updateDisplay() {
  if (!oledAvailable) return;
  unsigned long now = millis();

  if (identifyUntilMillis > 0) {
    if (static_cast<int32_t>(now - identifyUntilMillis) < 0) {
      oled.ssd1306_command(SSD1306_DISPLAYON); // force the panel on even if the user had it set to off
      oled.clearDisplay();
      if ((now / 300) % 2 == 0) {
        drawCenteredText("IDENTIFY", 20, 2, SSD1306_WHITE);
        drawCenteredText(cfg.name, 44, 1, SSD1306_WHITE);
      }
      oled.display();
      return;
    }
    identifyUntilMillis = 0; // flash window over, resume normal display
    oled.ssd1306_command(oledOn ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF); // restore whatever the saved on/off preference actually was
  }

  if (apMode && !buzzActive) {
    EsgOled::setup(oled, "BUZZER UNIT", (String(AP_SSID) + "-" + String(ESP.getChipId(), HEX)).c_str());
    return;
  }

  if (!oledOn) return;

  if (buzzActive && !cfg.buzzerPaused && !buzzerEStopActive) {
    dispState = DISP_ALERT;
  } else if (dispState == DISP_ALERT) {
    dispState = DISP_IDLE;
  }

  if (dispState == DISP_BOOT_IP) {
    if (now - bootIpShownAt >= 900) {
      dispState = DISP_IDLE;
    } else {
      drawBootIpScreen();
      return;
    }
  }

  if (dispState == DISP_ALERT) {
    drawAlertScreen(now);
  } else {
    drawIdleScreen(now);
  }
}

// ---------------------------------------------------------------------
// Button: single click toggles OLED on/off
// ---------------------------------------------------------------------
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
    } else {
      // Released — only toggle OLED if this was a short press (the long
      // press already did its own action below, while still held).
      if (!buttonLongPressTriggered) {
        oledOn = !oledOn;
        if (oledOn) {
          oled.ssd1306_command(SSD1306_DISPLAYON);
          updateDisplay();
        } else {
          oled.ssd1306_command(SSD1306_DISPLAYOFF);
        }
      }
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
void handleOledOn() {
  if (!checkAuth()) return;
  oledOn = true;
  oled.ssd1306_command(SSD1306_DISPLAYON);
  updateDisplay();
  server.send(200, "text/plain", "OK");
}
void handleOledOff() {
  if (!checkAuth()) return;
  oledOn = false;
  oled.ssd1306_command(SSD1306_DISPLAYOFF);
  server.send(200, "text/plain", "OK");
}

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
static const char SETUP_HTML[] PROGMEM = R"SETUPPAGE(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the ESG Android app and choose Set up a new device. Enter the eight-digit code shown on the device OLED. This page does not accept Wi-Fi passwords.</p><p>Public firmware requires USB provisioning; use the private identity build for app setup.</p></body></html>)SETUPPAGE";

// ---------------------------------------------------------------------
// Main dashboard — full-width desktop layout matching Sensor Unit style
// ---------------------------------------------------------------------
static const char DASHBOARD_HTML[] PROGMEM = R"HTMLPAGE(
<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1, viewport-fit=cover">
<meta name="theme-color" content="#f7f6f2">
<title>Buzzer Unit</title>
<link rel="icon" href="data:image/svg+xml,<svg xmlns=%22http://www.w3.org/2000/svg%22 viewBox=%220 0 24 24%22><path fill=%22%232563eb%22 d=%22M6 18V13a6 6 0 0 1 12 0v5%22 stroke=%22%232563eb%22 stroke-width=%222%22 fill=%22none%22/></svg>">
<link rel="preconnect" href="https://fonts.googleapis.com">
<link rel="preconnect" href="https://fonts.gstatic.com" crossorigin>
<link href="https://fonts.googleapis.com/css2?family=Inter:wght@400;500;600;700;800&display=swap" rel="stylesheet">
<style>
*{box-sizing:border-box;margin:0;padding:0;-webkit-tap-highlight-color:transparent;}
:root{
  --bg:#f7f6f2; --surface:#ffffff; --surface-2:#fbfaf6; --line:#e7e4dc; --line-2:#d9d5ca;
  --ink:#111418; --ink-2:#3e4550; --ink-3:#6b7280; --ink-mute:#98a0ac;
  --blue:#2563eb; --blue-2:#1d4ed8; --blue-soft:#eaf1ff;
  --green:#059669; --green-soft:#e6f6ee;
  --amber:#b45309; --amber-soft:#fdf2d7;
  --red:#dc2626; --red-soft:#fdecec;
  --violet:#7c3aed; --violet-soft:#f1eafe;
  --teal:#0d9488; --teal-soft:#e3f7f4;
  --orange:#ea580c; --orange-soft:#fef1e6;
  --radius:14px; --radius-lg:20px;
  --shadow-sm:0 1px 2px rgba(15,23,42,.04),0 1px 1px rgba(15,23,42,.03);
  --shadow-md:0 4px 14px -6px rgba(15,23,42,.10),0 2px 6px -2px rgba(15,23,42,.06);
  --shadow-hover:0 10px 26px -10px rgba(15,23,42,.16),0 3px 8px -3px rgba(15,23,42,.08);
}
@media (prefers-color-scheme:dark){
  :root{
    --bg:#0f1115; --surface:#171a21; --surface-2:#1c2028; --line:#252a34; --line-2:#323947;
    --ink:#eef1f6; --ink-2:#c6ccd6; --ink-3:#8a93a1; --ink-mute:#5a626e;
    --blue-soft:#152238; --green-soft:#0f2820; --amber-soft:#2a1f0b; --red-soft:#2a1414;
    --violet-soft:#241a3a; --teal-soft:#0d2624; --orange-soft:#2c1a0d;
    --shadow-md:0 6px 20px -6px rgba(0,0,0,.5);
    --shadow-hover:0 10px 30px -8px rgba(0,0,0,.6);
  }
}
:root[data-theme="light"]{
  --bg:#f7f6f2; --surface:#ffffff; --surface-2:#fbfaf6; --line:#e7e4dc; --line-2:#d9d5ca;
  --ink:#111418; --ink-2:#3e4550; --ink-3:#6b7280; --ink-mute:#98a0ac;
  --blue-soft:#eaf1ff; --green-soft:#e6f6ee; --amber-soft:#fdf2d7; --red-soft:#fdecec;
  --violet-soft:#f1eafe; --teal-soft:#e3f7f4; --orange-soft:#fef1e6;
  --shadow-md:0 4px 14px -6px rgba(15,23,42,.10),0 2px 6px -2px rgba(15,23,42,.06);
  --shadow-hover:0 10px 26px -10px rgba(15,23,42,.16),0 3px 8px -3px rgba(15,23,42,.08);
}
:root[data-theme="dark"]{
  --bg:#0f1115; --surface:#171a21; --surface-2:#1c2028; --line:#252a34; --line-2:#323947;
  --ink:#eef1f6; --ink-2:#c6ccd6; --ink-3:#8a93a1; --ink-mute:#5a626e;
  --blue-soft:#152238; --green-soft:#0f2820; --amber-soft:#2a1f0b; --red-soft:#2a1414;
  --violet-soft:#241a3a; --teal-soft:#0d2624; --orange-soft:#2c1a0d;
  --shadow-md:0 6px 20px -6px rgba(0,0,0,.5);
  --shadow-hover:0 10px 30px -8px rgba(0,0,0,.6);
}
html{background:var(--bg);}
*{transition:background-color .25s ease,border-color .25s ease,color .25s ease,box-shadow .25s ease;}
html,body{background:var(--bg);color:var(--ink);font-family:'Inter',system-ui,-apple-system,'Segoe UI',Roboto,sans-serif;-webkit-font-smoothing:antialiased;font-feature-settings:"cv11","ss01";}
body{min-height:100vh;padding:0 0 40px;font-size:14px;line-height:1.45;}

/* Icon system */
.i{width:20px;height:20px;stroke:currentColor;fill:none;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;flex:none;}
.i-sm{width:16px;height:16px;}
.i-lg{width:28px;height:28px;}

/* Shell */
.shell{width:100%;max-width:none;margin:0;padding:16px;}
@media(min-width:720px){.shell{padding:24px 32px;}}
@media(min-width:1440px){.shell{padding:28px 56px;}}

/* Top bar */
.topbar{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:6px;flex-wrap:wrap;}
.brand{display:flex;align-items:center;gap:10px;min-width:0;}
.brand .logo{width:36px;height:36px;border-radius:10px;background:var(--blue);color:#fff;display:grid;place-items:center;flex:none;}
.brand h1{font-size:15px;font-weight:700;letter-spacing:-.01em;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;}
.brand .sub{font-size:11px;color:var(--ink-3);font-weight:500;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;max-width:220px;}
.header-right{display:flex;align-items:center;gap:8px;flex-wrap:wrap;justify-content:flex-end;}
.theme-toggle{width:34px;height:34px;border-radius:10px;border:1px solid var(--line);background:var(--surface);color:var(--ink-2);display:grid;place-items:center;cursor:pointer;flex:none;}
.theme-toggle:hover{border-color:var(--line-2);background:var(--surface-2);color:var(--ink);}
.theme-toggle .i{width:17px;height:17px;}
.theme-toggle:active{transform:scale(.92);}

/* Card */
.card{background:var(--surface);border:1px solid var(--line);border-radius:var(--radius-lg);padding:18px;box-shadow:var(--shadow-sm);margin-bottom:14px;}
.card-title{font-size:11px;text-transform:uppercase;letter-spacing:.14em;color:var(--ink-3);font-weight:700;margin-bottom:12px;display:flex;align-items:center;gap:8px;}
.card-title .i{color:var(--ink-3);width:15px;height:15px;}

/* Hero status */
.hero{position:relative;overflow:hidden;padding:26px 22px;text-align:center;background:
  radial-gradient(ellipse 640px 260px at 12% -10%, var(--blue-soft) 0%, transparent 60%),
  radial-gradient(ellipse 480px 240px at 105% 10%, var(--violet-soft) 0%, transparent 55%),
  var(--surface);}
.hero-chip{display:inline-flex;align-items:center;gap:6px;font-size:10.5px;font-weight:700;letter-spacing:.06em;text-transform:uppercase;color:var(--ink-3);background:var(--surface-2);border:1px solid var(--line);padding:4px 10px;border-radius:999px;margin-bottom:14px;}
.hero-chip .dot{width:6px;height:6px;border-radius:50%;background:var(--ink-mute);}
.hero .state-ic{width:72px;height:72px;border-radius:20px;display:grid;place-items:center;margin:0 auto 14px;background:var(--blue-soft);color:var(--blue);}
.hero .state-ic .i{width:38px;height:38px;stroke-width:1.5;}
#stBuzz{font-size:24px;font-weight:800;letter-spacing:-.02em;color:var(--ink);}
.v{font-weight:700;}
.good{color:var(--green);} .warn{color:var(--amber);} .bad{color:var(--red);}
.hero-substats{display:flex;align-items:stretch;gap:0;width:100%;max-width:520px;margin:18px auto 0;border-top:1px solid var(--line);padding-top:16px;flex-wrap:wrap;}
.hero-substat{flex:1;min-width:110px;text-align:center;padding:4px 10px;}
.hero-substat+.hero-substat{border-left:1px solid var(--line);}
.hero-substat-lbl{font-size:9.5px;text-transform:uppercase;letter-spacing:.08em;color:var(--ink-mute);font-weight:700;}
.hero-substat-val{font-size:14.5px;font-weight:700;color:var(--ink-2);margin-top:3px;}

/* Data rows */
.row{display:flex;justify-content:space-between;align-items:center;gap:10px;padding:10px 0;border-bottom:1px solid var(--line);font-size:13px;}
.row:last-child{border-bottom:none;}
.row .v{font-weight:700;color:var(--ink);text-align:right;}

/* Buttons */
.btn{font-family:inherit;font-size:14px;font-weight:600;padding:12px 18px;border:1px solid var(--line);border-radius:12px;background:var(--surface);color:var(--ink);cursor:pointer;transition:.12s;display:inline-flex;align-items:center;justify-content:center;gap:8px;}
.btn:hover{border-color:var(--line-2);background:var(--surface-2);}
.btn:active{transform:scale(.98);}
.btn-primary{background:var(--blue);color:#fff;border-color:transparent;}
.btn-primary:hover{background:var(--blue-2);border-color:transparent;}
.btn-danger{background:var(--red);color:#fff;border-color:transparent;}
.btn-danger:hover{background:#b91c1c;border-color:transparent;}
.btn-outline-danger{background:transparent;color:var(--red);border-color:var(--red);}
.btn-outline-danger:hover{background:var(--red-soft);border-color:var(--red);}
.btn-block{width:100%;margin:6px 0;}
.btn-row{display:flex;gap:10px;}
.btn-row .btn{flex:1;}
.btn-small{padding:6px 12px;font-size:11.5px;width:auto;margin:0;}

/* Quick control tiles (wrapper divs so JS className churn on the inner
   button never affects the tile's card styling — only the button's own
   color state, matching original active/red behavior) */
.qc-grid{display:grid;grid-template-columns:1fr 1fr 1fr;gap:10px;}
@media(max-width:520px){.qc-grid{grid-template-columns:1fr 1fr;}}
.qc-tile{background:var(--surface-2);border:1px solid var(--line);border-radius:12px;padding:10px;}
#oledBtn,#pauseBtn,#estopBtn{display:flex;align-items:center;justify-content:center;gap:8px;width:100%;padding:13px 10px;border-radius:10px;border:1px solid var(--line);background:var(--surface);color:var(--ink-2);font-weight:700;font-size:13px;cursor:pointer;font-family:inherit;text-align:center;}
#oledBtn:hover,#pauseBtn:hover,#estopBtn:hover{border-color:var(--line-2);background:var(--surface-2);}
#oledBtn:active,#pauseBtn:active,#estopBtn:active{transform:scale(.97);}
#estopBtn{border-color:var(--red);color:var(--red);}
.btn-active-red{background:var(--red)!important;color:#fff!important;border-color:transparent!important;}
.btn-active{background:var(--amber)!important;color:#fff!important;border-color:transparent!important;}

/* Forms */
.field{margin:10px 0;}
.field label{display:block;font-size:12px;font-weight:600;color:var(--ink-2);margin-bottom:6px;}
input,select,textarea{width:100%;padding:11px 13px;margin:2px 0;border-radius:10px;border:1px solid var(--line-2);background:var(--surface-2);color:var(--ink);font-size:13.5px;font-family:inherit;transition:.12s;}
textarea{resize:vertical;min-height:70px;}
input:focus,select:focus,textarea:focus{outline:none;border-color:var(--blue);box-shadow:0 0 0 3px var(--blue-soft);}
input::placeholder{color:var(--ink-mute);}
.pwd-wrap{position:relative;}
.pwd-wrap>span{position:absolute;right:12px;top:50%;transform:translateY(-50%);cursor:pointer;color:var(--blue);font-size:11px;font-weight:700;letter-spacing:.06em;user-select:none;}
.form-actions{display:flex;gap:8px;flex-wrap:wrap;margin-top:8px;}
.form-actions .btn{flex:1;min-width:140px;}
.helper{font-size:12px;color:var(--ink-3);margin:4px 0 10px;line-height:1.5;}
.section-lbl{font-size:10px;text-transform:uppercase;letter-spacing:.14em;color:var(--blue);font-weight:700;margin:16px 0 6px;}
.section-lbl:first-child{margin-top:0;}

/* Sensor blocks (rendered by unchanged JS: sensorRow()) */
.sensor-block{background:var(--surface-2);border:1px solid var(--line);border-radius:10px;padding:4px 12px;margin-bottom:10px;}
.sensor-block .row{padding:8px 0;font-size:12.5px;}

/* Activity timeline (rendered by unchanged JS: logEvent()) */
.tl-item{display:flex;gap:10px;font-size:12.5px;padding:8px 4px;border-bottom:1px dashed var(--line);align-items:baseline;}
.tl-item:last-child{border-bottom:none;}
.tl-time{color:var(--ink-3);font-weight:600;flex:none;font-variant-numeric:tabular-nums;}
.tl-empty{color:var(--ink-mute);font-size:12.5px;padding:14px 4px;text-align:center;}

/* Collapsible cards (Diagnostics / Danger Zone) */
.collapsible-head{display:flex;justify-content:space-between;align-items:center;cursor:pointer;}
.collapsible-body{max-height:0;overflow:hidden;transition:max-height .4s ease;}
.collapsible-body.open{max-height:3000px;margin-top:12px;}
.chev{transition:transform .3s;color:var(--ink-3);}
.collapsible-head.open .chev{transform:rotate(180deg);}
.card.danger-card{border-color:var(--red);}
.card.danger-card .card-title{color:var(--red);}
.card.danger-card .card-title .i{color:var(--red);}

/* Toast */
#toast{position:fixed;bottom:20px;left:16px;right:16px;text-align:center;z-index:999;pointer-events:none;}
.toastmsg{display:inline-block;background:var(--ink);color:var(--surface);padding:11px 18px;border-radius:12px;font-size:13px;font-weight:600;box-shadow:0 12px 30px -8px rgba(0,0,0,.35);animation:slideUp .25s ease;}
@keyframes slideUp{from{opacity:0;transform:translateY(10px);}to{opacity:1;transform:none;}}

@media (prefers-reduced-motion: reduce){
  *,*::before,*::after{animation:none!important;transition:none!important;}
}
</style>
<style id="esg-product-upgrade">
:focus-visible{outline:3px solid #0d9488;outline-offset:3px}
button:disabled{cursor:wait;opacity:.58}
button,.btn{touch-action:manipulation}
@media(max-width:480px){.btn{min-height:36px}.row{overflow-wrap:anywhere}}
@media(prefers-reduced-motion:reduce){*,*::before,*::after{animation-duration:.01ms!important;scroll-behavior:auto!important;transition-duration:.01ms!important}}
</style>
</head>
<body>

<!-- Reusable inline SVG icon defs -->
<svg width="0" height="0" style="position:absolute" aria-hidden="true">
<defs>
<symbol id="ic-siren" viewBox="0 0 24 24"><path d="M6 18V13a6 6 0 0 1 12 0v5"/><rect x="4" y="18" width="16" height="3" rx="1"/><path d="M12 4V2M4.5 7l-1.4-1.4M19.5 7l1.4-1.4"/></symbol>
<symbol id="ic-moon" viewBox="0 0 24 24"><path d="M20 14A8 8 0 0 1 10 4a8 8 0 1 0 10 10z"/></symbol>
<symbol id="ic-sun" viewBox="0 0 24 24"><circle cx="12" cy="12" r="4.2"/><path d="M12 2.5v2.4M12 19.1v2.4M4.2 4.2l1.7 1.7M18.1 18.1l1.7 1.7M2.5 12h2.4M19.1 12h2.4M4.2 19.8l1.7-1.7M18.1 5.9l1.7-1.7"/></symbol>
<symbol id="ic-volume" viewBox="0 0 24 24"><path d="M4 10v4h4l5 4V6l-5 4H4z"/><path d="M17 8a5 5 0 0 1 0 8"/></symbol>
<symbol id="ic-monitor" viewBox="0 0 24 24"><rect x="3" y="4" width="18" height="12" rx="2"/><path d="M8 20h8M12 16v4"/></symbol>
<symbol id="ic-pause" viewBox="0 0 24 24"><rect x="6" y="4" width="4" height="16" rx="1"/><rect x="14" y="4" width="4" height="16" rx="1"/></symbol>
<symbol id="ic-stop" viewBox="0 0 24 24"><circle cx="12" cy="12" r="9"/><path d="M8 8l8 8M16 8l-8 8"/></symbol>
<symbol id="ic-radio" viewBox="0 0 24 24"><circle cx="12" cy="12" r="2"/><path d="M8 8a6 6 0 0 0 0 8M16 8a6 6 0 0 1 0 8M5 5a10 10 0 0 0 0 14M19 5a10 10 0 0 1 0 14"/></symbol>
<symbol id="ic-devices" viewBox="0 0 24 24"><rect x="3" y="5" width="12" height="10" rx="1"/><rect x="14" y="10" width="7" height="10" rx="1"/><path d="M6 19h6"/></symbol>
<symbol id="ic-inbox" viewBox="0 0 24 24"><path d="M3 12h5l2 3h4l2-3h5"/><path d="M5 5h14l2 7v7a1 1 0 0 1-1 1H4a1 1 0 0 1-1-1v-7l2-7z"/></symbol>
<symbol id="ic-activity" viewBox="0 0 24 24"><path d="M3 12h4l3-8 4 16 3-8h4"/></symbol>
<symbol id="ic-plus" viewBox="0 0 24 24"><path d="M12 5v14M5 12h14"/></symbol>
<symbol id="ic-save" viewBox="0 0 24 24"><path d="M5 3h11l4 4v14a1 1 0 0 1-1 1H5a1 1 0 0 1-1-1V4a1 1 0 0 1 1-1z"/><path d="M8 3v5h8V3M8 15h8v6H8z"/></symbol>
<symbol id="ic-user" viewBox="0 0 24 24"><circle cx="12" cy="8" r="4"/><path d="M4 21c1-4 5-6 8-6s7 2 8 6"/></symbol>
<symbol id="ic-wifi" viewBox="0 0 24 24"><path d="M2 8.5a15 15 0 0 1 20 0"/><path d="M5 12a11 11 0 0 1 14 0"/><path d="M8.5 15.5a6 6 0 0 1 7 0"/><circle cx="12" cy="19" r="1" fill="currentColor"/></symbol>
<symbol id="ic-lock" viewBox="0 0 24 24"><rect x="5" y="11" width="14" height="10" rx="2"/><path d="M8 11V8a4 4 0 1 1 8 0v3"/></symbol>
<symbol id="ic-clock" viewBox="0 0 24 24"><circle cx="12" cy="12" r="9"/><path d="M12 7v5l3 2"/></symbol>
<symbol id="ic-power" viewBox="0 0 24 24"><path d="M12 3v9"/><path d="M6.4 6.4a8 8 0 1 0 11.2 0"/></symbol>
<symbol id="ic-refresh" viewBox="0 0 24 24"><path d="M20 12a8 8 0 1 1-2.3-5.6"/><path d="M20 4v5h-5"/></symbol>
<symbol id="ic-alert" viewBox="0 0 24 24"><path d="M12 3l10 18H2L12 3z"/><path d="M12 10v5"/><circle cx="12" cy="18" r=".6" fill="currentColor"/></symbol>
</defs>
</svg>

<div class="shell">

  <div class="topbar">
    <div class="brand">
      <div class="logo"><svg class="i" style="width:20px;height:20px;color:#fff"><use href="#ic-siren"/></svg></div>
      <div style="min-width:0">
        <h1>Buzzer Unit</h1>
        <div class="sub" id="fw">Loading...</div>
      </div>
    </div>
    <div class="header-right">
      <button class="theme-toggle" id="themeToggle" onclick="toggleTheme()" aria-label="Toggle day/night theme">
        <svg class="i"><use href="#ic-moon" id="themeIconRef"/></svg>
      </button>
    </div>
  </div>

  <!-- Status hero -->
  <div class="card hero">
    <div class="hero-chip"><span class="dot"></span><span>Live status</span></div>
    <div class="state-ic"><svg class="i"><use href="#ic-siren"/></svg></div>
    <div id="stBuzz">--</div>
    <div class="hero-substats">
      <div class="hero-substat">
        <div class="hero-substat-lbl">Pattern</div>
        <div class="hero-substat-val" id="stPattern">--</div>
      </div>
      <div class="hero-substat">
        <div class="hero-substat-lbl">Last Buzz</div>
        <div class="hero-substat-val" id="stLast">--</div>
      </div>
      <div class="hero-substat">
        <div class="hero-substat-lbl">WiFi SSID</div>
        <div class="hero-substat-val" id="stSsid">--</div>
      </div>
      <div class="hero-substat">
        <div class="hero-substat-lbl">Dashboard IP</div>
        <div class="hero-substat-val" id="stIp">--</div>
      </div>
    </div>
  </div>

  <div class="card">
    <div class="card-title"><svg class="i"><use href="#ic-volume"/></svg>Test Buzzer (all patterns)</div>
    <select id="testPattern">
      <option value="1">1 — Continuous</option>
      <option value="2">2 — Slow Pulse</option>
      <option value="3">3 — Fast Pulse</option>
      <option value="4">4 — Double-Beep Burst</option>
    </select>
    <button class="btn btn-primary btn-block" onclick="testBuzz()"><svg class="i i-sm" style="color:#fff"><use href="#ic-volume"/></svg> Test Selected Pattern</button>
  </div>

  <div class="card">
    <div class="card-title"><svg class="i"><use href="#ic-power"/></svg>Controls</div>
    <div class="qc-grid">
      <div class="qc-tile"><button id="oledBtn" onclick="toggleOled()"><svg class="i i-sm"><use href="#ic-monitor"/></svg> OLED ON/OFF</button></div>
      <div class="qc-tile"><button id="pauseBtn" onclick="togglePause()"><svg class="i i-sm"><use href="#ic-pause"/></svg> Pause / Resume</button></div>
      <div class="qc-tile"><button id="estopBtn" onclick="toggleEstop()"><svg class="i i-sm"><use href="#ic-stop"/></svg> Emergency Stop (5 min)</button></div>
    </div>
  </div>

  <div class="card">
    <div class="card-title"><svg class="i"><use href="#ic-radio"/></svg>Connected Sensors, <span id="sensorCount">0/5</span></div>
    <div id="sensorInfo">--</div>
    <div style="margin-top:8px;font-size:13px;opacity:0.7;">To connect a sensor to this buzzer, add this buzzer's IP from that sensor's own dashboard (or use the app's Device Connections screen).</div>
  </div>

  <div class="card">
    <div class="card-title"><svg class="i"><use href="#ic-activity"/></svg>Recent Sensor Callers</div>
    <div id="callers">--</div>
  </div>

  <div class="card">
    <div class="card-title"><svg class="i"><use href="#ic-activity"/></svg>Activity Timeline</div>
    <div id="timeline"><div class="tl-empty">Waiting for events...</div></div>
  </div>

  <div class="card">
    <div class="collapsible-head" onclick="this.classList.toggle('open');document.getElementById('diagBody').classList.toggle('open')">
      <div class="card-title" style="margin:0"><svg class="i"><use href="#ic-refresh"/></svg>Diagnostics</div>
      <span class="chev"><svg class="i i-sm"><use href="#ic-clock"/></svg></span>
    </div>
    <div class="collapsible-body" id="diagBody">
      <div class="section-lbl">Uptime History (last 5 sessions)</div>
      <div id="uptimeHistory">Loading...</div>
      <div class="section-lbl">WiFi Connection History (last 5 events)</div>
      <div id="wifiHistory">Loading...</div>
    </div>
  </div>

  <div class="card danger-card">
    <div class="collapsible-head" onclick="this.classList.toggle('open');document.getElementById('dangerBody').classList.toggle('open')">
      <div class="card-title" style="margin:0"><svg class="i"><use href="#ic-alert"/></svg>Danger Zone</div>
      <span class="chev"><svg class="i i-sm"><use href="#ic-clock"/></svg></span>
    </div>
    <div class="collapsible-body" id="dangerBody">

      <div class="section-lbl">Device Name &amp; ID</div>
      <input id="nameIn" placeholder="Buzzer Name (e.g. Stairs Buzzer)">
      <input id="idIn" placeholder="Buzzer ID (e.g. Buzzer 1)">
      <button class="btn btn-primary btn-block" onclick="saveIdentity()"><svg class="i i-sm" style="color:#fff"><use href="#ic-save"/></svg> Save Identity</button>

      <div class="section-lbl">WiFi Configuration</div>
      <div class="row"><span>Currently On</span><span class="v" id="curSsid">--</span></div>
      <input id="ssidIn" placeholder="Change WiFi Network Name">
      <div class="pwd-wrap">
        <input id="passIn" placeholder="Change WiFi Password" type="password">
        <span onclick="togglePwd('passIn','pwdToggle')" id="pwdToggle">SHOW</span>
      </div>
      <button class="btn btn-primary btn-block" onclick="saveWifi()"><svg class="i i-sm" style="color:#fff"><use href="#ic-save"/></svg> Save &amp; Reconnect</button>

      <div class="section-lbl">Dashboard Login (optional — empty = no login)</div>
      <input id="dashUserIn" placeholder="Username (leave blank to disable login)">
      <div class="pwd-wrap">
        <input id="dashPassIn" placeholder="Password" type="password">
        <span onclick="togglePwd('dashPassIn','dashPwdToggle')" id="dashPwdToggle">SHOW</span>
      </div>
      <button class="btn btn-primary btn-block" onclick="saveAuth()"><svg class="i i-sm" style="color:#fff"><use href="#ic-save"/></svg> Save Login</button>
      <div class="helper">Forgot it? Type RESETLOGIN in Serial Monitor (USB) to clear it.</div>

      <div class="section-lbl" style="color:var(--red);">Maintenance</div>
      <button class="btn btn-block" onclick="restartDevice()"><svg class="i i-sm"><use href="#ic-refresh"/></svg> Restart Device</button>
      <button class="btn btn-danger btn-block" onclick="factoryReset()"><svg class="i i-sm" style="color:#fff"><use href="#ic-power"/></svg> Factory Reset</button>
    </div>
  </div>

</div>
<div id="toast"></div>
<script>
// ESG request-intent gate: ambient browser Basic Auth alone cannot mutate state.
(function(){
  const esgOriginalFetch=window.fetch.bind(window);
  window.fetch=function(input,init){
    const opts=init||{};
    const method=String(opts.method||'GET').toUpperCase();
    const path=typeof input==='string'?input:'';
    const mutating=method!=='GET' || /^\/(test|stop)(?:[?]|$)/.test(path);
    if(!mutating) return esgOriginalFetch(input,init);
    if(!path.startsWith('/') || path.startsWith('//') || path.includes('\\'))
      return Promise.reject(new Error('External command blocked'));
    const headers=new Headers(opts.headers||{});
    headers.set('X-ESG-Intent','1');
    return esgOriginalFetch(input,{...opts,headers,redirect:'error'}).then(r=>{
      if(!r.ok) throw new Error('Device rejected request (HTTP '+r.status+')');
      return r;
    }).catch(err=>{ window.alert('Request not confirmed. Check device status before retrying.'); throw err; });
  };
})();

/* -------- Theme (additive — cosmetic only, does not touch any
   feature logic below). Written in arrow-function style (matching the
   rest of this file) rather than "function name(){...}" — Arduino's
   sketch preprocessor naively scans .ino text (even inside raw-string
   HTML/JS blocks like this one) for C-style "word word(...) {" patterns
   to auto-generate forward declarations, and misreads "function
   toggleTheme(){" as a C++ return-type+name, breaking the build. Arrow
   consts avoid that pattern entirely. -------- */
const applyTheme = (t) => {
  document.documentElement.setAttribute('data-theme', t);
  const use=document.querySelector('#themeToggle use');
  if(use) use.setAttribute('href', t==='dark' ? '#ic-sun' : '#ic-moon');
};
const toggleTheme = () => {
  const cur=document.documentElement.getAttribute('data-theme') || (matchMedia('(prefers-color-scheme:dark)').matches?'dark':'light');
  const next = cur==='dark' ? 'light':'dark';
  try{ localStorage.setItem('theme', next); }catch(e){}
  applyTheme(next);
};
(() => {
  let saved=null;
  try{ saved=localStorage.getItem('theme'); }catch(e){}
  const sys = (window.matchMedia && matchMedia('(prefers-color-scheme:dark)').matches) ? 'dark':'light';
  applyTheme(saved || sys);
})();

let filled=false;
let lastInfo={};
let tlLog=[];
const patNames=['','Continuous','Slow Pulse','Fast Pulse','Double-Beep Burst'];
const toast = (m) => {
  const t=document.getElementById('toast');
  t.innerHTML='<div class="toastmsg">'+esgHtml(m)+'</div>';
  setTimeout(()=>t.innerHTML='',2500);
};
const logEvent = (msg) => {
  const time=new Date().toTimeString().slice(0,8);
  tlLog.unshift({time,msg});
  if(tlLog.length>10)tlLog.pop();
  const el=document.getElementById('timeline');
  el.innerHTML = tlLog.length
    ? tlLog.map(e=>'<div class="tl-item"><span class="tl-time">'+esgHtml(e.time)+'</span><span>'+esgHtml(e.msg)+'</span></div>').join('')
    : '<div class="tl-empty">Waiting for events...</div>';
};
const fmtAgo = (s) => {
  if(s<0) return 'Never';
  if(s<60) return s+'s ago';
  if(s<3600) return Math.floor(s/60)+'m ago';
  return Math.floor(s/3600)+'h ago';
};
const fmtEpoch = (e) => {
  if(!e || e<100000) return '—';
  return new Date(e*1000).toLocaleString();
};
const fmtDurSec = (s) => {
  if(s<0) s=0;
  const h=Math.floor(s/3600), m=Math.floor((s%3600)/60);
  if(h>0) return h+'h '+m+'m';
  return m+'m';
};
const togglePwd = (id,toggleId) => {
  const p=document.getElementById(id); const t=document.getElementById(toggleId);
  if(p.type==='password'){p.type='text';t.innerText='HIDE';}else{p.type='password';t.innerText='SHOW';}
};
const esgHtml = value => String(value ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
const sensorRow = (name,id,ip,shortP,shortS,longP,longS,thr,lastAgo) => {
  name=esgHtml(name); id=esgHtml(id); ip=esgHtml(ip);
  return '<div class="sensor-block">'+
    '<div class="row"><span>Name</span><span class="v">'+name+'</span></div>'+
    '<div class="row"><span>ID</span><span class="v">'+id+'</span></div>'+
    '<div class="row"><span>IP</span><span class="v">'+ip+'</span></div>'+
    '<div class="row"><span>Short-term</span><span class="v">'+(patNames[shortP]||'--')+' ('+shortS+'s)</span></div>'+
    '<div class="row"><span>Long-term</span><span class="v">'+(patNames[longP]||'--')+' ('+longS+'s)</span></div>'+
    '<div class="row"><span>Threshold</span><span class="v">'+thr+'s</span></div>'+
    (lastAgo!==undefined ? '<div class="row"><span>Last Seen</span><span class="v">'+fmtAgo(lastAgo)+'</span></div>' : '')+
    '</div>';
};
const refresh = async () => {
  try{
    const r=await fetch('/info'); if(!r.ok) throw new Error('Status unavailable'); const d=await r.json(); lastInfo=d;
    document.getElementById('fw').innerText=d.name+' · '+d.id;
    document.title=d.name+' - '+d.id;
    document.getElementById('stBuzz').innerText=d.buzzActive?'🔊 Sounding':(d.buzzerPaused||d.estopActive?'Silenced':'Idle');
    document.getElementById('stBuzz').className='v '+(d.buzzActive?'bad':(d.buzzerPaused||d.estopActive?'warn':'good'));
    document.getElementById('stPattern').innerText=patNames[d.currentPattern]||'--';
    document.getElementById('stLast').innerText=fmtAgo(d.lastBuzzSecAgo);
    document.getElementById('stSsid').innerText=d.currentSsid||'--';
    document.getElementById('stIp').innerText=d.dashboardIp||'--';
    document.getElementById('curSsid').innerText=d.currentSsid||'--';

    document.getElementById('pauseBtn').className=d.buzzerPaused?'btn-active-red':'';
    document.getElementById('pauseBtn').innerText=d.buzzerPaused?'▶️ Resume':'⏸️ Pause';
    document.getElementById('estopBtn').className=d.estopActive?'btn-active-red':'';
    document.getElementById('estopBtn').innerText=d.estopActive?'▶️ Resume (E-Stop)':'⛔ Emergency Stop (5 min)';

    const callers=(d.recentCallers||[]).filter(c=>c && c.ip && c.ip!=='0.0.0.0');
    document.getElementById('callers').innerHTML = callers.length
      ? callers.map(c=>'<div class="row"><span>'+esgHtml(c.name||'Sensor')+(c.id?' ('+esgHtml(c.id)+')':'')+'</span><span class="v">'+esgHtml(c.ip)+' · '+fmtEpoch(c.epoch)+'</span></div>').join('')
      : '<div class="row"><span>No calls received yet</span></div>';

    const sensorsList=d.sensors||[];
    document.getElementById('sensorCount').innerText=sensorsList.length+'/5';
    document.getElementById('sensorInfo').innerHTML = sensorsList.length===0
      ? 'No sensor has connected yet'
      : sensorsList.map(s=>sensorRow(s.name,s.id,s.ip,s.shortPattern,s.shortSec,s.longPattern,s.longSec,s.thresholdSec,s.lastAnnounceSecAgo)).join('');

    // Diagnostics
    if(!d.sessionStartEpoch || d.sessionStartEpoch<=0){
      document.getElementById('uptimeHistory').innerHTML = '<div class="row"><span>⚠️ Time not synced yet — history unavailable until it syncs</span></div>';
    } else {
      let html = '<div class="row"><span>This Session Started</span><span class="v">'+fmtEpoch(d.sessionStartEpoch)+'</span></div>';
      const hs=d.historyStart||[], he=d.historyEnd||[];
      if(hs.length===0){ html += '<div class="row"><span>No past sessions yet</span></div>'; }
      else {
        for(let i=0;i<hs.length;i++){
          const dur = he[i]>=hs[i] ? fmtDurSec(he[i]-hs[i]) : '—';
          html += '<div class="row"><span>Session '+(i+1)+'</span><span class="v">'+fmtEpoch(hs[i])+' → '+fmtEpoch(he[i])+' ('+dur+')</span></div>';
        }
      }
      document.getElementById('uptimeHistory').innerHTML = html;
    }
    const wh = d.wifiHistory||[];
    document.getElementById('wifiHistory').innerHTML = wh.length===0
      ? '<div class="row"><span>No WiFi events recorded yet</span></div>'
      : wh.map((t,i)=>'<div class="row"><span>Event '+(i+1)+'</span><span class="v">'+fmtEpoch(t)+'</span></div>').join('');

    if(!filled){
      document.getElementById('nameIn').placeholder='Name (current: '+d.name+')';
      document.getElementById('idIn').placeholder='ID (current: '+d.id+')';
      document.getElementById('dashUserIn').placeholder=d.loginEnabled?'Username (login is ON)':'Username (login is OFF)';
      filled=true;
    }
  }catch(e){
    const status=document.getElementById('stBuzz');
    if(status){ status.innerText='Status unavailable'; status.className='v warn'; }
  }
};
const commandAck = async (path, options={}) => {
  try {
    const r=await fetch(path,{...options,redirect:'error'});
    if(!r.ok){toast('Command rejected (HTTP '+r.status+')');return false;}
    return true;
  }catch(e){toast('Command outcome unknown — check device status');return false;}
};
const testBuzz = async () => {
  const p=document.getElementById('testPattern').value;
  if(await commandAck('/test?duration=5000&pattern='+p)){toast('Test acknowledged');logEvent('🔊 Test pattern '+p);}
  refresh();
};
const toggleOled = async () => {
  const on = lastInfo.oledOn;
  if(!await commandAck(on?'/oled/off':'/oled/on',{method:'POST'})){refresh();return;}
  logEvent('💡 OLED '+(on?'turned off':'turned on'));
  refresh();
};
const togglePause = async () => {
  const willPause = !lastInfo.buzzerPaused;
  if(!await commandAck(willPause?'/pause':'/resume',{method:'POST'})){refresh();return;}
  toast(willPause?'Buzzer paused':'Buzzer resumed'); logEvent('⏸️ Buzzer '+(willPause?'paused':'resumed'));
  refresh();
};
const toggleEstop = async () => {
  if(!await commandAck('/estop/toggle',{method:'POST'})){refresh();return;}
  toast('Emergency stop toggled'); logEvent('⛔ Emergency Stop toggled');
  refresh();
};
const saveIdentity = async () => {
  const n=document.getElementById('nameIn').value, i=document.getElementById('idIn').value;
  if(!n||!i){toast('Enter both name and ID');return;}
  if(!await commandAck('/setinfo',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'name='+encodeURIComponent(n)+'&id='+encodeURIComponent(i)})){refresh();return;}
  toast('Identity saved'); logEvent('🏷️ Identity updated');
  filled=false;
  refresh();
};
const saveWifi = async () => {
  const s=document.getElementById('ssidIn').value, p=document.getElementById('passIn').value;
  if(!s){toast('Enter a network name');return;}
  await fetch('/setwifi',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'ssid='+encodeURIComponent(s)+'&password='+encodeURIComponent(p)});
  toast('WiFi saved — restarting');
};
const saveAuth = async () => {
  const u=document.getElementById('dashUserIn').value, p=document.getElementById('dashPassIn').value;
  if(!u || p.length<12){toast('Enter a username and at least 12 password characters');return;}
  if(!await commandAck('/setauth',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'username='+encodeURIComponent(u)+'&password='+encodeURIComponent(p)})){refresh();return;}
  toast('Login updated'); filled=false;
};
const restartDevice = async () => {
  if(!confirm('Restart the buzzer now?'))return;
  toast('Restarting...'); await fetch('/restart',{method:'POST'});
};
const factoryReset = async () => {
  if(!confirm('Erase name/ID/WiFi/login/sensors and restart?'))return;
  toast('Factory reset...'); await fetch('/factoryreset',{method:'POST'});
};
refresh();
setInterval(refresh, 3000);
</script>
</body>
</html>
)HTMLPAGE";
static const uint8_t ESG_DASHBOARD_GZIP[] PROGMEM = {
  0x1f,0x8b,0x08,0x00,0x00,0x00,0x00,0x00,0x02,0xff,0xd5,0x7d,0x5f,0x93,0xdb,0x46,
  0x92,0xe7,0xbb,0x3e,0x45,0x89,0x3a,0x1b,0xa4,0x9b,0x60,0x13,0xfc,0xd7,0x6c,0x52,
  0x6c,0x8d,0x2d,0xb5,0x47,0xbd,0x21,0x59,0x3a,0xb5,0xec,0xb9,0x3d,0x8f,0x2f,0x02,
  0x4d,0x80,0x24,0x46,0x20,0xc0,0x01,0xc0,0x6e,0xb5,0xa9,0x8e,0xd8,0xa7,0x7b,0xb8,
  0x97,0x89,0xd8,0x98,0xb8,0x87,0xbb,0x87,0xbd,0xfb,0x12,0xb7,0xfb,0x7c,0x1f,0xc5,
  0x5f,0xe0,0xf6,0x23,0xdc,0x2f,0xb3,0x0a,0x40,0x01,0x04,0xc9,0x96,0x6c,0x4d,0xec,
  0x5a,0x6e,0x35,0x50,0x28,0x64,0x65,0xe5,0xbf,0xca,0xcc,0xca,0x82,0x1e,0x3c,0x7e,
  0xf8,0xec,0xd5,0xd3,0xb7,0x7f,0xff,0xfa,0x5c,0x2c,0x92,0xa5,0x7f,0xf6,0xe0,0x31,
  0xfd,0x12,0xbe,0x1d,0xcc,0x27,0x35,0x37,0xa8,0x51,0x83,0x6b,0x3b,0xf8,0xb5,0x74,
  0x13,0x5b,0x4c,0x17,0x76,0x14,0xbb,0xc9,0xa4,0xb6,0x4e,0x66,0xe6,0xb0,0x96,0x36,
  0x07,0xf6,0xd2,0x9d,0xd4,0xae,0x3d,0xf7,0x66,0x15,0x46,0x49,0x4d,0x4c,0xc3,0x20,
  0x71,0x03,0x74,0xbb,0xf1,0x9c,0x64,0x31,0x71,0xdc,0x6b,0x6f,0xea,0x9a,0x7c,0xd3,
  0x14,0x5e,0xe0,0x25,0x9e,0xed,0x9b,0xf1,0xd4,0xf6,0xdd,0x89,0xd5,0x14,0xe9,0x7b,
  0xe6,0xcc,0x4b,0x26,0xd3,0xf0,0xda,0x8d,0x4a,0x80,0x93,0x85,0xbb,0x74,0xcd,0x69,
  0xe8,0x87,0x91,0x06,0xfb,0xd1,0xec,0x64,0x36,0x98,0x75,0xa8,0x6f,0xe2,0x25,0xbe,
  0x7b,0xf6,0xcd,0xfa,0xe7,0x9f,0xdd,0x48,0x7c,0x0f,0xf8,0x8f,0x8f,0x65,0xd3,0x83,
  0xc7,0xbe,0x17,0xbc,0x13,0x91,0xeb,0x4f,0x6a,0x1e,0xde,0xac,0x89,0x45,0xe4,0xce,
  0x26,0x35,0xc7,0x4e,0xec,0x91,0xb7,0xb4,0xe7,0xee,0x71,0x7c,0x3d,0x3f,0x7a,0xbf,
  0xf4,0x9b,0x8f,0x71,0x21,0x70,0x11,0xc4,0x93,0x2f,0x3a,0x9d,0x45,0x92,0xac,0x46,
  0xc7,0xc7,0x37,0x37,0x37,0xad,0x9b,0x6e,0x2b,0x8c,0xe6,0xc7,0x9d,0x76,0xbb,0x4d,
  0x9d,0xf1,0x90,0x31,0xfe,0x26,0x7c,0x4f,0x1d,0xdb,0xa2,0x2d,0x3a,0x3d,0xfc,0x8f,
  0xeb,0xb3,0xc7,0x2b,0x3b,0x59,0x88,0x99,0xe7,0xfb,0xf4,0xe8,0x8b,0x4e,0xb7,0xd3,
  0x1f,0x74,0xdd,0x2b,0x7a,0xc5,0xa1,0x96,0x97,0x03,0x61,0x0d,0x7f,0xb0,0xba,0xf6,
  0x40,0x0c,0x04,0xbd,0x69,0x09,0xab,0x23,0xda,0xd7,0x7d,0xea,0x11,0x27,0x51,0xf8,
  0xce,0xdd,0x7a,0x51,0x36,0x4b,0xe2,0xd1,0xc3,0x0e,0x35,0xa6,0x43,0x04,0x61,0xe0,
  0xe2,0xd7,0xf1,0xd9,0x63,0x42,0xed,0xac,0x56,0x98,0xf0,0x2a,0x72,0x31,0xe5,0xc0,
  0x9d,0x26,0xe9,0xb4,0x69,0x56,0x31,0xa6,0x35,0x03,0x0d,0xe3,0xd6,0x3c,0x0c,0xe7,
  0xbe,0x6b,0xaf,0xbc,0xb8,0x35,0x0d,0x97,0x1f,0xf9,0x6e,0x9c,0xd8,0x89,0x37,0xe5,
  0x17,0xc5,0x34,0x0a,0xe3,0x38,0x8c,0xbc,0xb9,0x17,0xa4,0x40,0x0e,0x8f,0x77,0x3c,
  0x8d,0xe3,0xce,0x93,0x99,0xbd,0xf4,0xfc,0xdb,0xc9,0x05,0x78,0x1a,0x8d,0x6e,0xe6,
  0x8b,0xe4,0x77,0xbd,0x76,0x7b,0xdc,0xc7,0xcf,0x00,0x3f,0x27,0xf8,0x19,0xb6,0xdb,
  0x5f,0x3a,0x5e,0xbc,0xf2,0xed,0xdb,0x49,0x7c,0x63,0xaf,0x6a,0x12,0xc1,0x38,0xb9,
  0xf5,0xdd,0x78,0xe1,0xba,0x09,0x21,0xce,0x77,0x67,0x0f,0xbe,0xda,0x5c,0x85,0xef,
  0xcd,0xd8,0xfb,0xd9,0x0b,0xe6,0xa3,0xab,0x30,0x72,0xdc,0xc8,0x44,0xcb,0x78,0x69,
  0x47,0xc0,0x6d,0xd4,0x1e,0xaf,0x6c,0xc7,0xa1,0x67,0xed,0xb1,0x79,0xe3,0x5e,0xbd,
  0xf3,0x12,0x33,0xb1,0x57,0xe6,0xc2,0x9b,0x2f,0x7c,0xfc,0x24,0x52,0xc6,0x46,0x49,
  0x64,0x07,0xf1,0xca,0x8e,0x20,0x66,0xe3,0xbb,0x07,0xa3,0x28,0x0c,0x93,0xcd,0x03,
  0x21,0x4c,0xf3,0x6a,0x3e,0x52,0x52,0x37,0xc6,0x5d,0xbc,0x8e,0x66,0xf6,0xd4,0x45,
  0x13,0xff,0xa7,0x35,0x99,0x1d,0x34,0x5e,0xcd,0xec,0xd9,0x80,0x1a,0x41,0x10,0x74,
  0x72,0x4f,0xdc,0x9e,0x33,0x4d,0xef,0xa9,0x87,0x73,0xea,0xf4,0xa7,0xf6,0x98,0x21,
  0x83,0x66,0xa3,0x47,0x96,0x65,0xf5,0xac,0xe1,0x58,0xde,0x52,0x8f,0xae,0xdb,0xeb,
  0xf7,0xdb,0x69,0x43,0x77,0xf4,0x68,0x70,0x75,0xd2,0x19,0x66,0x0d,0xcb,0x75,0x02,
  0xc0,0xa7,0x43,0xbb,0x6d,0x4f,0x25,0x98,0x2b,0x7f,0x8d,0x16,0x29,0x3c,0x63,0x75,
  0x4f,0x80,0x2c,0xa7,0xe7,0x3a,0xc3,0xac,0x25,0x0e,0x67,0x09,0x30,0xb2,0x67,0x16,
  0xd0,0xe6,0x17,0xe7,0x91,0xeb,0x06,0xa3,0x47,0xed,0xfe,0xe9,0x60,0x70,0x3a,0x4e,
  0x1b,0xd2,0x8e,0x83,0xd9,0xc0,0x75,0x65,0x47,0x7b,0x79,0x05,0x4e,0x3d,0xba,0xea,
  0xf5,0xbb,0x6d,0xee,0xc8,0x0d,0xaa,0xe3,0xcc,0x99,0x75,0x9c,0x13,0xd9,0x31,0x72,
  0x1d,0x4c,0x71,0xda,0x19,0x74,0x98,0x08,0xb8,0xcd,0x3a,0xb9,0x53,0x57,0xe1,0x7b,
  0xed,0x85,0xbe,0x8b,0xb6,0x93,0x69,0xd7,0x76,0x9d,0x71,0xd6,0x92,0x76,0xb5,0x80,
  0xa3,0x1a,0x38,0x71,0x6d,0x1f,0x08,0x3a,0xa7,0xbd,0x21,0x4f,0x84,0xee,0x53,0xfc,
  0xba,0x60,0x4a,0x4f,0x76,0x0b,0xc1,0xbb,0x39,0x91,0xdb,0xee,0x0f,0xdb,0x4c,0x6e,
  0xd9,0x92,0x42,0x74,0x01,0x73,0xa0,0x30,0xb4,0x1d,0x6f,0x1d,0x8f,0xac,0xde,0xea,
  0xfd,0x38,0xbb,0x35,0xfd,0xf9,0xa8,0xd3,0x46,0x0b,0x77,0x89,0x17,0xb6,0x13,0xde,
  0x98,0xf1,0x72,0x04,0x5d,0x5d,0xbd,0x17,0x1d,0xfc,0x44,0xf3,0x2b,0xbb,0x6e,0xf5,
  0x9b,0x9d,0x6e,0xb3,0xd7,0x69,0xb6,0xda,0xbd,0x46,0x53,0x3e,0xb4,0x2a,0x1e,0x76,
  0x1b,0x05,0x40,0x4b,0x07,0x80,0x7a,0xd4,0x97,0xfe,0x32,0x07,0xdb,0x6f,0x58,0x6d,
  0x02,0x47,0xe3,0xd0,0x43,0xb3,0x6a,0xc0,0x41,0x11,0xe6,0x82,0x2c,0x26,0xe1,0xd7,
  0x26,0x04,0xf9,0x2d,0xbe,0x2c,0x03,0x1e,0x10,0xe0,0x2e,0x1e,0x0c,0xa9,0x4b,0xb7,
  0x02,0xf0,0x10,0x80,0xef,0x1e,0xfc,0x6e,0xe9,0x3a,0x9e,0x2d,0xea,0x30,0x01,0x33,
  0x37,0x8a,0xa5,0x4e,0xc0,0x5a,0x93,0x11,0x1e,0x39,0x76,0xf4,0xae,0x41,0xca,0x90,
  0x69,0x45,0xaa,0x17,0xed,0x19,0xc4,0xb7,0x5f,0xd0,0x0b,0xeb,0xc4,0xb2,0x3b,0x56,
  0x49,0x2f,0xac,0x69,0xa7,0xdd,0x19,0xe6,0x7a,0xd1,0xe9,0x77,0xec,0x6e,0x4f,0xd7,
  0x8b,0x6e,0xa7,0x7b,0xda,0x63,0x29,0xca,0x34,0xc3,0x05,0xdb,0xa4,0x32,0x29,0xcd,
  0x98,0x0e,0xa6,0x53,0x67,0xa0,0x69,0xc6,0xd0,0x3e,0xed,0xda,0x56,0x51,0x33,0xfa,
  0x36,0x84,0xcf,0x4d,0x01,0x69,0x92,0x6f,0xf5,0x3b,0x9d,0xee,0xb0,0x2c,0xe6,0xed,
  0x59,0x67,0xd8,0x69,0x97,0x65,0xba,0x63,0x5b,0xb3,0xf6,0x55,0x51,0x84,0xd1,0xd6,
  0xb3,0x7a,0x29,0xe0,0x82,0xc8,0x76,0x7a,0x96,0xdd,0xb5,0x4b,0x02,0xda,0x76,0xa0,
  0x06,0xbd,0x2d,0x61,0xec,0x4c,0x2d,0xbb,0xed,0xa4,0x60,0x74,0x11,0x21,0x2e,0x92,
  0x14,0x6a,0x22,0xd2,0x6e,0xd2,0x9f,0x56,0xbf,0x51,0xea,0x5f,0x60,0x7f,0x97,0xdf,
  0x19,0x96,0xde,0x91,0x02,0x73,0xf7,0x40,0xd9,0xb2,0x1f,0x69,0xf5,0x33,0x79,0x51,
  0x9d,0xd4,0xd8,0xee,0xd5,0x7e,0xfa,0x77,0x64,0xdf,0x8a,0xd6,0xab,0xda,0x54,0x55,
  0xdb,0xa5,0x03,0x66,0xa8,0x68,0x74,0x2a,0x4d,0xcc,0x3e,0x73,0xf2,0xef,0x48,0xc5,
  0xb7,0xc5,0x80,0xf4,0x5a,0x97,0x82,0xcf,0xa1,0xcd,0xbf,0x91,0x2e,0x7f,0x26,0x4d,
  0xfe,0x4d,0xf4,0xf8,0xe3,0xb4,0xf8,0x63,0x75,0xf8,0xee,0x01,0x39,0xe7,0x9b,0x2b,
  0x7b,0xfa,0x6e,0x1e,0x85,0xeb,0xc0,0x19,0x5d,0xdb,0x51,0x9d,0x18,0xd6,0x80,0x9f,
  0xf2,0xd5,0x86,0xfd,0x16,0x38,0xd7,0x61,0x30,0xca,0xfb,0x48,0xfb,0x2d,0x5a,0x9d,
  0x7e,0x2c,0x5c,0x3b,0x76,0x9b,0xca,0x2f,0x2a,0x37,0x6f,0x77,0x7b,0xaf,0xd0,0xcb,
  0x1b,0xc7,0x12,0x03,0x3c,0x73,0x6e,0xab,0xd1,0x90,0x0e,0x94,0xbc,0x07,0xf3,0x1a,
  0x63,0x72,0xfd,0x4c,0xe9,0xe5,0x8d,0x0c,0x76,0xf3,0x8c,0x66,0x7c,0x1b,0x27,0xee,
  0xd2,0x5c,0x7b,0x4d,0xd3,0x5e,0xad,0x7c,0x90,0x91,0x1b,0x9a,0xc6,0xa5,0x3b,0x0f,
  0x5d,0xf1,0xfd,0x85,0xd1,0x7c,0x13,0x5e,0x85,0x49,0xd8,0x8c,0x31,0x21,0x33,0x76,
  0x23,0x6f,0x96,0x39,0x6c,0x0c,0x30,0x5e,0x42,0x80,0x17,0xe4,0xc9,0xd9,0x01,0x05,
  0x13,0x1e,0x90,0x73,0xd4,0x58,0xae,0x9d,0xac,0x23,0xc0,0x74,0x93,0x04,0x1d,0xe2,
  0x51,0x6d,0x7a,0x6d,0x59,0xb5,0x66,0x2d,0x8e,0xdb,0x56,0x0d,0x33,0x60,0xe4,0x97,
  0x5e,0x60,0x2e,0x5c,0xb2,0x7d,0x23,0xab,0xdd,0xbe,0x5e,0xe4,0x9e,0x21,0xbc,0xf2,
  0x1e,0xad,0xff,0x72,0x1c,0xef,0x67,0x57,0x3a,0x08,0x2c,0xce,0xe9,0x1b,0xad,0x5e,
  0x1f,0x80,0x1e,0x1c,0x7f,0x25,0x2e,0xe0,0x25,0x0b,0x89,0xbe,0xf8,0xea,0xf8,0x41,
  0xcb,0xdb,0xb0,0xa3,0x2e,0x5d,0x08,0xd5,0x9d,0xaf,0xa5,0x1b,0x3f,0x9a,0xae,0x23,
  0x72,0x2b,0x9f,0x12,0x99,0xc6,0xe4,0xc5,0x8f,0xc8,0x85,0x1f,0xeb,0x4e,0x3e,0xc0,
  0x0f,0xd3,0x06,0x1a,0x75,0x6a,0xaf,0x46,0x4c,0x66,0xbd,0xf1,0x4f,0x21,0xfc,0x59,
  0xd9,0x3a,0xf3,0xdd,0xf7,0x12,0xca,0x1d,0xc6,0x07,0x69,0x14,0x0a,0xd6,0x20,0x47,
  0x81,0xaf,0xf9,0xb1,0x3f,0x4f,0x31,0x1c,0x6a,0x18,0x0e,0xf9,0x31,0x4d,0xe8,0x72,
  0xe1,0xfa,0x3e,0x4f,0x25,0xa6,0xab,0x14,0x56,0xbb,0xfd,0x05,0xbc,0xe8,0xf7,0x0a,
  0x43,0x1e,0x6d,0xcb,0xa9,0x56,0x83,0x48,0xff,0xa1,0x4e,0x14,0x96,0xbd,0x4f,0x88,
  0x00,0x8d,0x8d,0x02,0x98,0xf6,0xee,0x90,0x79,0xec,0x76,0xe8,0x95,0x8a,0x77,0xac,
  0x5e,0xaf,0xf2,0x25,0x52,0x8b,0xfe,0x40,0xbe,0x44,0xe8,0xbe,0x0d,0x57,0xe2,0xca,
  0x8e,0x18,0xe1,0x24,0x5c,0xe1,0x72,0xa3,0x82,0x85,0x11,0xd1,0x65,0x0c,0xd1,0x98,
  0x07,0xa6,0x07,0xf6,0xc4,0xa3,0xa9,0x4b,0xe2,0x37,0xfe,0xd3,0x3a,0x4e,0xbc,0xd9,
  0xad,0xa9,0x02,0xc9,0x11,0x3c,0x7d,0xd8,0xb2,0x2b,0x37,0xb9,0x81,0x01,0x19,0xcf,
  0x41,0x6d,0x8b,0xb0,0x92,0xd3,0x43,0xf8,0x90,0x24,0xe1,0x72,0x44,0x43,0x12,0x40,
  0xf3,0x26,0x42,0x07,0xfa,0x8b,0xc8,0x79,0x05,0x85,0x73,0x0e,0x0e,0xc8,0x20,0x49,
  0x06,0xf2,0xe9,0xb5,0xb3,0xb7,0x45,0xcb,0x0f,0xe7,0xa1,0x22,0x73,0x57,0x63,0x19,
  0x5f,0x2b,0x5d,0x4d,0x3d,0x55,0x02,0xb2,0xad,0x76,0xb0,0x86,0xa9,0xe2,0xd1,0x52,
  0x3d,0x4e,0xf1,0x99,0x47,0x9e,0x33,0xc6,0x15,0x66,0x57,0xc0,0xa7,0x20,0x30,0x12,
  0x89,0x85,0xb5,0xd1,0xe4,0xbd,0x9f,0x8a,0xff,0x8d,0x44,0x85,0xc2,0x30,0x58,0xc6,
  0x84,0x2c,0x29,0x88,0x45,0x8c,0x30,0x5b,0x6d,0xcb,0x5d,0x8e,0x6f,0x16,0x80,0xcc,
  0x8d,0x2e,0x20,0x32,0x59,0xc8,0x94,0xcd,0xfc,0xf0,0x66,0xb4,0xf0,0x1c,0x07,0x04,
  0x4d,0xdc,0xf7,0x89,0x99,0x35,0x82,0x99,0xde,0x2a,0xf6,0x62,0x6d,0xfe,0xf1,0xfa,
  0x4a,0x1f,0x1c,0x5e,0x74,0xd9,0x8a,0x98,0xdd,0x46,0x01,0x1f,0x0a,0x0f,0x3f,0x7d,
  0xe4,0x5c,0x8c,0x3b,0xac,0x99,0xc0,0x84,0x52,0x1c,0x44,0x66,0x82,0x7e,0x2f,0x76,
  0x0e,0xb7,0xc5,0xa1,0x2c,0x56,0xfc,0xd8,0x85,0x7e,0x02,0xbe,0x4c,0x60,0x24,0xe1,
  0x1c,0xf1,0x6f,0xca,0xea,0x9e,0xc6,0xea,0xde,0x0e,0x56,0x73,0xd3,0x88,0xe2,0x8a,
  0x38,0xf4,0x3d,0x47,0x48,0x8a,0x90,0xfe,0x37,0xb6,0xe5,0x40,0xad,0xca,0x5b,0x36,
  0xd8,0xec,0x34,0x0e,0x8a,0x04,0xcc,0x12,0x02,0xf8,0xd1,0x0a,0x56,0x65,0x4b,0x42,
  0x74,0xe4,0x47,0xbc,0x52,0x6d,0xf4,0x25,0x64,0x94,0x23,0x45,0x23,0xed,0x42,0x8b,
  0x9e,0x6d,0x2d,0x0e,0x25,0xe8,0x22,0x33,0x9f,0xd6,0x89,0x66,0xbb,0x4e,0x24,0x93,
  0x0a,0x78,0xd8,0xd3,0xc4,0xbb,0x76,0xe5,0x8a,0x37,0x0b,0xa3,0xe5,0x88,0xb3,0x49,
  0xf5,0xd6,0x69,0xa7,0xa1,0x0c,0xd9,0x53,0x3b,0x72,0xd8,0x2c,0x4c,0x71,0xb1,0xd9,
  0x4d,0xad,0xfd,0x44,0x2e,0x30,0x45,0x3e,0xc9,0xe2,0xc4,0x46,0x6e,0xf9,0x86,0xcc,
  0xad,0x74,0xc1,0x4c,0x87,0x48,0x83,0xc7,0x46,0xc9,0x98,0xf0,0x82,0x72,0x27,0x31,
  0x33,0x39,0x51,0x55,0x56,0x00,0x16,0xdd,0x7c,0x72,0xeb,0xd5,0xca,0x8d,0xa6,0xb4,
  0x00,0x97,0xd4,0xb0,0x65,0xf5,0xa0,0x85,0x07,0xd4,0x85,0xd4,0xb7,0x84,0x00,0x19,
  0xb8,0xfb,0xca,0x79,0x01,0x51,0x62,0x51,0xc5,0x70,0x8a,0x6b,0x7d,0x8d,0x6b,0xfd,
  0x6c,0x49,0x79,0xee,0x46,0xa1,0xa0,0x7c,0xd1,0x3a,0x66,0x86,0x2c,0x70,0xbf,0x59,
  0x85,0xca,0x53,0x41,0x36,0xc7,0x26,0x5e,0x6e,0xa9,0x6f,0x66,0xf3,0xd9,0x8d,0xea,
  0xa4,0x54,0x61,0x4c,0x53,0x1c,0x35,0xb6,0xc2,0x9f,0x22,0xce,0xc0,0x57,0x9b,0xd3,
  0x6f,0x3c,0xaf,0x4b,0x95,0x77,0xc5,0xa0,0x27,0xfd,0x66,0xfa,0xdb,0x4e,0x90,0x72,
  0xfb,0x82,0xfc,0xe7,0x2f,0x9a,0x22,0x37,0xa0,0xec,0xc9,0x35,0x04,0x35,0x6a,0xd9,
  0x1f,0x31,0x68,0x7f,0xd1,0x68,0xee,0x81,0xdc,0x1b,0x32,0xe4,0x5e,0x0a,0xb9,0xdd,
  0xff,0x42,0x68,0x90,0x35,0x8f,0x72,0x1b,0x76,0xbf,0x2f,0x61,0x97,0xe4,0xf1,0x4e,
  0x12,0xc8,0x9c,0x2e,0xbc,0x55,0x66,0x8b,0xbc,0x80,0xf5,0x6b,0x1f,0xab,0x06,0x45,
  0x9f,0xa5,0xdd,0xba,0x87,0x15,0x47,0xa0,0x01,0xf1,0xd9,0x29,0x6c,0x15,0x8c,0xde,
  0xa7,0xde,0x7b,0x35,0x29,0xe5,0x26,0x47,0x46,0xed,0x2d,0x7b,0x77,0x7a,0x7a,0xba,
  0xb5,0xe6,0xa6,0x6a,0x92,0x91,0x43,0xb4,0x1c,0xe4,0x1c,0xa4,0xac,0x69,0x2b,0xe5,
  0xf6,0x42,0xd9,0x87,0xb7,0xb2,0x85,0x69,0x1a,0x4b,0x64,0x24,0xc6,0xd2,0x03,0xa1,
  0x84,0x25,0x9c,0x6e,0x52,0x47,0x25,0x07,0xca,0xd7,0x45,0xa8,0xbc,0x5a,0x1c,0xb2,
  0xa4,0xa9,0x57,0x24,0xec,0x75,0x12,0x72,0x0c,0x58,0xbd,0x62,0x4b,0xa1,0x28,0x90,
  0x58,0x2e,0xe4,0x5b,0xc8,0xe5,0x56,0xb1,0xab,0xb9,0x6c,0x7c,0x5d,0x72,0x1b,0xc9,
  0x29,0x7d,0x14,0x27,0x94,0x07,0xd7,0x0c,0x0a,0x39,0x5a,0x05,0x41,0x18,0x56,0x2e,
  0xe7,0x9d,0x6d,0x43,0xc2,0xc8,0x5c,0x6f,0xca,0x42,0x84,0x46,0xa4,0x72,0x9d,0x82,
  0x1d,0xe0,0xe8,0x0b,0xfd,0x45,0xeb,0xc6,0x8e,0x82,0xc2,0x23,0x0e,0xc1,0xf8,0xd1,
  0x95,0x5d,0x7c,0x09,0x61,0x58,0x2e,0xef,0x70,0x03,0x68,0xc6,0xf1,0xee,0xf5,0x17,
  0xb3,0x75,0x93,0xe9,0x82,0xa5,0xbd,0x3d,0xae,0x74,0x4c,0xfb,0xcc,0x23,0xc5,0x03,
  0xb2,0xca,0x92,0x0d,0xed,0x94,0x93,0x70,0x11,0xf7,0xcb,0xa7,0xec,0x51,0xed,0xed,
  0xe9,0x68,0x6e,0x78,0x89,0xb4,0x34,0x97,0xce,0x62,0xa9,0xde,0x36,0x51,0x5b,0x82,
  0x5f,0x82,0x74,0x54,0x84,0xab,0x10,0xf5,0x5d,0x04,0x96,0xd5,0x98,0x96,0xde,0x37,
  0xfd,0x2b,0x5f,0xe3,0xf6,0x29,0xeb,0xfd,0xbd,0xd7,0x8f,0xf6,0xb0,0x62,0xfd,0x90,
  0x5a,0x52,0xc1,0xf6,0xc2,0xb8,0xd7,0xb6,0x3e,0xae,0xd5,0xab,0x34,0x38,0x15,0xbe,
  0x88,0x52,0x72,0x22,0x74,0x37,0x5b,0x23,0x9e,0x21,0x17,0x21,0xa2,0xf0,0x46,0xae,
  0x10,0xb8,0x28,0x8a,0xc1,0x7e,0x9f,0x7d,0x9f,0xcf,0x9d,0x2d,0xd1,0x64,0xa2,0x33,
  0x39,0x48,0x2d,0x4c,0x25,0x81,0xb5,0x49,0x49,0x04,0x09,0x9f,0x91,0x6f,0xc7,0x09,
  0x59,0x21,0xdf,0xd9,0x14,0x81,0xa4,0x7e,0x52,0x44,0x91,0xf2,0xb6,0xb6,0x6c,0xe9,
  0x94,0x26,0x22,0xec,0x70,0x2a,0x0a,0x7c,0xb3,0x06,0xb4,0x40,0xce,0xff,0x2a,0x09,
  0x36,0x7a,0xe0,0xec,0x05,0xa0,0xbc,0x97,0x94,0x63,0x52,0x7d,0x28,0xda,0x2e,0xc9,
  0xe6,0x4a,0x29,0x25,0xe5,0x93,0xdc,0xdb,0xb9,0x61,0x9f,0xe0,0xde,0x4e,0x65,0xa3,
  0xec,0x32,0x6a,0xb9,0x87,0x96,0xd5,0x89,0xc7,0xf7,0x5c,0xb9,0xca,0x8c,0xdd,0xf6,
  0x3d,0x40,0x8b,0x5f,0xe7,0x75,0x2a,0x18,0x3b,0x3d,0xc6,0x61,0xda,0xc5,0x5c,0x45,
  0xd8,0x12,0x8c,0xaa,0x32,0x1b,0xe5,0x10,0xab,0x80,0x4a,0x71,0xbb,0x48,0x87,0x94,
  0x22,0x5e,0xb9,0x00,0x64,0x2b,0xe6,0x6e,0x30,0x0e,0x25,0x99,0x2a,0xde,0x67,0xc3,
  0xf9,0x11,0xe8,0x48,0x38,0xdb,0xd8,0x3c,0xba,0x3a,0xb5,0xa6,0xd6,0xf4,0xe0,0xfb,
  0xe1,0x3a,0x61,0x4a,0x6f,0xe3,0xa3,0x77,0xde,0x32,0xed,0x15,0x0c,0x4b,0x4d,0xfe,
  0x36,0xd4,0x5d,0xb4,0x4a,0x73,0x75,0x07,0xc1,0x5d,0xf9,0xe1,0xf4,0x5d,0x31,0x5f,
  0xc1,0xcb,0xc0,0x80,0x15,0x5f,0x75,0xda,0xb2,0x2c,0x99,0xa1,0xc8,0x3b,0x08,0xa9,
  0x7f,0xd2,0xc0,0xab,0xe6,0x78,0x69,0x6b,0x69,0x08,0x02,0xc9,0xfa,0xa2,0xbb,0xed,
  0x6c,0xff,0xe4,0xf0,0xb4,0xe8,0xe4,0xf9,0x11,0xa9,0xdf,0xff,0x71,0xed,0x4d,0xdf,
  0xf1,0xee,0x75,0x14,0xfa,0x22,0xf1,0xb0,0x7b,0x29,0xea,0xb4,0xb4,0xc0,0x34,0x0b,
  0xc7,0xbb,0x8e,0xa1,0xa1,0xe2,0xef,0x2e,0xc5,0x14,0x86,0x26,0xfe,0x0e,0xfb,0xde,
  0xd8,0x6c,0x5f,0x47,0x81,0x40,0x7e,0x09,0x91,0x0f,0x76,0xcd,0x03,0x37,0xa2,0xcc,
  0xff,0x15,0xdb,0x09,0x11,0xb8,0xa0,0x96,0xb0,0x67,0x33,0x6c,0xd1,0xc6,0xdc,0x83,
  0x40,0x1a,0xb1,0x20,0x5f,0x5d,0xd0,0x7e,0x28,0x10,0x15,0xbf,0xfc,0xc3,0x5f,0x01,
  0xc0,0xbf,0xe5,0x0e,0xf2,0x4d,0x74,0x09,0x6f,0x02,0x82,0x24,0x33,0x7e,0xec,0x66,
  0x34,0xc5,0xd2,0xc6,0xd2,0x4a,0xaf,0xc8,0x7d,0x5c,0xdb,0x17,0x52,0x61,0x8e,0x41,
  0x62,0x71,0xe5,0x2e,0x6c,0xf8,0xb2,0x51,0x83,0xad,0xd3,0x9f,0xa7,0x26,0x79,0x3f,
  0x9b,0x82,0x2b,0x44,0x7f,0x21,0x55,0xba,0x44,0x4b,0xc2,0x7b,0xf5,0xeb,0x65,0x00,
  0xa3,0x32,0x8b,0x84,0xfa,0xd1,0x29,0x9d,0xa6,0x7b,0x8a,0xeb,0x36,0xb2,0x3d,0x29,
  0xe8,0xbd,0xd0,0x28,0xf7,0x43,0x3d,0x69,0xc2,0x9b,0x4f,0x76,0x48,0x2b,0xac,0x9f,
  0xbe,0x56,0x90,0x2b,0x05,0xe7,0xdd,0xf9,0x26,0x09,0x9a,0x8f,0x56,0xf6,0x3a,0x76,
  0xf9,0xca,0x8d,0xb1,0x6e,0xe1,0xea,0xa3,0xb3,0x4c,0x25,0xc3,0xa6,0x89,0x69,0x36,
  0x6a,0xb7,0xda,0x35,0xfe,0x8d,0x53,0x01,0xe5,0xf5,0xa9,0xb4,0xda,0x95,0x33,0x01,
  0x15,0xab,0xd0,0xb6,0x8f,0x93,0xd3,0x4a,0x6a,0x71,0x4e,0xb1,0xf4,0x3e,0xa5,0xdb,
  0xaf,0x35,0xe5,0xd9,0x38,0x52,0x3a,0xb5,0x81,0xd2,0x86,0x6c,0xa4,0x9d,0x06,0xff,
  0x84,0x01,0x65,0x9c,0xdc,0x65,0x56,0x76,0xd9,0x19,0x09,0x97,0x9a,0xaa,0x0d,0xf3,
  0x43,0x6f,0x49,0xd5,0x2c,0x76,0x66,0x11,0xc9,0x44,0x6b,0x8d,0xbb,0x8c,0xad,0xd6,
  0xa5,0x30,0xd2,0xf6,0x28,0xd2,0xa3,0xfe,0x4d,0xc6,0x21,0xcb,0xf4,0x2d,0x88,0x23,
  0xfd,0x8e,0x99,0xe7,0xc2,0xbd,0x49,0xdd,0xe7,0x76,0x6a,0x38,0xb9,0x19,0x35,0x41,
  0x57,0xae,0x9f,0xc9,0x3d,0x5b,0x5b,0x5d,0x78,0x3a,0x15,0x0e,0xc9,0x6e,0xef,0x4f,
  0x4b,0xab,0xde,0x3d,0xf0,0x82,0xd5,0x3a,0x69,0xc6,0xae,0x0f,0x5b,0xd6,0x24,0xe9,
  0x02,0x9e,0xf6,0xa6,0x4a,0x45,0x78,0x9b,0xbd,0x9b,0xbb,0xf8,0x1d,0xdd,0xa9,0xbb,
  0xa7,0xbe,0x7c,0x74,0x96,0x4a,0xd7,0x90,0xdc,0xc9,0x2d,0x2b,0x45,0xc9,0xff,0xb9,
  0x7b,0x90,0x4d,0x24,0x72,0xf9,0x65,0xc8,0x3d,0x2a,0x66,0x6c,0x7f,0xac,0xed,0x3d,
  0x9c,0xb4,0x73,0x02,0x8c,0x66,0xe1,0x74,0x1d,0x2b,0x32,0xa8,0x9b,0x14,0x86,0xbc,
  0xdd,0xa8,0x15,0x53,0xba,0x9c,0x15,0x72,0x2b,0xfd,0x14,0x2d,0x11,0xd5,0xe6,0x2a,
  0x23,0x32,0x2c,0x5b,0x91,0x67,0x3a,0xea,0x88,0x83,0xd8,0x45,0xe8,0x03,0xd8,0xa6,
  0x3a,0x12,0x80,0x08,0xac,0x6e,0x1c,0x0e,0x86,0x2a,0xf2,0x36,0xda,0xd3,0x33,0x88,
  0x58,0x90,0x77,0xb1,0xaf,0x40,0x7b,0x40,0x18,0x47,0x32,0x25,0xc4,0x39,0x1c,0xb8,
  0xfd,0x14,0x9e,0xe7,0x6a,0xc9,0x57,0x64,0xe7,0xff,0xbe,0x6e,0xe2,0xc9,0x96,0x67,
  0xb9,0x3d,0xc1,0x52,0xb2,0xec,0x5e,0x49,0x0e,0x58,0x09,0x34,0x49,0xda,0xa6,0x1e,
  0x3b,0x0d,0xcf,0x4a,0x06,0xbf,0x7b,0xdb,0x2b,0xa8,0xc8,0xf1,0x6a,0xa1,0x8b,0xf2,
  0x4e,0x75,0x10,0x05,0xbf,0x41,0xdf,0xca,0xc8,0xa2,0x3e,0x1f,0x6b,0xfd,0xa6,0xa4,
  0x33,0x15,0x49,0x16,0x25,0xdc,0x14,0x31,0xca,0x3d,0xc1,0xd2,0xee,0x13,0xc5,0xf9,
  0xad,0xd8,0xe5,0x51,0x4b,0xe1,0x5f,0x1e,0x84,0x7e,0x52,0xf6,0x50,0xa3,0xef,0x56,
  0xf2,0x90,0xc3,0x62,0xc1,0xbb,0x9a,0xa5,0xf1,0x47,0x33,0x2f,0xca,0x82,0x23,0x8d,
  0x46,0xa9,0xeb,0x73,0xe9,0x06,0x60,0xa8,0x60,0x93,0x01,0xa7,0x07,0x46,0x08,0xb2,
  0x46,0x6e,0xc5,0xad,0x58,0x07,0x28,0x29,0x84,0xfb,0xe7,0xc0,0xf5,0x19,0x89,0x98,
  0x3b,0xbe,0x09,0x6f,0xea,0x0d,0xe9,0x6a,0xc8,0x06,0xe5,0xda,0xfd,0x56,0x4b,0xbd,
  0x1e,0x16,0xf6,0x52,0x4f,0xae,0x94,0x7a,0x6a,0xa7,0x93,0xcc,0xc7,0x17,0x1c,0x96,
  0xa6,0x2f,0x0e,0xd9,0xf2,0xe8,0xbc,0x6c,0xe5,0x19,0xcf,0xaf,0xc9,0x70,0x7b,0x09,
  0xdc,0x2e,0x6f,0xe9,0x12,0x0e,0xfb,0x26,0x8d,0xfd,0x9f,0xf3,0x6b,0x4a,0x2a,0xaa,
  0x39,0x27,0x3e,0x7b,0x12,0x3b,0xdc,0xd4,0xad,0x11,0x75,0x84,0xb4,0x7d,0x04,0x2d,
  0xc2,0x75,0x6c,0x6c,0xa2,0x15,0x29,0xa2,0x3b,0x2c,0x57,0x90,0x0c,0x6a,0xe5,0x1c,
  0xbb,0x1c,0xfb,0x70,0xb0,0x8b,0x8e,0x34,0xb7,0xcd,0x81,0xd4,0x33,0x2d,0x02,0xf9,
  0x66,0x02,0x3f,0x41,0x5f,0x0f,0x6b,0x8f,0x19,0xac,0x97,0x30,0x9c,0xd3,0x51,0x62,
  0x5f,0xad,0x7d,0x3b,0xa2,0xfb,0x58,0x41,0x86,0xdf,0x97,0xdc,0x6e,0xf6,0x64,0x25,
  0xaa,0xe6,0xcf,0xe5,0x16,0xbd,0xca,0x14,0x8c,0xda,0x10,0x08,0x7d,0xdf,0xc6,0x0e,
  0xd0,0x15,0xb2,0xd8,0xe4,0x24,0x43,0x12,0x9f,0x79,0xf6,0x3c,0x08,0xe1,0xa8,0x4d,
  0x63,0x71,0x8c,0x1c,0x04,0xc5,0x21,0xe2,0x3f,0x03,0x55,0xc9,0x89,0x69,0xfe,0x86,
  0x49,0x5b,0x44,0xbf,0x32,0x27,0x51,0xb2,0x6b,0x77,0xc5,0x01,0xe4,0xb6,0x34,0x3c,
  0x62,0xa5,0xe6,0xed,0xed,0xfd,0xac,0x7c,0x89,0xc9,0xfb,0x89,0x56,0x2f,0xdb,0x9b,
  0xdf,0x82,0xd7,0x0a,0x57,0x6e,0xa0,0x03,0xed,0xa2,0x88,0x35,0x17,0x76,0xce,0x75,
  0x75,0x54,0x8a,0x7f,0xe1,0x5e,0xeb,0x05,0x04,0x99,0xf9,0x10,0xad,0x6e,0x5c,0x65,
  0xa4,0xee,0xb6,0xe9,0xc3,0xc3,0x09,0x0d,0x14,0x9b,0x9f,0x28,0xa4,0x08,0xa3,0x6e,
  0x0d,0xdb,0x8e,0x3b,0x6f,0xa4,0xdb,0x09,0x2d,0x19,0xf5,0x99,0x72,0x77,0x66,0x77,
  0x64,0x57,0xee,0x2b,0xf4,0x5d,0x93,0x8f,0x7d,0xa1,0xbc,0x7b,0xa1,0xde,0x91,0x1b,
  0xc9,0x10,0x79,0xe2,0xfa,0xa3,0x84,0xae,0xf2,0x45,0x6c,0xe6,0xbd,0x47,0x69,0x81,
  0x12,0x7f,0x4e,0x2f,0xca,0xdc,0x1c,0x99,0xc1,0x28,0xdf,0x5c,0xdf,0x96,0xba,0x9f,
  0x41,0x29,0x07,0xa2,0x8f,0xd4,0xf6,0x58,0xf1,0xdc,0x74,0x49,0xd1,0xe3,0x5c,0x8b,
  0x68,0xa8,0x65,0x3c,0x2f,0xe7,0xf9,0xa5,0x73,0x55,0x95,0xc1,0x2e,0xba,0x27,0x99,
  0x9f,0x5f,0x74,0x90,0x86,0xdb,0x31,0x44,0x29,0x58,0xed,0x56,0x38,0x6b,0x05,0xb7,
  0x81,0x53,0x48,0xd5,0x95,0x28,0x5d,0x14,0xaf,0xd8,0x01,0xf2,0x1b,0x4c,0x9e,0x18,
  0xc6,0xd6,0xfd,0x7e,0x55,0xa8,0x11,0xf9,0xdd,0x3b,0xf7,0x76,0x16,0x21,0x84,0x45,
  0x4c,0x2b,0x1f,0x6f,0x66,0x51,0xb8,0xdc,0x84,0xb4,0xee,0x24,0xb7,0x10,0xed,0xca,
  0xd5,0x9f,0xec,0x1b,0xd8,0x91,0x84,0x59,0x47,0x4b,0xeb,0x28,0x69,0x06,0x66,0x95,
  0xeb,0x13,0xc1,0xc4,0xf5,0x14,0x49,0x82,0x65,0xc8,0x08,0x09,0x79,0xcf,0x45,0x8a,
  0x5f,0x35,0xbf,0x1a,0x8d,0xae,0x5c,0xbc,0xef,0xd2,0x95,0x3d,0x03,0x0f,0x36,0x39,
  0xee,0x04,0x52,0xf3,0x86,0x35,0xe9,0x2f,0x3d,0xa1,0xd2,0x39,0x54,0x58,0xcb,0x22,
  0x63,0x59,0x6c,0x2c,0x3c,0x07,0x05,0xf2,0xf1,0x1c,0xa9,0x9e,0x10,0xe3,0x25,0xe6,
  0x7a,0x45,0xbb,0x43,0x2e,0xaa,0x91,0xa5,0xb3,0x86,0xcd,0x1f,0xd6,0x8c,0xcc,0x69,
  0xeb,0x66,0x6b,0x53,0x5a,0xc5,0x9a,0x26,0x40,0xc2,0xd9,0x0c,0xd5,0x2a,0xd4,0x01,
  0xd5,0x29,0x1c,0xa4,0x8f,0x20,0x10,0x36,0x5e,0x46,0xbe,0x5c,0x1a,0x8d,0x1b,0x1b,
  0x3e,0x66,0x4a,0x96,0x56,0x7f,0x98,0x76,0x6c,0xb2,0xcf,0x91,0x84,0xeb,0xe9,0x42,
  0xb9,0x21,0xb0,0x0d,0x81,0xb7,0x5a,0xfb,0x3c,0xc5,0x8a,0x50,0x9b,0xb7,0xac,0x10,
  0x6a,0xd3,0x7b,0x9a,0x27,0x4a,0xe5,0x06,0x77,0xbc,0xc2,0xa5,0x66,0x47,0xfa,0x3d,
  0x76,0x70,0x7b,0x03,0x0f,0xd7,0xcd,0x8b,0x34,0x76,0xd0,0x3d,0x25,0xfb,0x7e,0x9a,
  0x9b,0xce,0x3a,0x92,0xc4,0x47,0x01,0xc1,0x32,0xd6,0x68,0x1c,0xa3,0x8a,0xdc,0xf7,
  0xcd,0x34,0xd5,0xc0,0x39,0x94,0x4a,0xe6,0xec,0x04,0x71,0xa7,0x33,0xe9,0x58,0x1d,
  0x5b,0x20,0x33,0x78,0xf6,0xe0,0xc1,0xe3,0x87,0xa6,0x29,0xde,0xb8,0x6b,0xa6,0xaa,
  0x90,0x6a,0x26,0x2e,0x7f,0xf8,0xbd,0xa0,0x53,0x01,0xc2,0x71,0x67,0x31,0xaa,0xb1,
  0x88,0xb7,0x38,0x04,0x20,0x4b,0xed,0x6b,0x6d,0x54,0xbe,0x33,0x6d,0xf8,0x92,0xe1,
  0xa2,0x2e,0xbe,0xec,0xdb,0xd6,0x04,0xad,0x67,0xa6,0x34,0xd1,0x38,0xaa,0x10,0xad,
  0x49,0x04,0x1e,0x13,0x44,0x02,0x77,0xbb,0xbc,0x42,0xb6,0x87,0x64,0xc5,0x9b,0x42,
  0xf7,0xe0,0x05,0xd4,0xb2,0xd3,0x03,0xb5,0xec,0xec,0x40,0x4d,0x9d,0x1c,0x40,0xb7,
  0x9d,0x47,0x04,0x6a,0x28,0xf2,0x47,0x51,0x7e,0x22,0xf0,0x62,0xaf,0x26,0x6e,0x27,
  0x35,0x6b,0x58,0x4b,0x71,0xb5,0x06,0x39,0xb2,0x5d,0x54,0xc8,0xa3,0x8f,0x45,0x2f,
  0x64,0x50,0x01,0xa3,0xf7,0x43,0xe7,0x25,0x92,0xf4,0xe2,0xc4,0x37,0x51,0xc0,0x44,
  0x3f,0x2f,0xad,0x53,0xbe,0x57,0xb7,0x35,0x3e,0x46,0xc0,0x18,0x6f,0xa1,0x8e,0x7a,
  0xab,0x83,0x98,0xe3,0x2c,0x84,0xd5,0xfb,0x7a,0x28,0x86,0x29,0xde,0xa8,0xa4,0xb2,
  0xe5,0xad,0xc5,0x8e,0x2c,0xfe,0xff,0x79,0xdf,0x20,0xf1,0x7a,0xd7,0x18,0x53,0x2f,
  0x9a,0xd2,0xb2,0x4d,0xf3,0xea,0xe0,0xc0,0xc1,0xad,0xfc,0x1d,0x81,0x14,0xad,0x4e,
  0x79,0xa2,0xf0,0x0b,0xae,0x3b,0x34,0xbb,0x8e,0xc0,0x04,0x2d,0xbe,0x46,0x37,0x81,
  0x1f,0x4c,0xf5,0x44,0xe0,0xe7,0xa5,0x35,0x6c,0x01,0x41,0xfc,0x95,0xb5,0xe0,0x2d,
  0x50,0x7a,0xd1,0x91,0x64,0xb1,0xd2,0x6b,0x7a,0x11,0xf7,0x43,0xea,0x67,0x66,0x6f,
  0xf6,0x5b,0xa7,0x69,0xc3,0xbe,0x09,0x5d,0x53,0xe2,0xca,0x3d,0x44,0xb7,0x1e,0xe8,
  0x72,0xdd,0x5b,0xf4,0xfc,0x3e,0x78,0x34,0xf0,0x4d,0xfc,0x7a,0xde,0xfb,0xb9,0x38,
  0xab,0x13,0x31,0xb4,0xfb,0xa2,0xaf,0x28,0xdb,0x16,0xc3,0xfd,0xcc,0xc2,0x11,0x18,
  0x3a,0x2b,0x53,0x39,0x6e,0x2a,0x44,0x5d,0x16,0xa2,0x5e,0x2e,0x43,0xc3,0x5c,0x86,
  0x98,0xb8,0xe8,0x53,0xa4,0xed,0x10,0xd5,0x8c,0x8b,0x21,0xd3,0x75,0x70,0xbd,0x57,
  0x5c,0x38,0x2b,0x73,0x60,0xfc,0x41,0x69,0xfc,0x9e,0x36,0xfc,0x40,0x93,0xe1,0xb4,
  0xbf,0xd5,0xbb,0xe7,0x0b,0x3b,0xc5,0x0b,0xfe,0xce,0x47,0xcb,0xd7,0x69,0x89,0x02,
  0x43,0x1f,0x3f,0x2f,0xad,0x01,0x2e,0xcc,0xe1,0x7e,0x36,0xd0,0xda,0x1b,0x7e,0xf4,
  0x80,0x65,0x92,0x0f,0x33,0x4b,0x40,0x7f,0xe4,0xd0,0x9a,0x71,0xa0,0x26,0x08,0x86,
  0xcd,0xda,0x95,0x75,0xb3,0x48,0x88,0x0b,0xad,0xac,0x81,0x7b,0x79,0x26,0x4f,0x69,
  0xc5,0xf7,0x92,0x9a,0x7e,0x2e,0x35,0x1d,0x8d,0x0b,0xed,0xdd,0x6c,0xa3,0x67,0xea,
  0x95,0x93,0x1d,0x6f,0xe8,0x26,0xf0,0x74,0x31,0xd8,0x87,0xab,0x17,0xc0,0x5b,0x39,
  0xa4,0x57,0x5d,0xd2,0xe1,0xbe,0xdf,0x11,0x5d,0xe8,0x56,0xc7,0xec,0x2e,0xfa,0x85,
  0x51,0x40,0xb5,0x85,0x85,0x07,0xe2,0xe4,0xfa,0xc4,0xb6,0x98,0x40,0x20,0x91,0x89,
  0xab,0xe7,0x3d,0xfd,0xde,0xb4,0xae,0xcd,0x13,0xbc,0x7f,0xb2,0xd7,0x76,0xd9,0x2a,
  0xe4,0xbb,0x17,0x52,0x3d,0xbf,0x0b,0xe1,0x81,0xde,0x0f,0x04,0x2e,0x16,0xfb,0x55,
  0xc9,0x5f,0xc7,0x87,0x80,0x42,0x23,0xfb,0xd7,0xe0,0x39,0x5b,0xb0,0xfd,0x5c,0x8e,
  0xed,0xeb,0x83,0x06,0xa9,0x0f,0x8a,0x59,0x96,0xdf,0x13,0x3d,0x00,0x2d,0x91,0xa6,
  0x5f,0x24,0xcd,0x0f,0xda,0x73,0x6a,0xf9,0xb9,0x24,0xbd,0xdd,0xeb,0xfe,0x62,0xf8,
  0x43,0x17,0x57,0x16,0x2e,0xae,0x07,0xcf,0x87,0x7b,0xa9,0x48,0x59,0x9a,0xfb,0x6b,
  0xcc,0x50,0xae,0x00,0x85,0x21,0xd1,0x1b,0x5b,0x5a,0x66,0x4f,0xf4,0x4d,0x28,0x8a,
  0x39,0x88,0x4f,0x44,0x07,0x4b,0xd0,0x5e,0x69,0xba,0xf1,0x66,0xde,0xc1,0xc5,0x4d,
  0x0c,0x5b,0x98,0x3b,0x28,0x9c,0x1a,0x61,0x3a,0xfa,0x57,0x12,0x28,0x0b,0xe5,0xe4,
  0x20,0x43,0x46,0x8f,0x5e,0xa9,0xc7,0x90,0xd6,0x98,0x3e,0xe0,0xe4,0xfa,0x7b,0x22,
  0xbb,0x54,0xd9,0x83,0x53,0x9e,0x9e,0x55,0x93,0xa7,0xfd,0x6a,0x7a,0xe9,0xf0,0xbe,
  0xd9,0x50,0xec,0x70,0x40,0x89,0xfb,0x52,0x25,0xad,0x5c,0x8b,0x7b,0xdb,0x3a,0x59,
  0x36,0x44,0x96,0xf5,0xc3,0xd0,0x86,0x4c,0xc8,0xa9,0xd1,0xb2,0x7e,0xdd,0xdd,0x87,
  0xc7,0x74,0x0f,0x22,0xf7,0xb5,0xb7,0x16,0x69,0x67,0xdf,0xef,0x8a,0xce,0x5e,0x15,
  0x09,0x6f,0x76,0x8a,0x8d,0x0e,0xaa,0x7b,0x5d,0x84,0x3e,0x68,0xf5,0x04,0x7e,0x74,
  0x1f,0xc5,0xc2,0x72,0xdf,0xde,0x6b,0xd4,0xdd,0x19,0xf2,0xb9,0x8b,0xfb,0xf8,0x42,
  0x9d,0x0c,0xb0,0x65,0x76,0x5a,0x5d,0xb3,0xdf,0x1a,0x14,0x86,0x47,0x9f,0x1e,0xd4,
  0xc3,0xec,0xef,0xb5,0x2b,0xbe,0x4b,0x27,0x6a,0x0f,0xcf,0xcd,0x27,0x5b,0x3f,0x7c,
  0xde,0x79,0x41,0x37,0x3f,0x97,0xa9,0x68,0x29,0x0f,0xb2,0x8a,0xf0,0x52,0x8d,0x80,
  0xdc,0x41,0x41,0x3b,0x56,0x6e,0x2d,0x1f,0x36,0x85,0x53,0x8d,0x6d,0x4b,0xb9,0x5f,
  0x89,0xf3,0x98,0x54,0xa7,0x0d,0xcf,0x17,0x51,0x97,0xde,0x2c,0x6b,0xb2,0xd1,0x4e,
  0x67,0x96,0xf4,0x07,0x5c,0xfc,0xab,0xda,0x8b,0x4f,0xa8,0x1e,0x1a,0x93,0x23,0x4f,
  0x5c,0xb5,0x78,0x99,0xfb,0xbd,0xa3,0xb8,0x3e,0xdf,0xff,0xc0,0x8b,0xb0,0x21,0xea,
  0xf8,0xe9,0xa3,0xcc,0xe7,0x4e,0x0f,0xc8,0x62,0x06,0xde,0x75,0x61,0x50,0x05,0x58,
  0x2b,0xcd,0xce,0x90,0x42,0x8f,0x85,0x55,0x3c,0x55,0x8c,0xfb,0xfc,0xa1,0x3e,0xfb,
  0xf5,0x55,0x8d,0x39,0x36,0xbb,0xa9,0x9d,0xbd,0x08,0x6d,0x0a,0xc6,0x5b,0xad,0x56,
  0x71,0xb8,0xfc,0x46,0xbf,0xd4,0xa0,0xe8,0x65,0xc8,0x39,0x69,0xd4,0x86,0x6f,0x4a,
  0x50,0xad,0x0a,0x56,0x0e,0xc9,0x2d,0x6f,0x55,0x43,0x18,0x4c,0x7d,0xec,0x33,0x13,
  0xe1,0xa9,0xe1,0x2d,0x3d,0xab,0x37,0x54,0x90,0xc2,0x3b,0x38,0x93,0x9a,0xec,0x8b,
  0xb4,0xe0,0xed,0x71,0xc0,0x29,0x24,0x86,0xa0,0x4f,0xbb,0x40,0xfb,0x32,0x45,0x65,
  0x28,0x90,0x8d,0x4c,0x27,0x20,0xde,0xb8,0xb3,0x8c,0xc4,0xd9,0x6c,0x25,0xde,0xa5,
  0x09,0xab,0x0b,0xba,0xa2,0x88,0xec,0x52,0x56,0x85,0x72,0xc1,0x1b,0xc5,0x5f,0x45,
  0x7a,0x70,0xfa,0x86,0x9e,0xd5,0xaa,0x68,0xa5,0x8a,0x02,0x49,0x54,0xb0,0xeb,0x90,
  0xb6,0xa3,0x42,0xb0,0x46,0x98,0xa0,0x49,0x3e,0x38,0x7b,0x81,0x4d,0x0a,0x55,0x7e,
  0x9a,0xb6,0x57,0x93,0x3f,0x2d,0xb8,0x2b,0x0b,0xdf,0xbd,0x45,0x8a,0x81,0x11,0x61,
  0x64,0x0d,0x5e,0xed,0xcc,0x34,0x77,0x72,0x5a,0xab,0x78,0xab,0xd4,0x02,0xbd,0x47,
  0xad,0x5a,0xe8,0xca,0x55,0x60,0xb5,0xb3,0xd7,0x36,0xe5,0xf7,0x83,0x82,0xd8,0xed,
  0x79,0x07,0x15,0x5c,0x35,0x85,0xaf,0x7a,0xb3,0x84,0x72,0x41,0x52,0x7f,0x03,0xfc,
  0x5e,0x50,0x8e,0x8d,0x48,0xf3,0x09,0x18,0xd2,0xbb,0x9f,0x19,0xbd,0x3f,0x78,0xdf,
  0x7a,0xe2,0xf2,0xf2,0xe2,0xd9,0x27,0xa0,0x77,0x19,0x7b,0xce,0x67,0x46,0xef,0x19,
  0xf2,0xf8,0x57,0x21,0xe9,0xc4,0xc5,0xeb,0x4f,0xc0,0xf0,0x62,0xb5,0x0f,0xbf,0x2a,
  0x0d,0x2d,0xa9,0x62,0x85,0x16,0xe6,0xa9,0xd5,0x43,0x4a,0xa3,0x42,0xe1,0x54,0x6b,
  0xde,0xba,0x4a,0x12,0x60,0x5a,0xeb,0x28,0xad,0x11,0x2b,0x29,0x80,0x71,0x43,0xc7,
  0x49,0xee,0xd7,0x49,0x5b,0xe3,0x6a,0x42,0x9a,0xa2,0x1f,0xae,0x28,0x17,0x83,0x9d,
  0x0d,0x6c,0x5b,0x91,0xa7,0x74,0x66,0x71,0xc5,0xcb,0x53,0x64,0x36,0xbd,0x60,0x1d,
  0x92,0xc2,0xcb,0x2e,0x3b,0xde,0xc0,0xc7,0x23,0x3a,0xfc,0xc6,0x25,0xf2,0x5d,0xe2,
  0xf5,0xda,0x8f,0xdd,0x03,0x6f,0x74,0x6b,0x67,0x5d,0x7e,0xe3,0x5b,0x12,0xe5,0xfb,
  0xbc,0x81,0x85,0xba,0xc7,0x6f,0x3c,0x0b,0xd7,0x94,0x28,0xff,0xc6,0x75,0x57,0x98,
  0x39,0x36,0xcc,0x8a,0x2f,0x82,0x2e,0x3c,0x5b,0x75,0x57,0xb4,0xfa,0x48,0xd6,0x09,
  0xad,0xae,0x4c,0x64,0xf5,0x4e,0xba,0xc5,0x77,0xa5,0xd9,0x81,0xb9,0x2f,0xf2,0x42,
  0xd0,0xa1,0xb0,0x6c,0x09,0xdd,0xb3,0x56,0x96,0x78,0x24,0x98,0x49,0x97,0x8c,0x15,
  0xf6,0x8f,0x32,0xe3,0x92,0x1b,0xf6,0xcf,0x24,0x2b,0xd2,0x9f,0x4b,0xd1,0x78,0x2a,
  0x4b,0xa6,0xe2,0x1d,0xa6,0x54,0x95,0x0c,0x55,0x1a,0x51,0x55,0x24,0x84,0x01,0x14,
  0x39,0x49,0x92,0x54,0x05,0xc9,0xd6,0x5a,0xf9,0x0a,0xed,0x3b,0x68,0xb7,0xbd,0x04,
  0xca,0x04,0x4b,0x46,0xa9,0x57,0x2f,0xce,0x9f,0x89,0x57,0xdf,0x1d,0xbf,0xfa,0xf6,
  0xdb,0x8c,0x3e,0x3b,0x95,0xbf,0x12,0xab,0xb4,0x8e,0x65,0x0b,0xad,0xd7,0xf4,0xe0,
  0x9e,0x78,0xc9,0xb4,0x4b,0x86,0x15,0xbf,0x8a,0x8d,0xad,0x37,0x6e,0x0c,0xbe,0x7e,
  0x22,0x62,0x69,0x9d,0xcc,0x16,0x62,0xe7,0xf4,0xe0,0x9e,0x88,0x71,0xea,0x25,0xc3,
  0xeb,0x1c,0x3b,0x7f,0x73,0x37,0x98,0xde,0x62,0xfd,0xc7,0xf9,0xbd,0x7a,0x5f,0xc0,
  0xfd,0x6a,0x54,0xe1,0xf7,0xb9,0xad,0x92,0x4c,0xd1,0x68,0x92,0x16,0x48,0x59,0x97,
  0x3b,0xd6,0x71,0x53,0x48,0xdf,0x82,0x0d,0x28,0x37,0x3d,0xc5,0x76,0x0c,0x2c,0x76,
  0xfb,0xb8,0xbf,0xc3,0x97,0xc8,0xbb,0x5e,0x04,0xb3,0xb0,0xca,0x05,0x48,0x3d,0xce,
  0x62,0x2d,0x41,0x69,0x73,0x26,0xdb,0x2a,0x69,0x9d,0x8c,0x6b,0x67,0x6f,0x43,0xa1,
  0xbe,0xc6,0x22,0x6c,0xb5,0x49,0x2e,0x50,0xd6,0x8e,0x13,0xb0,0x31,0xaa,0xfa,0xc8,
  0x88,0x36,0x05,0x76,0x80,0xf4,0x06,0x94,0xf9,0x5d,0xbc,0x16,0xb4,0xed,0x82,0x56,
  0x1c,0x4d,0x91,0x6f,0xc9,0xe2,0x3f,0xde,0x11,0x96,0x2b,0x49,0x1d,0x90,0x88,0x24,
  0x54,0x1f,0x88,0x52,0x44,0x3c,0x7f,0xc6,0x69,0x20,0xa1,0x68,0xc1,0x75,0x0d,0x48,
  0xcd,0x53,0x75,0x7f,0xeb,0x73,0x73,0x23,0xcb,0xa1,0xa4,0x0c,0x79,0xe3,0xd2,0x5e,
  0x5a,0x5a,0x3f,0xf0,0x14,0xeb,0x04,0x36,0x1e,0xaa,0x28,0x3e,0x95,0x8f,0x0a,0xe4,
  0xfe,0x5b,0x21,0x99,0x6d,0xf6,0xbf,0x55,0x9b,0xfd,0x55,0x08,0xa6,0x85,0x00,0x00,
  0xa7,0x47,0x47,0x6a,0xaf,0x1b,0xae,0x07,0xf6,0x77,0xa8,0xfa,0x12,0xdb,0x26,0x42,
  0x6e,0x12,0x66,0xe1,0xc3,0x27,0x4e,0xa8,0xb4,0x37,0xab,0xab,0xef,0x82,0xbe,0xc0,
  0x43,0xdd,0x5e,0x78,0x71,0xd2,0x92,0xda,0x5c,0x37,0x68,0xf3,0xd6,0xc0,0x51,0x41,
  0x6c,0x5e,0x2d,0x81,0x40,0x6b,0xee,0x26,0xe7,0xbe,0x4b,0x97,0xdf,0xdc,0x5e,0x38,
  0x75,0x03,0x7b,0x3f,0xf3,0x6f,0xb0,0x9b,0x62,0x34,0x76,0xbe,0x5c,0x69,0x84,0x35,
  0xd2,0x16,0x65,0x9f,0x42,0xad,0x03,0xea,0xa9,0x82,0xed,0x94,0xd4,0xda,0x7e,0x7d,
  0xd1,0x88,0xe9,0x11,0x00,0x6d,0x3f,0xdf,0xcb,0x28,0xc9,0x04,0x45,0xee,0xc7,0xb3,
  0x3e,0xef,0x8b,0xcf,0xca,0xdb,0xeb,0xd2,0xb3,0x4a,0xe9,0x52,0x39,0x79,0xad,0x4a,
  0xa6,0x76,0xf6,0xfd,0x8a,0xc4,0x40,0x3c,0x07,0xe1,0x42,0x2c,0xe2,0x75,0xaa,0xb2,
  0x40,0x4e,0x3f,0x76,0xe3,0x98,0xf4,0xac,0xb1,0x6d,0x98,0x09,0xfe,0x9a,0xdf,0x52,
  0x2f,0xed,0x8e,0x2e,0x77,0x0d,0xca,0x4e,0x6d,0xae,0xcd,0x5b,0xa3,0x4b,0x69,0xdb,
  0x31,0x36,0x65,0xc6,0xf6,0x8f,0x7c,0x0f,0xe9,0x14,0xda,0x6e,0xfc,0xdf,0x46,0x52,
  0x79,0xbc,0xbf,0xb1,0xac,0xca,0x44,0x4d,0x26,0xa9,0x79,0x2d,0xc9,0xbf,0x21,0x49,
  0xcd,0xe8,0x22,0x13,0x35,0x7b,0xe5,0x46,0xad,0x03,0x5c,0x89,0xfe,0xa5,0xbd,0x5c,
  0x8d,0x45,0x29,0x2e,0x7a,0xcc,0xf5,0x83,0x0c,0x98,0x3e,0xd3,0x76,0x01,0x0f,0x41,
  0x2b,0x25,0x9c,0xd4,0x94,0x77,0xcf,0x00,0xea,0x6e,0x6b,0xde,0xa2,0x68,0x1f,0x85,
  0x62,0xca,0xed,0xd7,0x18,0x90,0x03,0xf2,0x9c,0x5d,0x60,0x2e,0x9e,0x29,0x20,0xea,
  0xde,0x6a,0xec,0xca,0x90,0xdc,0xc7,0x57,0xa6,0x2c,0xf8,0x05,0x36,0x6c,0xc1,0xea,
  0xdb,0x4f,0xf7,0x97,0x39,0x97,0x9e,0x79,0x35,0x97,0xb8,0x13,0x29,0xd0,0xdc,0x4b,
  0xbe,0xaf,0x7e,0xce,0xbc,0xb9,0xda,0xd7,0xde,0xa9,0xd7,0xd8,0x9d,0x57,0xd9,0x8e,
  0xb3,0xa7,0x32,0x47,0x87,0xca,0xfe,0x57,0x81,0x9e,0xed,0x48,0xbb,0x5e,0x4b,0x8e,
  0x23,0x95,0x97,0x07,0xa6,0x65,0x7f,0xa5,0x40,0x79,0x98,0xa0,0x6d,0xda,0x3f,0xe5,
  0x32,0x35,0xc1,0x28,0x7e,0x87,0xc2,0xa6,0x30,0x7a,0xc7,0xfc,0xac,0xd4,0x9d,0xb4,
  0x08,0x54,0x8f,0x67,0x73,0xf8,0x2b,0xf4,0xd9,0x0b,0xff,0x35,0x3a,0x60,0x00,0xa8,
  0x7f,0x72,0xbb,0x72,0xe5,0x0b,0x7c,0xaf,0xe7,0xa5,0x68,0x86,0x65,0xff,0xf8,0x06,
  0x1a,0x2f,0xa1,0x1b,0x4d,0x03,0x48,0xc8,0xf4,0x16,0x14,0x5c,0x8e,0x9b,0x36,0xd4,
  0xce,0x2e,0x9f,0xbf,0xfa,0x83,0xae,0x3b,0xe5,0xf8,0xfc,0xd3,0xc4,0xe8,0x0f,0x30,
  0x91,0xbf,0xa9,0x08,0x49,0x65,0x7b,0x93,0x7e,0x7f,0xef,0xfe,0x92,0x94,0xe7,0x07,
  0x5e,0x84,0x30,0x59,0xf0,0xed,0x38,0xbc,0xc4,0x51,0x0e,0x0a,0x3f,0xd9,0xd1,0x10,
  0x13,0x11,0x84,0x54,0x71,0xc8,0xfe,0x76,0xb5,0x24,0x90,0x73,0xf8,0x3d,0xf6,0x61,
  0xb6,0xb8,0x45,0x8d,0x01,0x6b,0x33,0xbe,0xe2,0x07,0x44,0xaf,0xf0,0x95,0xc8,0x77,
  0xe4,0x87,0xaa,0x62,0x15,0x05,0xf7,0x13,0x84,0x83,0x86,0x7c,0x5d,0x25,0x20,0xbf,
  0x4a,0x28,0x72,0xa8,0x10,0x0c,0xbe,0x29,0x0b,0x47,0xa1,0xf1,0x73,0x09,0xc8,0xd7,
  0xeb,0x64,0xf1,0x9b,0x0a,0x08,0x73,0xb7,0x98,0x5f,0x2d,0x67,0x80,0xa8,0xd0,0xb8,
  0x76,0x86,0xc2,0xfe,0x79,0x08,0x0a,0x27,0x4f,0xc4,0x5b,0x90,0x4f,0xbc,0x39,0xbf,
  0x3c,0x7f,0xfb,0xe2,0xd5,0xef,0x2f,0xbe,0x43,0x05,0x0c,0xbc,0x6a,0xe4,0x84,0x7d,
  0xf1,0x52,0xc6,0xb2,0xa2,0xfe,0xfd,0xe5,0x37,0x0d,0xe2,0x26,0xf6,0x07,0xf0,0x41,
  0x15,0x2f,0x69,0xe5,0x2b,0xfa,0x3e,0xb1,0x2b,0xce,0x41,0xab,0xab,0xab,0x9d,0xbd,
  0xb4,0xa9,0xea,0x2d,0xb0,0x83,0xa9,0x7b,0x1f,0x42,0x96,0x89,0x07,0xd7,0x0f,0xc5,
  0xef,0x89,0x5c,0x88,0xee,0x19,0x68,0x96,0x3d,0x46,0x8a,0x7d,0x09,0x88,0x0a,0x6b,
  0xb6,0xa8,0x56,0x8d,0x89,0x5c,0x28,0x2b,0x91,0x42,0xbd,0x1d,0x79,0x43,0x00,0xeb,
  0x26,0x9f,0xce,0xd5,0x62,0x86,0x03,0xc9,0x24,0x06,0x2a,0x18,0xea,0x81,0xcc,0xb9,
  0xfa,0x9d,0x47,0x16,0x21,0x27,0x46,0xd3,0x66,0xc4,0x6a,0xde,0x0a,0x49,0xa4,0xe3,
  0x63,0x71,0x7e,0xf9,0x7b,0x14,0xc3,0xfd,0x79,0x0d,0x0a,0x98,0xcc,0x88,0x44,0xcc,
  0x91,0xe1,0x1e,0x09,0x9c,0x1f,0xa1,0xaf,0x18,0x88,0x2b,0x3a,0x70,0x8b,0x79,0x7e,
  0x63,0xc7,0x38,0x66,0x4e,0x72,0x2a,0x6c,0x1f,0x1e,0x0b,0xca,0x63,0x83,0x00,0x82,
  0x83,0x8a,0x5b,0xf4,0x97,0x27,0xc4,0x5a,0x0f,0xea,0x33,0xd4,0x2d,0x13,0xdb,0xeb,
  0x5c,0x5b,0x07,0xf3,0x04,0xff,0x11,0x15,0x70,0xaf,0xd4,0x81,0xb1,0x6f,0xe9,0x70,
  0xf6,0xe4,0x06,0x45,0x8f,0xe1,0x4d,0x6b,0x46,0x37,0xad,0x2b,0xdc,0xd4,0x65,0x0b,
  0x7f,0xf0,0x4a,0x7f,0x38,0xc9,0xc0,0xc9,0xe3,0x1f,0xf4,0x59,0xd8,0x86,0xfc,0xa0,
  0xa0,0x04,0x0d,0xeb,0x15,0x4f,0xa8,0xf5,0xc3,0x87,0xcd,0xdd,0x58,0x7b,0x80,0x2f,
  0xc3,0x2e,0x42,0x67,0x72,0x99,0x44,0xf0,0x46,0xc9,0xc8,0xc5,0x2d,0xd9,0xf4,0xe1,
  0x83,0xf1,0xfb,0xf3,0xb7,0xf0,0xf9,0x92,0xf0,0x7b,0xaa,0x79,0x7f,0x6a,0x53,0xe6,
  0x44,0x7f,0x95,0xb6,0xc4,0x26,0x64,0x4a,0xc2,0x99,0xe0,0x61,0x27,0x93,0x89,0x11,
  0x33,0x20,0xe3,0x89,0x3c,0x0f,0x61,0x18,0x85,0xb1,0x88,0x04,0x78,0x3a,0x91,0x23,
  0x3c,0x44,0x77,0x1a,0x42,0x7c,0xf8,0x20,0x8e,0xff,0xcb,0x1f,0x8f,0xeb,0x94,0x74,
  0xfb,0x40,0xd9,0x8d,0x46,0xfd,0xc9,0xe8,0xc7,0x27,0x3f,0x7d,0xf8,0x0f,0x8d,0xe3,
  0x16,0x35,0xd6,0x69,0x28,0x35,0xb6,0x37,0xab,0x3f,0x4c,0x01,0x35,0xc0,0x92,0x84,
  0xce,0xf5,0x95,0x29,0xa7,0x93,0x21,0x7f,0x8d,0xa0,0xb4,0x58,0x82,0xe3,0x3f,0x78,
  0xb0,0x23,0xc6,0xb1,0xd1,0xa0,0xc1,0xb7,0xdb,0xf5,0x07,0x1e,0xa4,0x75,0xed,0xb8,
  0x71,0xdd,0xf8,0xe3,0x1f,0x8d,0x46,0x43,0x09,0xbb,0x1a,0xf8,0x35,0x72,0x02,0x5e,
  0xec,0xb6,0x22,0xf7,0x4f,0x50,0xe3,0x7a,0xe0,0xde,0x88,0xf3,0x28,0x0a,0xa3,0xba,
  0x71,0xfe,0x9e,0x12,0x7c,0xb0,0x09,0xf8,0x3c,0xeb,0x92,0xbe,0xcd,0xc3,0xc2,0xef,
  0x3a,0x00,0xa1,0xd3,0x44,0x6e,0x53,0xc5,0x13,0x7a,0xf3,0xb9,0xbc,0x96,0x5c,0x50,
  0x0f,0x88,0x5f,0xea,0x05,0xd5,0xd2,0x22,0x65,0x31,0xfe,0x93,0x09,0x89,0x34,0x2f,
  0x58,0x12,0x61,0x91,0x2d,0x43,0x75,0xda,0x4f,0x90,0x0d,0xe2,0x0d,0x82,0xde,0x54,
  0xb0,0x9a,0x30,0x2e,0x1e,0x6d,0x64,0x8f,0x0c,0x97,0xd0,0x36,0xee,0x1a,0xf4,0x69,
  0x98,0xa0,0x1e,0x4d,0xce,0x36,0x6a,0xa6,0x44,0xb9,0xa8,0x15,0xbe,0x83,0x3d,0x5b,
  0xd0,0x81,0x4e,0x6d,0x8e,0xca,0xad,0x95,0x93,0x47,0xa6,0x47,0x29,0x88,0xa8,0x3f,
  0x7f,0xfb,0xf6,0xb5,0x30,0x8e,0xa2,0x96,0xdc,0x2a,0x3a,0x32,0x1a,0x29,0x7e,0x19,
  0x86,0x91,0xbc,0xc7,0x80,0x53,0x3a,0x2d,0x59,0xc7,0xf8,0x18,0x33,0x95,0x6a,0x0e,
  0x00,0xea,0xc6,0x1b,0x05,0x90,0x14,0x68,0x4a,0x6e,0x5d,0x84,0xb2,0xc9,0x96,0x78,
  0xba,0x70,0x71,0x84,0x40,0xd6,0xd8,0xa4,0x1f,0x43,0x91,0x55,0x92,0x04,0x3d,0xba,
  0xa5,0xc0,0x0a,0x03,0x2a,0x84,0x01,0x79,0x2c,0x24,0x11,0x21,0xfa,0x77,0x0d,0x92,
  0x62,0xaa,0x52,0x36,0xd5,0x7f,0x82,0x37,0xf6,0x90,0x39,0x47,0xd9,0x2f,0x1d,0xc2,
  0xe1,0x15,0x7e,0x1a,0xc6,0x90,0x52,0x68,0x32,0x9d,0xf8,0x6c,0x0a,0x27,0x44,0xfd,
  0x2d,0x61,0xc1,0xd5,0xa1,0x02,0x85,0x9c,0x84,0xbd,0xfa,0x3c,0x1a,0xaf,0xd5,0x53,
  0x60,0x80,0xc4,0x77,0xa3,0x25,0xfe,0x80,0x23,0x4c,0x60,0x0b,0x2d,0x0b,0x36,0xe8,
  0x74,0x63,0xa6,0xca,0x29,0x6d,0x99,0xa8,0x67,0xc7,0x43,0x41,0xea,0x07,0x4c,0x11,
  0xd2,0xd0,0x99,0xcc,0x38,0x61,0xdb,0x18,0x15,0xf3,0x70,0x5e,0xb1,0xf5,0x40,0xd9,
  0xa6,0x40,0xd4,0xb2,0xf7,0xc9,0x61,0x80,0xc1,0x00,0x13,0xef,0x6a,0x8c,0xe5,0xd7,
  0x91,0xb3,0xf6,0x82,0xd0,0x88,0x09,0x4c,0xfc,0x8e,0x38,0x2d,0x50,0x52,0x8a,0x32,
  0x5a,0x14,0x1f,0x51,0x9a,0x27,0xb0,0x31,0x21,0x38,0xb6,0x38,0xae,0x47,0x67,0x6a,
  0xd0,0x57,0x50,0x71,0x35,0xdc,0xff,0x6b,0xc6,0x10,0x8e,0x2a,0x68,0x66,0xe3,0xc3,
  0x3a,0xac,0xb7,0x04,0xe6,0xf9,0xdb,0x97,0x2f,0x8e,0x71,0x76,0x56,0x9d,0x30,0xf1,
  0xbd,0x77,0xae,0xc4,0x8c,0x4b,0xf9,0x29,0xa7,0xf2,0xd4,0x94,0x13,0xa9,0x91,0xf7,
  0x20,0xe8,0xaf,0x3a,0x50,0x6a,0x88,0x4d,0x2d,0xdb,0x79,0x20,0x40,0x58,0xfe,0xa8,
  0xee,0xd4,0x44,0x76,0xd2,0x8d,0xc8,0xf6,0xe1,0xdd,0x1b,0x0e,0x61,0x5d,0xd8,0x78,
  0xe9,0x9e,0x23,0x2b,0x48,0xba,0x01,0x1d,0xc2,0xc1,0x2c,0x9c,0x22,0xc8,0xe6,0x2a,
  0x01,0x68,0xdb,0xae,0x00,0x6e,0xc7,0xc8,0xd8,0x3d,0x3d,0x3a,0x52,0x22,0x64,0x92,
  0xed,0x39,0x22,0x9a,0x34,0x61,0x7d,0x5d,0xfb,0x9d,0x22,0x29,0x92,0x76,0x38,0x6b,
  0xd1,0x02,0x71,0x40,0xfc,0x07,0xa9,0xa6,0xe1,0xdd,0xeb,0xd0,0x73,0x64,0x02,0x4f,
  0xa1,0x29,0x28,0xbe,0xc0,0xd9,0xab,0xdb,0x56,0x2e,0x0c,0xa8,0x5a,0x97,0x9a,0x49,
  0x5f,0xd3,0xbb,0x95,0xa2,0x31,0x11,0x75,0x7c,0x73,0x66,0x72,0x26,0x48,0x27,0xb2,
  0x48,0x39,0xbd,0x50,0xe1,0x32,0xe9,0xe5,0xd7,0x09,0xc8,0x88,0x15,0xc7,0x25,0x87,
  0x29,0xfd,0x20,0xa4,0x81,0x4f,0xd5,0xb0,0xf4,0x49,0xb8,0x58,0xbc,0x26,0x19,0x0c,
  0x88,0x77,0x74,0x2b,0x77,0x05,0x48,0xa1,0x1e,0x69,0xfb,0xcf,0xd4,0x51,0x6a,0x0d,
  0x34,0x10,0xd7,0x0d,0x6a,0x28,0x0d,0x42,0x8b,0x20,0x81,0x27,0xcb,0x4b,0x5f,0x9d,
  0x34,0xc4,0x13,0x61,0x3c,0x92,0xd5,0x9f,0x86,0x18,0xc9,0x6b,0xda,0x63,0x26,0x40,
  0x10,0x7e,0x89,0x81,0x46,0x57,0x9a,0x5a,0x36,0x33,0xf9,0x14,0x61,0xce,0x64,0xe7,
  0x1c,0xe7,0xbb,0xe6,0xc8,0xf6,0x52,0x4a,0xf6,0x4b,0xae,0x6c,0x36,0xf6,0x7c,0xf3,
  0x16,0xab,0x0a,0xf7,0x74,0xe3,0x27,0x12,0xed,0x91,0xc1,0x9f,0x4e,0x35,0x34,0x32,
  0x05,0x24,0xa6,0x13,0xc6,0x46,0x9f,0x9c,0xec,0x37,0x92,0x0d,0xd4,0x1b,0xea,0xbe,
  0x81,0x02,0x22,0x69,0x89,0xfc,0x77,0x84,0x8f,0x90,0x13,0x89,0x2e,0x70,0x54,0xa4,
  0x6e,0xa4,0xd4,0x27,0x50,0xb0,0x06,0x77,0xca,0xd0,0x34,0x36,0x77,0x78,0x2f,0x67,
  0x6f,0x5d,0x3e,0x27,0xfa,0xd4,0x73,0x62,0xe0,0x78,0x97,0x20,0x7f,0xd1,0x99,0x04,
  0x6b,0xdf,0xcf,0x46,0x92,0x4d,0x85,0xf1,0xe6,0xc5,0xf1,0xb6,0x46,0x92,0xf3,0xc1,
  0x77,0x0d,0x89,0xd8,0xca,0xbe,0xe5,0x84,0x12,0x5f,0x7e,0x29,0x3e,0x9a,0x6c,0x0d,
  0x22,0x45,0x81,0x72,0xe3,0xe2,0x94,0x18,0x4d,0x62,0x09,0x86,0x6d,0x64,0x46,0x8f,
  0xe6,0x44,0x65,0x29,0x98,0xc1,0xcc,0xc6,0x6e,0xdb,0x98,0x5b,0x28,0x77,0x45,0xf9,
  0xf5,0x09,0x79,0x06,0xd4,0x90,0xf8,0xf0,0x8a,0x27,0x3f,0xfe,0x94,0xca,0x0b,0xb4,
  0x85,0x02,0xd5,0x78,0xf2,0xa3,0x81,0xa5,0x26,0xdf,0x10,0xc4,0x4d,0xbe,0xd7,0x87,
  0x9b,0x7c,0x1b,0x0f,0x37,0x5b,0x3b,0x74,0xc6,0x4f,0xb9,0xfc,0x51,0x47,0x10,0x63,
  0x59,0x12,0xbd,0x64,0xb2,0x33,0x0d,0xc5,0xef,0x48,0xf9,0x48,0x5a,0x7c,0x7e,0x9f,
  0xec,0xd4,0xc4,0x28,0xd6,0xc7,0xc8,0x13,0x20,0xb5,0x33,0xe3,0x08,0x0b,0xe0,0x73,
  0x7c,0x5d,0x13,0x43,0x1c,0x19,0xd2,0x9d,0x63,0x12,0x41,0x36,0x28,0xb3,0x8c,0xc3,
  0x02,0x60,0xf5,0xe4,0xac,0x00,0xca,0x68,0x76,0xf0,0x31,0x3c,0x5d,0x51,0xd2,0xd3,
  0x64,0x8c,0x6b,0x3c,0x2f,0x63,0x0b,0x40,0xbc,0x6e,0x3f,0xa3,0x23,0x39,0xe4,0x28,
  0x11,0x68,0xe5,0x49,0x35,0x5a,0x38,0xad,0x01,0x4f,0xbb,0xdd,0x1c,0x4a,0xa4,0x89,
  0xa6,0xad,0x75,0x10,0x2f,0xbc,0x59,0x52,0xdf,0xd0,0xbb,0x4d,0x80,0xbc,0x4b,0x15,
  0x5c,0x3e,0xf7,0xdd,0x60,0x9e,0x2c,0xce,0xf0,0x51,0x5b,0x79,0xbf,0xa2,0x4d,0xa1,
  0x5c,0x27,0x50,0x70,0xb2,0x9b,0x40,0x2a,0x29,0x2e,0x69,0xe4,0xfa,0xf9,0xcc,0x80,
  0xbd,0x0e,0x9d,0x97,0xdd,0x27,0xaa,0x69,0x69,0xaf,0xea,0xee,0xe4,0xcc,0x28,0x25,
  0xd2,0xe9,0xa8,0x55,0xa9,0x16,0x44,0x1d,0x52,0xd3,0x69,0xeb,0xb6,0xa8,0x85,0x09,
  0xac,0x95,0x88,0xe8,0xcf,0x89,0x68,0xf9,0x63,0xc9,0x86,0x46,0x8b,0xbe,0xb7,0x59,
  0x37,0x0c,0xe9,0x4a,0xc1,0x48,0x7d,0x74,0x16,0xdf,0xd0,0x78,0x34,0x5b,0x26,0x5f,
  0xcf,0x43,0xe2,0x50,0x9c,0xf1,0x07,0xf4,0x8c,0x1f,0xb7,0x33,0xef,0xd0,0xf8,0x8e,
  0xbe,0xef,0x60,0x8c,0xd3,0x27,0x83,0xfc,0x11,0x5c,0x13,0x2c,0x0c,0xf3,0x30,0x7f,
  0xd8,0xc5,0xf1,0x9d,0xec,0xf1,0x4b,0x72,0x00,0x71,0x7e,0x03,0xb6,0x39,0x3e,0xc6,
  0x6b,0x47,0xc6,0x32,0xeb,0x5d,0xd5,0x85,0x5f,0x3e,0x32,0x16,0xaa,0x93,0x8e,0xe4,
  0xf9,0x2a,0xc4,0xe2,0x0c,0x34,0x5d,0x1d,0xcd,0x87,0x2e,0x29,0xa9,0xfb,0x18,0x27,
  0xb3,0xdb,0xda,0xb8,0x06,0x16,0x77,0x7d,0x90,0x4c,0xca,0xdc,0xaf,0xa8,0x27,0xc9,
  0xda,0x0b,0x32,0x41,0x99,0xb4,0x15,0xc7,0x7a,0x86,0x4c,0x95,0x3b,0xad,0xa6,0x49,
  0x3c,0x69,0xe7,0x02,0xb5,0x98,0x6c,0xa3,0x8f,0xcf,0x57,0xe8,0xad,0xf5,0xf8,0x0b,
  0x6e,0xa6,0xe9,0x2b,0x22,0x2d,0xce,0x72,0x4c,0x17,0x34,0x5b,0xe3,0x68,0x09,0xca,
  0xe8,0x08,0xab,0xfb,0xd2,0x92,0x83,0xf4,0x00,0x21,0xe5,0x39,0x4d,0x79,0x7f,0xe1,
  0x94,0x54,0x6a,0xb5,0x53,0xbe,0x3d,0x04,0xc1,0x07,0xad,0x44,0x06,0x55,0x21,0xba,
  0x6a,0x71,0xa6,0x03,0xeb,0x47,0x9a,0xeb,0x30,0x1a,0x1b,0xd5,0x68,0x90,0x1f,0x64,
  0x8c,0x95,0x05,0x78,0x8b,0x9b,0x89,0xf1,0xfc,0xe2,0xd9,0xb9,0x31,0xbe,0x73,0x61,
  0xc1,0xb2,0x6e,0xd9,0x9b,0xc5,0xae,0x94,0xde,0x30,0xe8,0x2c,0x53,0x3a,0x43,0x25,
  0xf4,0x98,0x1f,0xd7,0x2a,0xd0,0xbc,0x14,0x73,0xe4,0xfd,0x13,0x58,0x6c,0xc8,0x3e,
  0x9c,0x33,0xca,0xc9,0xd4,0x8f,0x7f,0xfc,0xf2,0xf1,0x59,0xcd,0xf8,0xe9,0x78,0xde,
  0x14,0x53,0xea,0x5c,0xdf,0x18,0x5f,0xc2,0x9a,0x73,0xc2,0x0a,0xe6,0xf3,0x31,0x5d,
  0xfb,0x09,0x5d,0x9e,0xd1,0xe5,0x9c,0x2f,0x6b,0x74,0xf9,0xe7,0x75,0x48,0x37,0x35,
  0xa3,0x86,0x9b,0x47,0xdd,0xd3,0xb1,0x71,0xf7,0xe3,0xf4,0x27,0x0a,0x2b,0xd4,0x4a,
  0x93,0x1e,0xfc,0x25,0x5a,0xb3,0x7b,0x04,0x82,0x7b,0xab,0x66,0xbc,0xc0,0xd1,0x9e,
  0xd7,0xf2,0xd7,0x65,0x13,0xb1,0xe9,0xfc,0x35,0xff,0x7d,0xd9,0x84,0x9f,0xdc,0xa4,
  0x55,0x00,0x8a,0x94,0x31,0x84,0xff,0xb5,0x90,0x54,0x93,0xe9,0x06,0xf4,0x47,0x88,
  0x9c,0xb6,0x30,0x3f,0xbc,0x55,0x7e,0xbf,0x6a,0x68,0xec,0x37,0x8a,0x09,0x8e,0xfc,
  0xdc,0x2f,0x99,0x0f,0x56,0x7b,0x63,0x47,0x2e,0x96,0x16,0x9a,0xea,0x1c,0x2c,0xde,
  0x24,0x34,0xca,0xe6,0x64,0x3f,0x38,0x4a,0xb3,0xef,0x00,0xe6,0x39,0x1f,0x09,0xea,
  0xf5,0x6e,0x50,0xab,0x8f,0x03,0x75,0x49,0x2c,0xc0,0x27,0x59,0xa2,0xe5,0x4e,0x90,
  0xf5,0x74,0xd1,0xfd,0x51,0xb2,0xed,0x27,0xc4,0xe3,0xa6,0x69,0xc0,0xb8,0x88,0xba,
  0x71,0x24,0x79,0x08,0xdb,0xd5,0xf8,0x98,0x61,0x5f,0x84,0xf4,0x4d,0xb6,0xfb,0x8d,
  0xca,0xe2,0x51,0x1c,0x94,0x65,0xe5,0x63,0xc7,0x7c,0xbb,0xa0,0x14,0x12,0x32,0x90,
  0x3b,0xc7,0x84,0xf0,0x01,0x68,0x15,0xcc,0xba,0x92,0x49,0x24,0x0a,0x70,0x6e,0xd3,
  0x9d,0x61,0x75,0x73,0xc8,0xf1,0xd9,0x35,0x3d,0x9b,0x2b,0x6c,0xdc,0x60,0xe7,0x50,
  0x72,0xad,0x48,0xc1,0x6e,0xad,0x4c,0xb4,0x16,0x61,0xb2,0x6a,0x3e,0x5b,0x2b,0x8d,
  0x4a,0x87,0x41,0xab,0xec,0xf8,0x36,0x98,0x6a,0x8e,0x33,0x79,0x86,0x5a,0x4c,0x1f,
  0x4d,0x6c,0x3a,0x62,0x28,0x38,0x35,0x83,0x6c,0x82,0x07,0xe7,0x8a,0xdc,0xc2,0x3d,
  0x91,0xb4,0xaa,0xdd,0x5c,0x07,0xf6,0xb5,0xed,0xf9,0x94,0x00,0x36,0x32,0x7b,0xe7,
  0x28,0x70,0x51,0xeb,0x4f,0x31,0x25,0x8c,0xc6,0xb9,0xc7,0xa6,0xfe,0xbd,0x83,0x9d,
  0x4e,0xc1,0xec,0x06,0x26,0x27,0xb7,0x5a,0x4e,0x4b,0x6a,0x90,0xf8,0xbf,0xff,0x0c,
  0x9b,0xed,0xb4,0xbc,0xf2,0xfb,0xbc,0x5b,0x97,0x77,0x33,0xab,0x7b,0x95,0x47,0x91,
  0xa5,0x52,0xa5,0x91,0xa8,0x72,0x82,0x77,0xf3,0xdd,0x27,0xc6,0xbf,0xfe,0xd3,0x5f,
  0xff,0x9b,0xb8,0xa4,0xc3,0xb7,0x94,0x1b,0x1a,0xd5,0xe5,0x53,0x37,0xe2,0x9a,0x1a,
  0x64,0x9a,0x9c,0x16,0x17,0xc6,0xa4,0xdd,0x2f,0x11,0x02,0x23,0xcd,0xe9,0xc0,0xd8,
  0x5d,0x38,0xbe,0x9b,0xa6,0x0e,0x0e,0x8f,0x9f,0x7d,0xee,0x69,0x62,0x5c,0x03,0xf5,
  0x7a,0x11,0x0b,0x7c,0x31,0xf1,0xf0,0xd8,0xf4,0xc5,0x45,0x8c,0x4b,0xdf,0x64,0xcc,
  0x32,0x35,0x7b,0x06,0x56,0x75,0x5c,0x85,0xb9,0x67,0x3a,0xe4,0xb4,0x54,0xf5,0xb7,
  0xea,0xa5,0xd4,0xe9,0x20,0xd0,0x17,0xec,0xea,0x6a,0x10,0x95,0xdc,0x3a,0x2d,0x62,
  0x3c,0xcd,0x15,0xab,0x3b,0x09,0xf0,0x41,0x48,0xb4,0x5f,0x55,0xe2,0x8b,0x42,0x89,
  0x9e,0xdc,0x13,0x9d,0x8b,0x55,0x09,0x44,0x56,0xf1,0x72,0xb1,0xba,0x17,0x08,0xb5,
  0x71,0x76,0x18,0x91,0xfd,0x60,0xd2,0xaa,0xae,0x02,0xa3,0x8b,0xec,0x04,0x93,0x0b,
  0x1f,0x15,0x32,0xb2,0x0c,0xe4,0x7d,0xa0,0x96,0xc5,0x37,0x87,0xfa,0xcb,0x7f,0xff,
  0x3f,0xff,0xef,0x5f,0xfe,0xa2,0x6a,0xbf,0x00,0xf4,0x97,0xbf,0xfc,0x0b,0xdd,0xf3,
  0xe3,0x43,0x03,0xa4,0x35,0x5f,0x25,0xb4,0x0b,0x52,0xf7,0xd1,0x58,0x6b,0x40,0x75,
  0xac,0x0b,0x40,0x0b,0x48,0x8b,0xfa,0xb9,0x49,0x05,0x62,0x0d,0xc2,0xfe,0x7f,0xfe,
  0x75,0x47,0xd9,0x58,0xca,0x03,0x95,0x09,0x90,0x85,0x40,0x13,0x08,0x5e,0xc4,0xc5,
  0x43,0xaa,0x68,0xe8,0xc3,0x87,0x1f,0x7f,0x6a,0xe0,0x43,0x46,0x3e,0x84,0xba,0x3e,
  0x9d,0x9c,0x4d,0x29,0x86,0x9d,0xb6,0xf0,0x4d,0x59,0xf5,0x9b,0x32,0xbb,0xed,0x16,
  0xff,0x39,0xa8,0xbc,0x6a,0x90,0x74,0x22,0x2a,0x60,0x51,0xad,0x7a,0xc8,0x42,0x41,
  0x4b,0xda,0x4c,0x61,0xcb,0xb4,0x14,0xb6,0x68,0x2b,0x41,0x1e,0x82,0x4c,0xd9,0x94,
  0x41,0xbe,0x64,0xd9,0x13,0xac,0x3b,0x9a,0x3c,0x70,0x94,0x16,0xb4,0xbc,0x13,0xbc,
  0x19,0xca,0x51,0x8e,0xc8,0xfc,0x1b,0x3b,0x97,0x0f,0xad,0xff,0xaa,0x91,0x5a,0xd1,
  0xd4,0xb5,0x47,0xab,0x4b,0xbf,0x0f,0xc5,0x3b,0x5b,0x11,0x8f,0xee,0xfc,0x84,0x3c,
  0xc3,0x58,0x10,0xb9,0x3d,0x8a,0xe0,0x6f,0x69,0x0b,0x43,0x87,0x56,0x60,0x90,0xf4,
  0xac,0xb8,0x20,0x03,0xcc,0x57,0x77,0xc4,0x9d,0x43,0x3a,0x9d,0x97,0xdf,0x15,0x04,
  0x48,0x83,0xa7,0x28,0x7f,0x64,0x1c,0xf7,0x8d,0x7b,0x41,0xbb,0xe0,0x45,0xae,0xc0,
  0xc4,0x6d,0x70,0x70,0xc5,0xdb,0x19,0x33,0x0d,0x4c,0x57,0xd5,0xdf,0x2d,0x90,0xda,
  0x9b,0x66,0x05,0x83,0x98,0xb4,0x91,0xd1,0x4a,0x07,0x42,0x6c,0x8f,0x27,0x67,0xf9,
  0x97,0x6d,0x62,0x66,0x6f,0x33,0x06,0x03,0xe9,0x2f,0xf8,0xb8,0x2d,0xe9,0x2e,0x49,
  0x83,0x9b,0xde,0xc2,0x5c,0xe2,0x92,0x5d,0x9a,0xec,0x01,0x7b,0x33,0xdc,0x9e,0xa4,
  0x2e,0x8a,0xea,0x46,0xde,0x01,0xb6,0x6c,0x90,0x88,0x74,0x95,0x9d,0xcd,0x59,0xa8,
  0xc8,0x8f,0x0d,0x21,0xad,0x7c,0x2a,0xdb,0x60,0x20,0x1e,0x70,0xf9,0xd1,0x25,0x6d,
  0x26,0xc8,0x88,0x0f,0xe1,0x5d,0x45,0xf3,0xe3,0x49,0xbb,0x91,0x26,0xd8,0x77,0x12,
  0xb6,0x50,0xac,0x54,0xa2,0xed,0x2e,0x11,0xfa,0xe5,0x7f,0xfc,0x2f,0x52,0x7a,0xca,
  0x44,0x70,0xbe,0x9a,0x3c,0x15,0x49,0x52,0x4e,0x18,0x2f,0x54,0xc1,0x92,0xe6,0x68,
  0xe0,0x1a,0x85,0xaa,0xd8,0xa3,0xe4,0xbe,0x71,0x59,0xdc,0x38,0x49,0x2f,0x28,0x24,
  0x12,0x29,0xc2,0x94,0x23,0x5a,0xc8,0x58,0x67,0xb7,0xdb,0x87,0x84,0xf1,0xa5,0x9c,
  0xb5,0xe0,0x69,0xbb,0xce,0x3e,0xb7,0x4c,0xaa,0x50,0x05,0xa1,0xb6,0xd4,0x29,0xdd,
  0x46,0x50,0x01,0x6c,0x0c,0xc1,0x57,0x93,0xe2,0x97,0x48,0xfa,0x9b,0xd8,0x2a,0xc9,
  0x9b,0xcf,0x03,0x27,0x57,0x09,0x19,0xbf,0xc6,0x9a,0x38,0x36,0x36,0x72,0x2e,0x47,
  0x93,0x7d,0x6a,0xb9,0xb2,0x59,0xdd,0x64,0x6d,0x59,0x85,0x56,0x8a,0x3b,0x05,0xbe,
  0x40,0x28,0x41,0xc9,0x8b,0x3a,0x91,0xcb,0x43,0xd4,0xed,0x3d,0xce,0x06,0x1e,0x7b,
  0x47,0x47,0x8d,0xbc,0x57,0x3a,0x1b,0x7c,0x8c,0x01,0x34,0x5d,0xb8,0x3f,0x7a,0x3f,
  0x9d,0x4d,0x16,0x31,0x7e,0x41,0x4d,0xb2,0x78,0xbe,0xce,0x0f,0x4c,0x6e,0x6f,0x90,
  0x15,0x49,0x93,0x04,0xe9,0x7f,0x87,0xe6,0x91,0xf2,0x03,0x9e,0x91,0x77,0x64,0xed,
  0xb3,0x74,0x19,0x47,0xe4,0x60,0xb0,0x75,0xbf,0xfc,0xd7,0x7f,0xd4,0x8d,0x1d,0xa3,
  0xa2,0xe2,0x02,0x60,0x0d,0xe3,0x59,0xcd,0x25,0x91,0x11,0xe6,0xee,0xd7,0x48,0x3b,
  0xcd,0x4c,0x89,0xa2,0x66,0xfe,0x6e,0xc8,0x17,0x77,0x5a,0x5a,0x5d,0xdd,0x3d,0x6c,
  0x9f,0xd6,0xbb,0x34,0xc8,0xcd,0xa2,0xd2,0x4a,0xed,0x16,0x0a,0x2e,0xb5,0x91,0xa9,
  0x29,0xb2,0xd8,0xf4,0x91,0x98,0x0a,0x8b,0x9d,0x59,0x32,0xc0,0x27,0x03,0x56,0xc7,
  0xbe,0x64,0x63,0xf7,0xda,0x25,0x13,0x8e,0x1f,0xc1,0xa2,0x64,0xcf,0x8a,0xa3,0xcc,
  0x15,0xd9,0x26,0x99,0xf7,0x3d,0x6c,0x74,0x64,0xf9,0x19,0x60,0xe8,0xb5,0x23,0x86,
  0x2c,0x3c,0x53,0x2e,0xdb,0x88,0xc3,0x02,0x19,0x23,0x34,0x32,0x56,0xef,0x84,0x48,
  0xb5,0x50,0x65,0x78,0x54,0x81,0x56,0x80,0x46,0xd1,0xf8,0x3d,0x60,0xe5,0xf5,0x34,
  0x25,0x88,0x4e,0x8b,0x0b,0x66,0xce,0x03,0xfe,0xd2,0xcb,0x13,0x43,0xab,0xaf,0xe1,
  0xfa,0x1d,0x98,0xa3,0x57,0xdf,0xd1,0x0a,0x5f,0xf5,0xe0,0xdb,0x6f,0xf3,0xa1,0x55,
  0x7e,0x9c,0xbe,0x3d,0x92,0x4b,0x5c,0x9e,0xd0,0xd7,0x57,0x5f,0x8e,0xd9,0x26,0x07,
  0xc3,0x92,0x6c,0x03,0x5a,0xbe,0x00,0x83,0x23,0x2f,0x0a,0xe9,0xa4,0xed,0xf8,0x6f,
  0x9c,0x76,0x2b,0x44,0x35,0x1c,0x9f,0x48,0x73,0xa3,0x25,0x9f,0xd4,0x1e,0xf3,0xd7,
  0xd8,0x15,0xcd,0xa2,0x53,0xda,0xbc,0x6e,0x0a,0x59,0xb6,0x14,0x23,0xb7,0xaf,0x47,
  0xab,0x62,0x77,0xb8,0xca,0xaf,0xa9,0x7d,0x62,0xde,0xa0,0xdb,0xde,0x22,0xce,0x77,
  0xd4,0x39,0x9a,0xdd,0x70,0xde,0xbd,0x8e,0x8d,0x01,0xb9,0xd1,0x9d,0x6d,0x07,0x57,
  0x6f,0x03,0xab,0x14,0x91,0xdc,0x80,0xb8,0xd3,0x37,0xad,0x53,0x9a,0xe7,0xd4,0x2e,
  0x41,0x46,0xda,0x1e,0x33,0xa5,0x15,0xeb,0x5d,0x40,0xa5,0xf7,0xbc,0x51,0xbb,0xbd,
  0x17,0xbc,0x3d,0x48,0x9e,0x87,0x54,0xe7,0x7a,0x2a,0x82,0xf8,0x43,0x19,0x48,0x43,
  0x3b,0x35,0x05,0xe1,0xe3,0xac,0x9e,0xca,0x33,0x4a,0xfa,0xe5,0x4c,0x40,0xcc,0x4f,
  0x9d,0x9f,0xa4,0x1f,0xd7,0x99,0x60,0x5f,0xa1,0xfd,0xa5,0xda,0x74,0x9c,0x18,0x47,
  0xab,0x46,0x36,0x35,0x3e,0x16,0x84,0x6f,0x53,0x61,0x3e,0x10,0xbb,0x39,0xd5,0x07,
  0x8c,0xb3,0x8f,0xd8,0xc9,0xc0,0x99,0xbb,0xa4,0x3b,0x96,0xf4,0x32,0x53,0x4d,0x65,
  0x23,0xea,0xdb,0x1b,0x7b,0x74,0xf6,0x66,0xe7,0xfc,0x60,0xfe,0x27,0x59,0xfe,0xa0,
  0x45,0xc7,0x77,0x5e,0x05,0x6a,0x16,0x0f,0xb7,0xa6,0x11,0x06,0x4f,0x8c,0x63,0xea,
  0x73,0x8c,0xaf,0x2a,0x41,0x77,0xd4,0x35,0x4a,0xc0,0x36,0xb2,0x84,0x63,0x64,0xbc,
  0x7e,0x75,0xf9,0x16,0x22,0xd1,0xd8,0xe4,0xf8,0x48,0xda,0x33,0x92,0xfa,0x4c,0xfe,
  0xf1,0x7f,0xcb,0x93,0x3d,0x30,0x6d,0x04,0x97,0xfa,0x00,0x4f,0x09,0x38,0xbd,0x09,
  0x54,0xcc,0xbd,0x7b,0x72,0xf2,0x18,0xce,0xae,0xd9,0xdd,0x40,0x79,0xd3,0x1e,0x0f,
  0xb3,0x59,0xea,0xb1,0xdc,0xce,0xb9,0x66,0xaf,0x62,0xca,0x1c,0x13,0xd2,0x7c,0x23,
  0x19,0xf0,0xdd,0x77,0xba,0x92,0xa7,0x1a,0x24,0x55,0x5f,0xcb,0xf0,0x28,0xac,0x53,
  0xf7,0x12,0x2c,0xb1,0x5a,0xa3,0x90,0x8a,0x29,0x55,0x17,0x50,0x49,0x83,0x93,0x01,
  0xc8,0xde,0x3c,0x40,0x26,0x3e,0x4f,0x54,0x41,0xa6,0xca,0xa9,0x1b,0xc7,0x1c,0x37,
  0x1e,0xcb,0x57,0x3f,0x72,0xb6,0x46,0x1e,0x49,0xf2,0x98,0x12,0x48,0x79,0x6e,0xdb,
  0x11,0x67,0xde,0x6f,0xc7,0x44,0xf4,0xb2,0xe2,0x9d,0x0c,0x0f,0x26,0x87,0x17,0x32,
  0xd6,0x54,0xfc,0x53,0xd9,0x93,0x43,0x2b,0x94,0xae,0xd2,0x0f,0x83,0x0f,0x1f,0x1e,
  0x7a,0x99,0x9a,0x9e,0xd3,0x17,0xe7,0x04,0x3e,0x5c,0xb7,0xe0,0xc4,0x38,0x17,0x2d,
  0x5c,0x3c,0x33,0x0a,0xf4,0xd8,0x41,0x5b,0x6c,0x39,0x72,0x02,0xb0,0x44,0xd6,0xb4,
  0x04,0x67,0xb4,0xe1,0x1d,0x55,0xe0,0x62,0x52,0x5d,0x21,0x78,0x4c,0xdb,0xb8,0xf8,
  0xb6,0x2d,0x19,0x8e,0x63,0x7c,0x68,0xec,0x06,0x05,0x24,0xf4,0x61,0xd4,0x75,0x44,
  0x59,0xb1,0x10,0x3e,0x86,0x71,0xc7,0xff,0x68,0xe0,0x88,0xa7,0x08,0x73,0x22,0x9b,
  0xbf,0x7f,0x73,0x01,0x3b,0xb9,0x42,0x95,0x06,0x28,0x1e,0xc0,0x29,0xf8,0x12,0xe9,
  0xfa,0xca,0x87,0x5e,0xe3,0x10,0x4f,0x33,0xba,0xf3,0x3e,0x72,0x91,0x97,0xff,0xfa,
  0x4f,0x7f,0xf9,0x67,0x12,0xd4,0xac,0xcf,0x7a,0x85,0x3a,0x80,0x94,0x93,0xc5,0xed,
  0xe5,0xdd,0x9c,0xa5,0x4a,0xdf,0x9d,0x5c,0xdd,0xb7,0xa8,0xc6,0x3a,0xb3,0x9a,0xfb,
  0xec,0xb5,0xaa,0x63,0x2e,0xf1,0x35,0x2e,0xf1,0x14,0xff,0x2e,0xba,0x2a,0xc6,0x26,
  0x6a,0x16,0x39,0x5a,0x4c,0xe3,0x82,0x91,0xe4,0x3c,0x7e,0x0e,0x46,0xd2,0xac,0xaa,
  0x79,0x15,0x13,0x23,0xd3,0x3d,0xa8,0xea,0x2e,0xab,0x86,0x5c,0x92,0xd5,0xb4,0xd8,
  0x2b,0x95,0xfb,0xff,0xb4,0x3e,0xaa,0xc2,0x4f,0x4a,0xbc,0x96,0x79,0xc0,0x45,0x8a,
  0xbb,0x78,0xb0,0x9e,0xdc,0xcf,0x09,0x3b,0xcc,0x07,0xad,0x74,0xb8,0xc4,0x8b,0x35,
  0x17,0xd9,0x29,0xaf,0xfb,0xb1,0xd5,0xd9,0x62,0xcd,0x3a,0x75,0xd6,0x48,0xdf,0x50,
  0xb7,0x83,0x6a,0xda,0x98,0xfe,0xcd,0x29,0x91,0x52,0x04,0xcb,0x3f,0x2a,0x89,0xe0,
  0x6d,0x44,0xf1,0x7d,0x95,0x11,0x35,0x49,0x8b,0xcf,0xc1,0xc3,0x14,0xd7,0x6a,0x26,
  0xad,0xef,0xc7,0xc7,0xfd,0x6a,0x29,0x4b,0xd1,0x73,0x7d,0x2b,0x69,0x9b,0xb6,0x53,
  0xa1,0x15,0xfb,0xee,0x58,0x05,0x54,0x39,0x1d,0xd5,0xd8,0xc9,0xa2,0x5e,0x59,0x39,
  0xc5,0x8b,0x0f,0x9c,0x91,0x27,0x58,0x62,0x14,0x02,0xf9,0xf8,0x6f,0x32,0x59,0x82,
  0x7f,0x48,0xe3,0x17,0x15,0x44,0x0d,0xbb,0xbd,0x80,0xe8,0xbb,0xd3,0x5a,0xc9,0xef,
  0x21,0xcc,0xce,0x23,0xd4,0x9c,0xb2,0x5a,0x1e,0x5f,0x3c,0x3b,0x26,0xb9,0x3e,0x66,
  0x9f,0xfd,0x58,0xe5,0x84,0x84,0xf4,0x36,0x79,0xd0,0x4a,0x7c,0xd3,0x52,0xe0,0x88,
  0x46,0xab,0x44,0x59,0xa1,0xc3,0x1d,0x76,0xe0,0xad,0x59,0x30,0xaa,0x2c,0x22,0xc9,
  0x84,0x10,0xd7,0x55,0x73,0x53,0xd0,0x67,0x60,0xf1,0x0c,0x21,0x98,0xaa,0x16,0x46,
  0xcd,0x31,0x7f,0x27,0x11,0x5f,0x38,0x41,0xd8,0x7a,0xf6,0xe0,0xff,0x03,0xf2,0xc5,
  0xb2,0xe3,0x17,0x82,0x00,0x00,
};


void handleRoot() {
  if (apMode) {
    server.send_P(200, "text/html; charset=utf-8", SETUP_HTML);
    return;
  }
  if (!checkAuth()) return;
  // Authentication and AP-mode checks above remain unchanged. The app asks
  // for exactly gzip; other clients retain the original HTML representation.
  server.sendHeader(F("X-Frame-Options"), F("DENY"));
  server.sendHeader(F("ETag"), F("W/\"esg-4cdf9eaa4f14ada0960c25553d306dc591acb8afea51f3b0d23f711550d4c87b\""));

    server.sendHeader(F("Vary"), F("Accept-Encoding"));

  if (server.header("If-None-Match").equals(F("W/\"esg-4cdf9eaa4f14ada0960c25553d306dc591acb8afea51f3b0d23f711550d4c87b\""))) {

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
  server.send_P(200, "text/html; charset=utf-8", DASHBOARD_HTML);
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
      !server.authenticate(cfg.dashUsername, cfg.dashPassword)) {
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
  json += "\"oledOn\":" + String(oledOn ? "true" : "false") + ",";
  json += "\"displaySkin\":" + String(cfg.displaySkin) + ",";
  json += "\"displaySkinName\":\"" + String(getSkinName(cfg.displaySkin)) + "\",";
  json += "\"displaySkinCount\":" + String(DISPLAY_SKIN_COUNT) + ",";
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

// POST /setskin — changes which idle-screen layout is drawn. Purely
// cosmetic, applied immediately — see the matching handler on the
// Sensor Unit for the full rationale.
void handleSetSkin() {
  if (!checkAuth()) return;
  if (!server.hasArg("value")) { server.send(400, "text/plain", "Missing value"); return; }
  unsigned count=0, val=0;
  for(unsigned i=0;i<server.args();++i) if(server.argName(i)=="value")++count;
  if (count!=1 || !Esg15::unsignedField(server.arg("value").c_str(),DISPLAY_SKIN_COUNT-1,val)) {
    server.send(400, "text/plain", "Out of range"); return;
  }
  const uint8_t prior=cfg.displaySkin;
  cfg.displaySkin = (uint8_t)val;
  if (!saveConfig()) { cfg.displaySkin=prior; server.send(503, "text/plain", "Persistence failed; refresh and check recovery"); return; }
  server.send(200, "text/plain", "OK");
}

// GET /skins — lists every available idle-screen skin (index + name).
void handleSkins() {

  if (!checkAuth()) return;
  String json = "{\"skins\":[";
  for (int i = 0; i < DISPLAY_SKIN_COUNT; i++) {
    if (i > 0) json += ",";
    json += "{\"index\":" + String(i) + ",\"name\":\"" + String(getSkinName(i)) + "\"}";
  }
  json += "],\"current\":" + String(cfg.displaySkin) + "}";
  server.send(200, "application/json", json);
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
void handleIdentify() {
  if (!checkAuth()) return;
  identifyUntilMillis = millis() + 3000;
  if (identifyUntilMillis == 0) identifyUntilMillis = 1;
  server.send(200, "text/plain", "OK");
}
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
  if(line=="ESG_FACTORY_STATUS"){EsgRuntime::printStatus();return;}
  if (line.length() == 0) return;
#if 1 && __has_include("esg_ota_public_key.h")
  if (line=="OTAIDENTITY") { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); return; }
  if (line.startsWith("OTAARM:")) { Serial.println(EsgMaintenance::authorize(line,FIRMWARE_VERSION,esgMaintenanceSafe())?"OTA_ARMED":"OTA_REJECTED"); return; }
  if (line=="OTAREBOOT") { if (esgMaintenanceSafe() && EsgMaintenance::staged) ESP.restart(); else Serial.println("OTA_REBOOT_REJECTED"); return; }
#endif

  // Physical USB provisioning only. Never print the entered secret.
  if (line.startsWith("SETLOGIN:")) {
    String value = line.substring(9);
    int split = value.indexOf(',');
    String user = split > 0 ? value.substring(0, split) : String();
    String pass = split > 0 ? value.substring(split + 1) : String();
    if (user.length() == 0 || user.indexOf(':') >= 0 || pass.length() < 12 ||
        user.length() >= sizeof(cfg.dashUsername) || pass.length() >= sizeof(cfg.dashPassword)) {
      Serial.println("[AUTH] Invalid login. Use SETLOGIN:user,password (12+ password characters)"); return;
    }
    user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
    pass.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
    Serial.println(saveConfig() ? "[AUTH] Login saved" : "[AUTH] Persistence failed; review before use");
    return;
  }
  if (line == "RESETLOGIN") {
#if 1 && 1
    strncpy(cfg.dashUsername, "admin", sizeof(cfg.dashUsername)-1);
    EsgIdentity::sign("esg-admin-v1").substring(0,20).toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
    Serial.println(saveConfig() ? "[AUTH] Private factory login restored" : "[AUTH] Persistence failed");
#else
    Serial.println("[AUTH] Private identity required");
#endif
    return;
  }
  if (line == "APMODE") {
    Serial.println("[MAIN] Manual command — switching to setup (Access Point) mode now.");
    forceApMode();
    return;
  }

  if (line.startsWith("SETWIFI:")) {
    String value = line.substring(8);
    int split = value.indexOf(',');
    if (split <= 0) { Serial.println("[WIFI] Use SETWIFI:ssid,password"); return; }
    String ssid = value.substring(0, split);
    String pass = value.substring(split + 1);
    if (ssid.length() >= sizeof(cfg.wifiSSID) || pass.length() >= sizeof(cfg.wifiPassword)) {
      Serial.println("[WIFI] Invalid credential length"); return;
    }
    ssid.toCharArray(cfg.wifiSSID, sizeof(cfg.wifiSSID));
    pass.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
    if (!saveConfig()) { Serial.println("[WIFI] Persistence failed; USB retry required"); return; }
    Serial.println("[WIFI] Saved; restarting");
    delay(300);
    ESP.restart();
    return;
  }
  Serial.println("[MAIN] Unknown command. Use: SETLOGIN | SETWIFI | RESETLOGIN | APMODE");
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
  Serial.println(EsgOled::privateBuild() ? "[SETUP] Private TLS build; OLED pairing code active (10 min, 5 attempts)" : "[SETUP] Public build: private sketch required for pairing");
  if (oledAvailable) EsgOled::setup(oled, "BUZZER UNIT", setupSsid.c_str());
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
#define BOOTCYCLE_EEPROM_ADDR 750
#define BOOTCYCLE_EEPROM_SIZE BUZZ_EEPROM_SIZE
#define BOOTCYCLE_MAGIC 0xB5
#define BOOTCYCLE_TRIGGER_COUNT 3
#define BOOTCYCLE_STABLE_MS 10000UL

struct BootCycleData {
  uint8_t magic;
  uint8_t count;
};
static Esg18::AtomicRecord<BootCycleData,0x455319BCUL> bootRecord("/esg-boot19.bin","/esg-boot19.tmp");

bool forceApModeRequested = false;
unsigned long bootMillisMark = 0;
bool bootCycleCounterCleared = false;

void checkRapidBootCycle() {
  static_assert(BOOTCYCLE_EEPROM_ADDR + sizeof(BootCycleData) <= BOOTCYCLE_EEPROM_SIZE, "Boot counter out of range");
  BootCycleData data;
  const auto state=bootRecord.read(data);
  if(state==Esg18::ReadResult::Missing)EEPROM.get(BOOTCYCLE_EEPROM_ADDR,data);
  else if(state!=Esg18::ReadResult::Valid){bootCycleCounterCleared=true;Serial.println(F("[BOOTCYCLE] Counter inaccessible; use physical setup command"));return;}
  if (data.magic != BOOTCYCLE_MAGIC) {
    data.magic = BOOTCYCLE_MAGIC;
    data.count = 0;
  }
  data.count++;
  Serial.print("[BOOTCYCLE] Rapid-restart count: ");
  Serial.println(data.count);

  if (data.count >= BOOTCYCLE_TRIGGER_COUNT) {
    forceApModeRequested = true;
    data.count = 0;
    Serial.println("[BOOTCYCLE] 3 rapid power-cycles detected — will force setup (Access Point) mode.");
  }

  if(!bootRecord.commit(data)){forceApModeRequested=false;bootCycleCounterCleared=true;Serial.println(F("[BOOTCYCLE] Atomic count commit failed"));return;}
  bootMillisMark = millis();
}

void clearBootCycleCounterIfStable() {
  if (bootCycleCounterCleared) return;
  if (millis() - bootMillisMark < BOOTCYCLE_STABLE_MS) return;
  BootCycleData data;
  data.magic = BOOTCYCLE_MAGIC;
  data.count = 0;
  bootCycleCounterCleared=true;
  if(!bootRecord.commit(data)){Serial.println(F("[BOOTCYCLE] Counter clear failed"));return;}
  Serial.println("[BOOTCYCLE] Stable for 10s — rapid-restart counter reset to 0.");
}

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
    Esg12Buzzer::stop();oledAvailable=beginOled();if(oledAvailable){oled.clearDisplay();oled.setTextSize(1);oled.setTextColor(SSD1306_WHITE);oled.setCursor(0,0);oled.println(F("PROVISION REQUIRED"));oled.println(F("Factory USB only"));oled.display();}return;
  }
  Serial.printf("[ESG-BUILD] %s buzzer CPU=%u MHz\n", ESG_BUILD_ID, ESP.getCpuFreqMHz());
  EEPROM.begin(BUZZ_EEPROM_SIZE);
  loadConfig();
  if(configRecoveryRequired) {
    oledAvailable=beginOled();
    if(oledAvailable) { oled.clearDisplay(); oled.setTextSize(1); oled.setTextColor(SSD1306_WHITE); oled.setCursor(0,0); oled.println(F("CONFIG INVALID")); oled.println(F("USB RECOVERY")); oled.display(); }
    Serial.println(F("[RECOVERY] Buzzer output disabled; USB backup/restore required")); return;
  }
  checkRapidBootCycle();

  oledAvailable = beginOled();
  if (oledAvailable) {
    EsgOled::welcome(oled, "BUZZER UNIT");
    EsgOled::network(oled, "BUZZER UNIT", false, "");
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
    server.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
    server.getServer().setCache(&esgLanTlsSessions);
    server.getServer().setBufferSizes(4421,1109);
    server.begin();esg13DirectReady=true;
    Serial.println(F("[DIRECT BENCH] Private peer HTTPS AP ready; Internet/setup/OTA unavailable"));
    return;
  }
  if (forceApModeRequested) {
    forceApMode();
  } else {
    connectWifi();
  }
  if (!apMode) logWifiEvent(); // initial connect counts as an event too

  bootIpShownAt = millis();

#if 1
#if 1
  // Fresh or physically requested AP provisioning. No factory login and no HTTP fallback.
  server.on("/pair/enroll", HTTP_POST, []() { if(!esg14AdminAllowed())return;
    if (!(apMode)) { server.send(403, "text/plain", "Setup AP required"); return; }
    // The one-time code is checked only inside the private HTTPS server.
    if (server.args() != 1 || !server.hasArg("code") || !EsgSetupCode::verify(server.arg("code"))) {
      server.send(403, "text/plain", "Code rejected or expired"); return;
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
    if (committed || !(apMode)) { server.send(403, "text/plain", "Setup AP required"); return; }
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
    if (!EsgIdentity::equalMac(server.arg("mac"), EsgIdentity::sign(message))) { server.send(403, "text/plain", "Physical proof required"); return; }
    ssid.toCharArray(cfg.wifiSSID, sizeof(cfg.wifiSSID));
    wifiPass.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
    user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
    login.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
    name.toCharArray(cfg.name, sizeof(cfg.name));
    if (!saveConfig()) { server.send(503, "text/plain", "Setup persistence failed"); return; }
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
  server.on("/setskin", HTTP_POST, [](){if(!esg14AdminAllowed())return; handleSetSkin();});
  server.on("/skins", HTTP_GET, [](){if(!esg14AdminAllowed())return; handleSkins();});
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
  server.on("/update", HTTP_ANY, []() { if(!esg14AdminAllowed())return; server.send(503, "text/plain", "Legacy OTA disabled"); });
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::registerRoute(server, [](){ return esgMaintenanceSafe(); }, [](){
    return (server.method()==HTTP_GET || Esg06::mutationAllowed(server,server.client().localIP().toString())) &&
      strlen(cfg.dashUsername) && strlen(cfg.dashPassword) && server.authenticate(cfg.dashUsername,cfg.dashPassword);
  });
#endif
#if 1
  server.getServer().setRSACert(EsgRuntime::certificate(), EsgRuntime::privateKey());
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

  updateDisplay();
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
      if(command=="ESG_FACTORY_STATUS")EsgRuntime::printStatus();
      else if(command=="RECOVERY_STATUS") Serial.println(F("CONFIG_INVALID BUZZER_DISABLED NO_WRITES"));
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
    clearBootCycleCounterIfStable();
    if(esg13DirectReady && WiFi.getMode()==WIFI_AP && static_cast<uint32_t>(WiFi.softAPIP())!=0) server.handleClient();
    updateBuzzer(); checkButton(); checkEstopAutoResume(); checkSerialCommands();
    const uint8_t expired=esgNotifyQueue.expire(millis());
    if(expired)esgNotifyExpired=UINT32_MAX-esgNotifyExpired<expired?UINT32_MAX:esgNotifyExpired+expired;
    static uint32_t directDisplayAt=0;
    if(oledAvailable && millis()-directDisplayAt>=250UL){
      directDisplayAt=millis();oled.clearDisplay();oled.setTextSize(1);oled.setTextColor(SSD1306_WHITE);oled.setCursor(0,0);
      oled.println(F("DIRECT BENCH"));oled.println(esg13DirectReady?F("Private AP ready"):F("AP FAILED"));
      oled.println(cfg.buzzerPaused||buzzerEStopActive?F("Silenced"):buzzActive?F("Alarm commanded"):F("Idle"));
      oled.println(F("No Internet / OTA"));oled.display();
    }
    yield();return;
  }
  retryWifiIfNeeded();             // Keeps trying the saved network forever if disconnected — never auto-AP
  clearBootCycleCounterIfStable(); // Clears the rapid-power-cycle counter once we've been up 10s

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

  static unsigned long lastOledRetry = 0;
  if (!oledAvailable && millis() - lastOledRetry >= 10000UL) {
    lastOledRetry = millis();
    oledAvailable = beginOledWithAttempts(1);
    if (oledAvailable && !oledOn && !apMode) oled.ssd1306_command(SSD1306_DISPLAYOFF);
  }
  static unsigned long lastDisplayUpdate = 0;
  // Preserve fast alert and identify animation; reduce routine idle I2C transfers.
  unsigned long refreshInterval = buzzActive ? 70 :
      (identifyUntilMillis != 0 || dispState == DISP_BOOT_IP ? 90 : (apMode ? 250 : 180));
  if (millis() - lastDisplayUpdate > refreshInterval) {
    lastDisplayUpdate = millis();
    updateDisplay();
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
