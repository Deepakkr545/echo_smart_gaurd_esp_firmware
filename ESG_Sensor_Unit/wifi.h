#pragma once
#include <Arduino.h>
#include <IPAddress.h>
#include "storage.h"

// Wi-Fi for the Sensor. It keeps trying the saved network for as long as it
// takes. When the router is down it joins a linked Buzzer's private network.
// The setup hotspot runs alone only while no Wi-Fi is saved; on a working unit
// it opens for a few minutes beside the normal connection.
namespace WiFiManager {
  enum Mode { MODE_CONNECTING, MODE_STATION, MODE_ACCESS_POINT };

  void begin(Settings &settings);
  void retry(Settings &settings, bool idle, bool deliveryPending);

  // Opens pairing for a few minutes without stopping protection.
  void openRecovery();
  bool recoveryOpen();

  // No Wi-Fi is saved; only the setup hotspot runs.
  bool inSetupMode();
  bool pairingOpen();

  bool markWifiPending(const char *previousSsid, const char *previousPassword);
  bool selectDirectPeer(const String &label);
  bool onDirectLinkTo(const String &label); // without changing the link
  void notePeerRouter(bool back);           // what the Buzzer on the private link says

  bool isConnected();
  Mode getMode();
  String getIPAddress();
  int getRSSI();
}
