#pragma once
#include <Arduino.h>
#include <stdint.h>

#define BUZZ_EEPROM_SIZE 1024
#define BUZZ_CONFIG_REGION 700
#define BUZZ_MAGIC "EBF1"
#define ESG_BUILD_ID "ESG-RUNTIME-BUZZER"
#define FIRMWARE_VERSION "1.3.1"
#define MAX_MANUAL_SENSORS 5
#define BUZZ_NTP_GMT_OFFSET_SEC 19800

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
  char telegramChatId2[16];
  char telegramChatId3[16];
  uint16_t checksum;
};

extern BuzzerConfig cfg;
extern bool configRecoveryRequired;
extern bool configWritesBlocked;

bool saveConfig();
void setFactoryConfig();
bool migratePhysicalBuzzer(uint8_t version, const char *tag);
void loadConfig();
