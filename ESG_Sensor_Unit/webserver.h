#pragma once
#include <Arduino.h>

// The secure local server used by the app, with a small emergency page for a browser.
namespace DashboardServer {
  void begin();
  void handleClient();
  bool clientWaiting(); // a phone has connected and was not served yet
  void printImageIdentity();
}
