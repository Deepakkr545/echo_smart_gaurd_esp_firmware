#pragma once
#include "alarm.h"
#include "alarm_policy.h"
#include "calibration.h"
#include "config.h"
#include "family_access.h"
#include "live_config_guard.h"
#include "notify.h"
#include "state.h"
#include "web_security.h"
#include "wifi.h"
#include <ESP8266WebServerSecure.h>
#include <initializer_list>

// Shared by the web_*.cpp files only.
namespace Web {
extern BearSSL::ESP8266WebServerSecure server;

bool ownerAllowed();  // owner login; answers the request itself when refused
bool memberAllowed(); // owner, or a family phone on the home network
bool isOwner();

void reply(int code, const __FlashStringHelper *text);
inline void ok() { reply(200, F("OK")); }

// Every listed argument may appear once; the first `required` must be present.
bool onlyArgs(std::initializer_list<const char *> names, size_t required);
bool numberArg(const char *name, unsigned minimum, unsigned maximum, unsigned &value);
// Reads text that must be between minimum and capacity-1 bytes long.
bool textArg(const char *name, size_t minimum, size_t capacity, String &value);

// Changes settings and stores them, or restores the old values and answers 503.
template<class Edit> bool saveSettings(Edit edit) {
  Esg17::LiveConfigGuard<Settings> guard(settings);
  if (!guard.ready()) { reply(503, F("Not enough memory; nothing changed")); return false; }
  edit();
  if (!Storage::save(settings)) { reply(503, F("Could not save; nothing changed")); return false; }
  guard.commit();
  return true;
}

bool handleStatus();
bool handleControl(const String &path);  // false = not one of its routes
bool handleSettings(const String &path);
void saveShutdownTime();
} // namespace Web
