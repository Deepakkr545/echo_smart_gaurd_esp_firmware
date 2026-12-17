#pragma once
#include <Arduino.h>
#include "storage.h"

// Delivers alarm commands to the linked Buzzers and keeps track of their
// state. The Sensor has no siren of its own.
//
// One message is delivered at a time. STOP and panic go first, a real alarm
// replaces a test, and an alarm raised while STOP is on its way follows it.
// Every alarm has its own event ID, so repeating it after a lost reply is safe.
namespace Alarm {
  enum class BuzzerState : uint8_t { Unknown, Online, Paused, Stopped, Offline };

  void update(const Settings &settings, bool automaticAllowed); // every loop()

  // Confirmed intrusion. detectMs: time from the first ping inside the zone.
  void trigger(const Settings &settings, uint16_t detectMs);
  void triggerSustained(const Settings &settings); // the object stays in the zone
  bool triggerManualPanic(const Settings &settings); // false if there is no Buzzer to reach
  void testBuzzer(const Settings &settings);
  void stop(const Settings &settings);             // silence now

  bool isActive();         // an alarm period is running
  bool deliveryPending();  // a command still waits for a Buzzer
  bool deliveryComplete(); // every Buzzer confirmed the last command
  int deliveryTargets();
  int deliveryAcknowledged();
  const char *eventKind();

  // How long the last alarm took, in milliseconds; -1 = not known. The
  // Buzzer switches the sound on before it confirms, so detect + confirm is the
  // longest it can have taken from the first ping to the sound.
  struct Timing { int32_t detectMs = -1, sendMs = -1, confirmMs = -1; uint8_t attempts = 0; };
  const Timing &timing();
  bool reportableActive();      // a real alarm, not a test
  uint32_t reportedAlarmCount();
  uint32_t getTriggerCount();
  unsigned long getLastTriggerMillis();

  // Regular check of one Buzzer at a time.
  void checkHeartbeat(const Settings &settings);
  void announceNow(); // checks every Buzzer soon, for example after arming
  BuzzerState buzzerState(int slot);
  const __FlashStringHelper *buzzerStateName(int slot);
  bool isBuzzerReachable();
  bool isBuzzerSlotReachable(int slot);
  uint32_t getBuzzerConnectedSince(int slot);

  // Packet: the encrypted UDP link. Https: a Buzzer up to firmware 1.4.0.
  enum class Link : uint8_t { Unknown, Packet, Https };
  Link linkOf(const String &label);

  // Linked Buzzers are stored by label; the app works with their LAN address.
  String peerLabelForAddress(const String &value);
  String peerDisplayAddress(const String &value);
}
