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
  client.setTrustAnchors(&trust); client.setBufferSizes(512,512); client.setTimeout(2200);
  if (!client.connect("api.telegram.org",443)) { client.stop(); return false; }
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
        if(body.indexOf("\"ok\":true")>=0) { client.stop(); return status; }
        if(body.length()>=256) { client.stop(); return false; }
      }
    }
    yield();
  }
  client.stop(); return false;
}
struct Job { String text; bool priority=false; uint8_t next=0; };
class Queue {
  Job jobs[3]; uint8_t used=0; String token, chats[3];
  void pop() { if(!used)return; for(uint8_t i=1;i<used;++i) jobs[i-1]=jobs[i]; jobs[--used]=Job(); }
public:
  void clear() { while(used)pop(); token=""; for(auto &c:chats)c=""; }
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
    jobs[used].text=text; jobs[used].priority=priority; jobs[used].next=0; ++used; return true;
  }
  bool pending() const { return used!=0; }
  // 0=no attempt, 1=confirmed success, -1=failure/uncertain. Never replay.
  int tick(const char*t,const char*a,const char*b,const char*c) {
    if(!sync(t,a,b,c)||!used||WiFi.status()!=WL_CONNECTED)return 0;
    while(jobs[0].next<3 && !chats[jobs[0].next].length())++jobs[0].next;
    if(jobs[0].next==3){pop();return 0;}
    const bool ok=sendOne(token,chats[jobs[0].next++],jobs[0].text);
    if(jobs[0].next==3)pop(); return ok?1:-1;
  }
};
}
