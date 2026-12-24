#pragma once
#include <Arduino.h>

// Everything the Sensor remembers. The order and size of these fields are the
// stored format, so units already in use keep their settings. Put new fields
// in SettingsExtra; never move, resize or remove an existing one.
struct SettingsExtra {
  uint8_t version;          // 1 once this area has been initialized
  char    wifiSSID[33];     // full 32-byte Wi-Fi name
  uint8_t configured;       // setup was completed once
  uint8_t telegramCommands; // this Sensor answers /status for its bot
  uint8_t detectMode;       // EsgEcho::Mode: 0 wall (also every unit set up before), 1 open area, 2 mixed
  uint8_t reserved[183];
};

struct Settings {
  char     magic[4];
  uint8_t  version;
  char     legacyWifiSSID[32];    // first 31 bytes, read by firmware before 1.4
  char     wifiPassword[64];

  float    triggerDistanceCm;
  float    wallDistanceCm;
  uint32_t lastCalibrationEpoch;

  bool     alarmEnabled;          // Telegram alerts on; does not affect the siren
  uint16_t alarmDurationSec;
  bool     reservedAutoArm;
  bool     nightMode;
  int8_t   reservedTimezone;
  uint32_t bootCount;
  bool     armed;
  bool     reservedOled;

  char     telegramBotToken[48];
  char     telegramChatId[16];

  bool     buzzerMasterEnabled;
  uint16_t longTermBuzzerDurationSec;
  uint16_t sustainedThresholdSec;

  char     reservedBuzzerIp[16];
  char     deviceName[32];
  char     deviceId[24];
  char     dashboardUsername[20];
  char     dashboardPassword[24];

  SettingsExtra extra;            // replaced an unused 220-byte list

  uint8_t  shortTermBuzzerPattern; // 1 continuous, 2 slow, 3 fast, 4 double beep
  uint8_t  longTermBuzzerPattern;
  char     buzzerIps[5][16];       // labels of linked Buzzers to alert

  uint32_t sessionStartEpoch;
  uint32_t lastAliveEpoch;
  uint32_t historyStart[5];
  uint32_t historyEnd[5];
  uint8_t  historyCount;
  uint8_t  reservedSkin;

  char     currentMode[16];        // off, home, red_alert or test
  bool     notifyOtherEnabled;
  uint8_t  nightStartHour;
  uint8_t  nightEndHour;
  char     telegramChatId2[16];
  char     telegramChatId3[16];
  uint16_t exitDelaySec;
  uint16_t entryDelaySec;
  uint8_t  sensitivityProfile;     // 0 pet friendly, 1 normal, 2 high

  uint16_t checksum;
};

namespace Storage {
  void loadInto(Settings &settings);
  bool save(Settings &settings);

  // The stored settings are unreadable. The unit runs on defaults and is not
  // protecting. Nothing is overwritten until it is set up again.
  bool needsRecovery();
  // Stores the new settings in place of the unreadable ones.
  bool saveRecovered(Settings &settings);

  // The last save failed. service() keeps trying, so a short problem clears itself.
  bool persistenceBlocked();
  void service(Settings &settings);
}
