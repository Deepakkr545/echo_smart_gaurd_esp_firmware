#pragma once
#define ESG13_DIRECT_BENCH 0
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <bearssl/bearssl.h>
#include <string.h>
#include "esg_network_policy.h"
// A physically selected, isolated bench profile. Never use the setup AP password.
namespace Esg13Direct {
inline bool enabled() {return ESG13_DIRECT_BENCH != 0;}
inline String derive(const uint8_t *secret,const char *domain,size_t count) {
  if (!secret || count>64 || count%2) return String();
  uint8_t nonzero=0; for(size_t i=0;i<32;++i) nonzero|=secret[i];
  if (!nonzero) return String();
  br_hmac_key_context key; br_hmac_context ctx; uint8_t digest[32];
  br_hmac_key_init(&key,&br_sha256_vtable,secret,32);
  br_hmac_init(&ctx,&key,sizeof(digest)); br_hmac_update(&ctx,domain,strlen(domain)); br_hmac_out(&ctx,digest);
  String out; if(!out.reserve(count))return String(); const char hex[]="0123456789abcdef";
  for(size_t i=0;i<count/2;++i){out+=hex[digest[i]>>4];out+=hex[digest[i]&15];}
  return out;
}
inline String ssid(const uint8_t *key) {
  const String suffix=derive(key,"ESG13/direct/ssid/v1",20);
  return suffix.length()==20?String("ESG-Peer-")+suffix:String();
}
inline String passphrase(const uint8_t *key){return derive(key,"ESG13/direct/wpa2/v1",48);}
inline bool linked(const uint8_t *key) {
  if(!key || WiFi.status()!=WL_CONNECTED)return false;
  static const uint8_t *cachedKey=nullptr;static String expected;
  if(cachedKey!=key || expected.length()!=29){expected=ssid(key);cachedKey=key;}
  return expected.length()==29 && WiFi.SSID()==expected &&
    static_cast<uint32_t>(WiFi.localIP())!=0 && static_cast<uint32_t>(WiFi.gatewayIP())!=0 &&
    static_cast<uint32_t>(WiFi.gatewayIP())!=static_cast<uint32_t>(WiFi.localIP());
}
inline bool station(const uint8_t *key) {
  const String name=ssid(key),password=passphrase(key);
  if(name.length()!=29 || password.length()!=48)return false;
  WiFi.persistent(false); WiFi.mode(WIFI_STA);
  if(!WiFi.config(IPAddress(0,0,0,0),IPAddress(0,0,0,0),IPAddress(0,0,0,0)))return false;
  WiFi.setSleepMode(WIFI_NONE_SLEEP); WiFi.setAutoReconnect(true);
  WiFi.begin(name.c_str(),password.c_str(),6); return true;
}
inline bool accessPoint(const uint8_t *key) {
  const String name=ssid(key),password=passphrase(key);
  if(name.length()!=29 || password.length()!=48)return false;
  WiFi.persistent(false); WiFi.mode(WIFI_AP);
  return WiFi.softAP(name.c_str(),password.c_str(),6,false,1);
}
}
