#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
// First claim on the temporary setup AP. No physical proof is possible
// without a label, button or display. The app must pin the first TLS certificate.
namespace EsgSetupCode {
struct State { uint32_t started=0; uint32_t client=0; bool open=false; };
inline State &state(){static State value;return value;}
inline void begin(){State &s=state();s.started=millis();s.client=0;s.open=true;}
inline bool withinWindow(){return state().open && uint32_t(millis()-state().started)<600000UL;}
inline bool claim(IPAddress ip){State &s=state();const uint32_t c=static_cast<uint32_t>(ip);if(!withinWindow()||!c||(s.client&&s.client!=c))return false;s.client=c;return true;}
inline bool claimActive(IPAddress ip){return withinWindow()&&state().client&&state().client==static_cast<uint32_t>(ip);}
}
