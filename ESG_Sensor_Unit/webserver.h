#pragma once
#include <Arduino.h>

// The secure local server used by the app, with a small emergency page for a browser.
namespace DashboardServer {
  void begin();
  void handleClient();
  void printImageIdentity();
}
