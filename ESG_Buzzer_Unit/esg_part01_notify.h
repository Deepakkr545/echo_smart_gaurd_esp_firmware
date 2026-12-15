#pragma once
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <WiFiClientSecure.h>
#include "telegram_trust_anchor.h"
#include "esg_telegram_delivery.h"
#include <memory>
#include <new>
namespace EsgP01Notify {
inline String encode(const String &raw) {
  String out; out.reserve(raw.length() * 2); const char hex[] = "0123456789ABCDEF";
  for (unsigned i=0; i<raw.length(); ++i) {
    const uint8_t c=static_cast<uint8_t>(raw[i]);
    if ((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'||c=='~') out+=char(c);
    else { out+='%'; out+=hex[c>>4]; out+=hex[c&15]; }
  }
  return out;
}
// Existing known TLS record profile retained; verify MFLN and heap on hardware.
// A synchronous DNS/TCP/TLS connection is NOT a real-time bound.
inline EsgDelivery::Outcome sendOne(const String &token,const String &chat,const String &text) {
  using EsgDelivery::Outcome;
  if (WiFi.status()!=WL_CONNECTED || ESP.getFreeHeap()<9000 || ESP.getMaxFreeBlockSize()<4096) return Outcome::NotSent;
  BearSSL::X509List trust(ESG_TELEGRAM_ROOT_CA);
  BearSSL::WiFiClientSecure client;
  if (!client.setSSLVersion(BR_TLS12,BR_TLS12)) return Outcome::NotSent;
  client.setTrustAnchors(&trust); client.setBufferSizes(512,512); client.setTimeout(2200);
  if (!client.connect("api.telegram.org",443)) { client.stop(); return Outcome::NotSent; }
  // BearSSL resets its read timeout after the handshake in core 3.1.2.
  client.setTimeout(2200);
  const String path=String("/bot")+token+"/sendMessage?chat_id="+encode(chat)+"&text="+encode(text);
  // Allocate and validate the bounded response buffer before sending any bytes.
  // A complete Content-Length/chunked response is required; do not replay ambiguous sends.
  constexpr size_t cap=1536;
  if(ESP.getFreeHeap()<cap+1800) { client.stop(); return Outcome::NotSent; }
  std::unique_ptr<char[]> buffer(new(std::nothrow) char[cap]);
  std::unique_ptr<EsgDelivery::Response> response(buffer ? new(std::nothrow) EsgDelivery::Response(buffer.get(),cap) : nullptr);
  if(!response || !path.length()) { client.stop(); return Outcome::NotSent; }
  String request;
  if(!request.reserve(path.length()+112) || !request.concat("GET ") || !request.concat(path) ||
     !request.concat(" HTTP/1.1\r\nHost: api.telegram.org\r\nAccept-Encoding: identity\r\nConnection: close\r\n\r\n")) {
    client.stop(); return Outcome::NotSent;
  }
  const unsigned long start=millis();
  if(client.print(request)!=request.length()) { client.stop(); return Outcome::Uncertain; }
  while (!response->finished() && (client.connected()||client.available()) && millis()-start<2200UL) {
    while (!response->finished() && client.available() && millis()-start<2200UL) {
      const int v=client.read(); if(v<0) break; response->feed(char(v));
    }
    yield();
  }
  const bool ok=response->confirmed();
  client.stop(); return ok?Outcome::Confirmed:Outcome::Uncertain;
}
struct Job { String text; bool priority=false; uint8_t next=0, preSendFailures=0; uint32_t queuedAt=0; };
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
    if(text.length()>1536 || ESP.getFreeHeap()<10000)return false;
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
    jobs[at].text=text; jobs[at].priority=priority; jobs[at].next=0; jobs[at].preSendFailures=0;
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
  // 0=no final outcome, 1=confirmed success, -1=failure/uncertain. Retry only definitely unsent attempts.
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
    const auto outcome=sendOne(token,chats[jobs[0].next],message);
    lastAttempt=millis();
    if(outcome==EsgDelivery::Outcome::NotSent && EsgDelivery::retryBeforeSend(outcome,++jobs[0].preSendFailures)) return 0;
    jobs[0].preSendFailures=0;
    ++jobs[0].next;
    if(jobs[0].next==3)pop();
    return outcome==EsgDelivery::Outcome::Confirmed?1:-1;
  }
};
}
