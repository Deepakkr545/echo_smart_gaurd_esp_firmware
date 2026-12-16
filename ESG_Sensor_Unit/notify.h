#ifndef NOTIFY_H
#define NOTIFY_H
#include <Arduino.h>
#include "state.h"

namespace Notify {
  void begin(Settings *settings, DeviceState *device);

  // Call every loop() — internally rate-limited (polls Telegram every
  // few seconds). Responds to the /status command with a full report.
  void checkIncomingCommands();
  void servicePending(bool priorityOnly = false);
  void expirePending();
  uint8_t pendingCount();

  String currentTimeString();
  String timeStringPlusSeconds(long secs);
  void sendTextMessage(const String &text, bool ignorePause = false, bool isSecurityAlert = false);
  void sendIntruderAlert(uint32_t triggerCount);

  // Test Mode — when active, every outgoing message is prefixed so a
  // walk-test intrusion looks nothing like a real one, without muting
  // Telegram entirely (muting would defeat the point of a walk-test:
  // confirming the full sensor -> buzzer -> Telegram chain works).
  void setTestMode(bool active);
  bool isTestMode();

  bool isConfigured();
  uint32_t getTotalSent();
  unsigned long getLastAlertMillis();     // 0 if none this session
  uint32_t getLastAlertEpoch();           // real NTP timestamp, 0 if unknown
}
#endif
