#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiUdp.h>
namespace Esg06 {
inline bool acceptsGzip(String header) {
  if (header.length()>512) return false;
  header.toLowerCase();
  bool accepted=false;
  for (int start=0; start<int(header.length()); ) {
    int end=header.indexOf(',',start); if(end<0)end=header.length();
    String part=header.substring(start,end); part.trim();
    const int semi=part.indexOf(';');
    String token=semi<0?part:part.substring(0,semi); token.trim();
    if (token=="gzip") {
      if(semi<0) accepted=true;
      else {
        String q=part.substring(semi+1); q.trim();
        if(!q.startsWith("q="))return false;
        q=q.substring(2); q.trim();
        if(q.length()==0 || q.length()>5)return false;
        bool positive=false;
        if(q[0]!='0' && q[0]!='1')return false;
        positive=q[0]=='1';
        if(q.length()>1) {
          if(q[1]!='.')return false;
          for(unsigned i=2;i<q.length();++i) {
            if(q[i]<'0'||q[i]>'9'||(q[0]=='1'&&q[i]!='0'))return false;
            positive=positive||q[i]!='0';
          }
        }
        if(!positive)return false;
        accepted=true;
      }
    }
    start=end+1;
  }
  return accepted;
}
// Origin metadata plus non-simple request intent protects ambient Basic Auth.
// Intent is not a secret or substitute for TLS/auth; CORS must remain disabled.
template<class Server> bool browserRequestAllowed(Server &s, const String &localIp) {
  const String site=s.header("Sec-Fetch-Site");
  if(site.length() && site!="same-origin") return false;
  const String origin=s.header("Origin"), ref=s.header("Referer");
  const String expected="https://"+localIp;
  if(origin.length() && origin!=expected && origin!=expected+":443")return false;
  if(ref.length() && !ref.startsWith(expected+"/") && !ref.startsWith(expected+":443/"))return false;
  return true;
}
template<class Server> bool mutationAllowed(Server &s,const String &localIp) {
  return s.header("X-ESG-Intent")=="1" && browserRequestAllowed(s,localIp);
}
// Stream PROGMEM gzip payload in 1 KB records matching BearSSL's TX buffer so
// large dashboards complete in ~22 TLS records instead of hundreds of 64-byte stalls.
template<class Server> bool streamGzipHtml(Server &s, const uint8_t *gz, size_t total) {
  s.setContentLength(total);
  s.sendHeader(F("Cache-Control"), F("no-store"));
  s.sendHeader(F("Content-Encoding"), F("gzip"));
  s.send(200, F("text/html; charset=utf-8"), F(""));
  auto client = s.client();
  client.setNoDelay(true);
  uint8_t buf[1024];
  size_t offset = 0;
  const uint32_t started = millis();
  while (offset < total) {
    if (!client.connected() || uint32_t(millis() - started) > 12000UL) return false;
    size_t n = total - offset;
    if (n > sizeof(buf)) n = sizeof(buf);
    memcpy_P(buf, gz + offset, n);
    size_t written = client.write(buf, n);
    if (written == 0) {
      delay(1);
    } else {
      offset += written;
    }
    yield();
  }
  return true;
}
// Unprivileged state-change LAN wakeup ping (port 42175). Never carries commands
// or credentials; tells open companion apps to trigger an immediate pinned read.
inline void broadcastStateHint(bool ap) {
  static unsigned long lastSent = 0;
  const unsigned long now = millis();
  if (ap || WiFi.status() != WL_CONNECTED || now - lastSent < 150UL ||
      ESP.getFreeHeap() < 9500UL) return;
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask == 0xffffffffUL) return;
  lastSent = now;
  const IPAddress broadcast(addr | ~netmask);
  WiFiUDP udp;
  static const char hint[] = "ESG-STATE-HINT";
  if (udp.beginPacket(broadcast, 42175)) {
    udp.write(reinterpret_cast<const uint8_t*>(hint), sizeof(hint) - 1);
    udp.endPacket();
  }
  udp.stop();
}
}
