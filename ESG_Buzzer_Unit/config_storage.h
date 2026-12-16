#pragma once
#include <Arduino.h>
#include "esg_version.h"

#define ESG_BUILD_ID "ESG-RUNTIME-BUZZER"

// Everything the Buzzer remembers. The order and size of these fields are the
// stored format, so units already in use keep their settings. Put new fields
// in ConfigExtra; never move, resize or remove an existing one.
struct ConfigExtra {
  uint8_t version;       // 1 once this area has been initialized
  char    wifiSSID[33];  // full 32-byte Wi-Fi name
  uint8_t claimed;       // an owner has completed setup
  uint8_t reserved[265];
};
struct BuzzerConfig {
  char magic[4];
  char name[24];
  char id[24];
  char legacyWifiSSID[32]; // first 31 bytes, read by firmware before 1.4
  char wifiPassword[64];
  char dashUsername[20];
  char dashPassword[24];
  ConfigExtra extra;       // replaced an unused 300-byte list
  bool buzzerPaused;
  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];
  uint32_t historyEnd[5];
  uint8_t historyCount;
  uint32_t reservedWifiLog[5];
  uint8_t reservedWifiCount;
  uint8_t reservedSkin;
  char telegramBotToken[48];
  char telegramChatId[16];
  bool telegramEnabled;
  char currentMode[16];
  char telegramChatId2[16];
  char telegramChatId3[16];
  uint16_t checksum;
};

extern BuzzerConfig cfg;

void loadConfig();
bool saveConfig();
// The stored settings are unreadable; the siren stays off until the owner sets
// the Buzzer up again. Nothing is overwritten before that.
bool configNeedsRecovery();
bool saveRecoveredConfig();
// The last save failed. serviceConfig() keeps trying.
bool configSaveFailed();
void serviceConfig();
