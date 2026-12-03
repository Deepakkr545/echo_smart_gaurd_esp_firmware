#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include "telegram_trust_anchor.h"
namespace EsgP01Notify {
inline String encode(const String &raw) {
  String out; const char hex[] = "0123456789ABCDEF";
  for (unsigned i=0; i<raw.length(); ++i) {
    const uint8_t c=static_cast<uint8_t>(raw[i]);
    if ((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~') out+=char(c);
    else { out+='%'; out+=hex[c>>4]; out+=hex[c&15]; }
  }
  return out;
}
// Existing known TLS record profile retained; verify MFLN and heap on hardware.
// A synchronous DNS/TCP/TLS connection is NOT a real-time bound.
inline bool sendOne(const String &token,const String &chat,const String &text) {
  if (WiFi.status()!=WL_CONNECTED || ESP.getFreeHeap()<9000) return false;
  BearSSL::X509List trust(ESG_TELEGRAM_ROOT_CA);
  BearSSL::WiFiClientSecure client;
  if (!client.setSSLVersion(BR_TLS12,BR_TLS12)) return false;
  client.setTrustAnchors(&trust); client.setBufferSizes(512,512); client.setTimeout(2200);
  if (!client.connect("api.telegram.org",443)) { client.stop(); return false; }
  // BearSSL resets its read timeout after the handshake in core 3.1.2.
  client.setTimeout(2200);
  const String path=String("/bot")+token+"/sendMessage?chat_id="+encode(chat)+"&text="+encode(text);
  client.print(String("GET ")+path+" HTTP/1.1\r\nHost: api.telegram.org\r\nConnection: close\r\n\r\n");
  String line, body; bool status=false, headers=true, first=true;
  const unsigned long start=millis();
  while ((client.connected()||client.available()) && millis()-start<2200UL) {
    while (client.available() && millis()-start<2200UL) {
      const int v=client.read(); if(v<0) break; const char c=char(v);
      if(headers) {
        if(c=='\n') {
          if(first) { status=line.startsWith("HTTP/1.1 200 ")||line.startsWith("HTTP/1.0 200 "); first=false; }
          else if(line.length()==0) headers=false;
          line="";
        } else if(c!='\r') { if(line.length()>=512) { client.stop(); return false; } line+=c; }
      } else {
        if(c!=' '&&c!='\t'&&c!='\r'&&c!='\n') body+=c;
        if(body.startsWith("{\"ok\":true,") || body=="{\"ok\":true}") { client.stop(); return status; }
        if(body.length()>=256) { client.stop(); return false; }
      }
    }
    yield();
  }
  client.stop(); return false;
}
struct Job { String text; bool priority=false; uint8_t next=0; uint32_t queuedAt=0; };
class Queue {
  Job jobs[3]; uint8_t used=0; String token, chats[3];
  uint32_t lastAttempt=0; bool attempted=false; bool lastPriority=false;
  void pop() { if(!used)return; for(uint8_t i=1;i<used;++i) jobs[i-1]=jobs[i]; jobs[--used]=Job(); }
public:
  void clear() { while(used)pop(); token=""; for(auto &c:chats)c=""; attempted=false; }
  bool sync(const char*t,const char*a,const char*b,const char*c) {
    if(token==t&&chats[0]==a&&chats[1]==b&&chats[2]==c)return true;
    clear(); token=t; chats[0]=a; chats[1]=b; chats[2]=c; return false;
  }
  bool push(const String &text,bool priority,const char*t,const char*a,const char*b,const char*c) {
    sync(t,a,b,c);
    if(text.length()>1024 || ESP.getFreeHeap()<10000)return false;
    if(used==3) {
      if(!priority)return false;
      int victim=-1; for(uint8_t i=0;i<used;++i)if(!jobs[i].priority){victim=i;break;}
      if(victim<0)return false;
      for(int i=victim+1;i<used;++i)jobs[i-1]=jobs[i]; jobs[--used]=Job();
      Serial.println("[NOTIFY] Lower-priority queued message evicted");
    }
    // Security events precede unsent routine notices. A partly delivered
    // job retains its recipient cursor when moved, so no recipient is replayed.
    uint8_t at=used;
    if(priority) { while(at>0 && !jobs[at-1].priority) { jobs[at]=jobs[at-1]; --at; } }
    jobs[at].text=text; jobs[at].priority=priority; jobs[at].next=0;
    jobs[at].queuedAt=millis(); ++used; return true;
  }
  bool pending() const { return used!=0; }
  bool priorityPending() const { return used!=0 && jobs[0].priority; }
  uint8_t count() const { return used; }
  // Routine jobs expire at five minutes. An urgent event may be retained
  // for ten minutes to survive a maximum-length siren, always labelled late.
  // This is queue retention, not a promise of timely WAN delivery.
  static uint32_t ttl(bool priority) { return priority?600000UL:300000UL; }
  uint8_t expire(uint32_t now) {
    uint8_t expired=0;
    for(uint8_t i=0;i<used;) {
      if(uint32_t(now-jobs[i].queuedAt)<ttl(jobs[i].priority)) { ++i; continue; }
      for(uint8_t j=i+1;j<used;++j) jobs[j-1]=jobs[j];
      jobs[--used]=Job(); ++expired;
    }
    return expired;
  }
  bool deliveredPriority() const { return lastPriority; }
  // 0=no attempt, 1=confirmed success, -1=failure/uncertain. Never replay.
  int tick(const char*t,const char*a,const char*b,const char*c) {
    if(!sync(t,a,b,c)||!used)return 0;
    const uint32_t now=millis();
    // Report expired jobs as failed, even after prolonged WAN loss. Never
    // send a stale notification hours later as if it had just happened.
    if(uint32_t(now-jobs[0].queuedAt)>=ttl(jobs[0].priority)){pop();return -1;}
    if(WiFi.status()!=WL_CONNECTED)return 0;
    if(attempted && uint32_t(now-lastAttempt)<1500UL)return 0;
    while(jobs[0].next<3 && !chats[jobs[0].next].length())++jobs[0].next;
    if(jobs[0].next==3){pop();return 0;}
    attempted=true; lastPriority=jobs[0].priority;
    const uint32_t age=uint32_t(now-jobs[0].queuedAt);
    String message=jobs[0].text;
    if(age>=15000UL) message+=String("\n\nDelayed notification: queued ")+String(age/1000UL)+" seconds ago. Check current state.";
    const bool ok=sendOne(token,chats[jobs[0].next++],message);
    lastAttempt=millis();
    if(jobs[0].next==3)pop(); return ok?1:-1;
  }
};
}
