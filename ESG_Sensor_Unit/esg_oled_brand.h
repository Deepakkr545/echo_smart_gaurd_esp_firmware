#pragma once
#include <Arduino.h>
#include <Adafruit_SSD1306.h>
#include "esg_setup_code.h"

// Common 128x64 OLED identity and physical onboarding renderer.
namespace EsgOled {
inline bool privateBuild() {
#if __has_include("esg_identity_secret_local.h") && __has_include("esg_tls_secret_local.h")
  return true;
#else
  return false;
#endif
}
inline void center(Adafruit_SSD1306 &d, const char *text, int16_t y, uint8_t size = 1) {
  d.setTextSize(size);
  d.setTextColor(SSD1306_WHITE);
  d.setTextWrap(false);
  int16_t x1, y1; uint16_t w, h;
  d.getTextBounds(text, 0, y, &x1, &y1, &w, &h);
  d.setCursor(w <= 128 ? (128 - w) / 2 : 0, y);
  d.print(text);
  d.setTextWrap(true);
}
inline void frame(Adafruit_SSD1306 &d, const char *role) {
  d.clearDisplay();
  center(d, "ECHO SMART GUARD", 2);
  d.drawFastHLine(6, 13, 116, SSD1306_WHITE);
  center(d, role, 17);
}
inline void welcome(Adafruit_SSD1306 &d, const char *role) {
  d.ssd1306_command(SSD1306_DISPLAYON);
  for (uint8_t i = 0; i <= 10; ++i) {
    frame(d, role);
    center(d, "WELCOME", 30, 2);
    d.drawRoundRect(12, 50, 104, 7, 2, SSD1306_WHITE);
    if (i) d.fillRect(14, 52, i * 10, 3, SSD1306_WHITE);
    d.display();
    delay(75);
  }
  delay(150);
}
inline void network(Adafruit_SSD1306 &d, const char *role, bool connected, const char *ip) {
  frame(d, role);
  center(d, connected ? "WI-FI CONNECTED" : "CONNECTING WI-FI", 32);
  center(d, connected ? ip : "Please wait...", 45);
  center(d, "OLED v2", 56);
  d.display();
}
inline void setup(Adafruit_SSD1306 &d, const char *role, const char *ssid) {
  d.ssd1306_command(SSD1306_DISPLAYON);
  frame(d, role);
  if (!privateBuild()) {
    center(d, "PRIVATE BUILD NEEDED", 33);
    center(d, "Use private sketch", 52);
  } else if (EsgSetupCode::display()[0]) {
    center(d, EsgSetupCode::display(), 28, 2);
    center(d, "ESG app > Add Device", 47);
    center(d, ssid, 56);
  } else if (EsgSetupCode::redeemed()) {
    center(d, "CODE ACCEPTED", 33);
    center(d, "Finish setup in app", 52);
  } else {
    center(d, "CODE EXPIRED/LOCKED", 33);
    center(d, "Restart for new code", 52);
  }
  d.display();
}
}
