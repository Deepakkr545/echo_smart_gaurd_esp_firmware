#pragma once
#include "esg_part13_direct.h"
#include "esg_network_policy.h"
namespace Esg14 {
// This candidate is a single-pair engineering trial, not a certified production mode.
inline bool &active(){static bool value=false;return value;}
inline bool &probing(){static bool value=false;return value;}
inline bool eligible(const uint8_t *key){static const uint8_t *last=nullptr;static bool valid=false;if(last!=key){last=key;valid=key && Esg13Direct::ssid(key).length()==29;}return valid;}
inline bool directStation(const uint8_t *key){
  const String name=Esg13Direct::ssid(key),pw=Esg13Direct::passphrase(key);
  if(name.length()!=29 || pw.length()!=48)return false;
  WiFi.persistent(false);WiFi.setAutoReconnect(false);WiFi.mode(WIFI_STA);
  if(!WiFi.config(IPAddress(0,0,0,0),IPAddress(0,0,0,0),IPAddress(0,0,0,0)))return false;
  WiFi.setSleepMode(WIFI_NONE_SLEEP);WiFi.begin(name.c_str(),pw.c_str()); // scan all 2.4 GHz channels
  return true;
}
inline bool startAP(const uint8_t *key){
  const String name=Esg13Direct::ssid(key),pw=Esg13Direct::passphrase(key);
  if(name.length()!=29 || pw.length()!=48)return false;
  WiFi.persistent(false);WiFi.setAutoReconnect(false);
  if(!WiFi.mode(WIFI_AP_STA))return false;
  const IPAddress ip(172,31,253,1),mask(255,255,255,0);
  if(!WiFi.softAPConfig(ip,ip,mask)) {WiFi.softAPdisconnect(true);return false;}
  if(!WiFi.softAP(name.c_str(),pw.c_str(),6,false,1)){WiFi.softAPdisconnect(true);return false;}
  return true;
}
inline bool stationRequest(IPAddress local){
  return Esg14Policy::stationRequest(active(),WiFi.status()==WL_CONNECTED && static_cast<uint32_t>(WiFi.localIP())!=0,local==WiFi.localIP(),local==WiFi.softAPIP());
}
}
