#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <memory>
#include <new>
#include "esg_storage_policy.h"
namespace Esg06 {
// Backup in an EXISTING LittleFS partition only. Never format or choose raw
// sectors. EEPROM remains the compatibility copy; CRC protects backup payload.
template<class T,uint32_t Magic> class Journal {
  struct Header { uint32_t magic,size,generation,crc; };
  bool unavailable=false;
  bool everMounted=false;
  const char *path(int slot) const {return slot==0?"/esg-p06-a.bin":"/esg-p06-b.bin";}
  bool mount() {
    if(unavailable)return false;
    if(ESP.getFlashChipRealSize()!=ESP.getFlashChipSize() || ESP.getFlashChipSize()<4UL*1024UL*1024UL) {
      unavailable=true; Serial.println(F("[STORAGE] Journal unavailable: flash map not eligible")); return false;
    }
    LittleFSConfig config; config.setAutoFormat(false);
    if(!LittleFS.setConfig(config) || !LittleFS.begin()) {
      unavailable=true; Serial.println(F("[STORAGE] Journal unavailable: existing LittleFS not mountable; not formatted")); return false;
    }
    everMounted=true; return true;
  }
  uint32_t digest(const Header &h,const T &v) const {
    return ::Esg06::journalCrc32(&v,sizeof(v),::Esg06::journalCrc32(&h,offsetof(Header,crc)))^0xffffffffUL;
  }
  bool readSlot(int slot,T &v,Header &h) {
    File f=LittleFS.open(path(slot),"r");
    if(!f || f.size()!=sizeof(h)+sizeof(v))return false;
    if(f.read(reinterpret_cast<uint8_t*>(&h),sizeof(h))!=sizeof(h) || h.magic!=Magic || h.size!=sizeof(T))return false;
    if(f.read(reinterpret_cast<uint8_t*>(&v),sizeof(v))!=sizeof(v))return false;
    return h.crc==digest(h,v);
  }
  int latest(T &v,Header &h) {
    Header a{},b{}; bool va=readSlot(0,v,a);
    std::unique_ptr<T> other(new(std::nothrow) T{});
    if(!other) return -2;
    bool vb=readSlot(1,*other,b);
    if(vb && (!va || newerGeneration(b.generation,a.generation))) {v=*other;h=b;return 1;}
    if(va){h=a;return 0;} return -1;
  }
public:
  bool recover(T &v) {
    if(!mount())return false;
    Header h{}; int slot=latest(v,h); LittleFS.end(); return slot>=0;
  }
  // Require an independently verified backup; never silently permit an unprotected write.
  // Unmountable/blank media requires owner recovery; never auto-format.
  bool preserve(const T &v, bool force=false) {
    if(!mount())return false;
    std::unique_ptr<T> scratch(new(std::nothrow) T{});
    if(!scratch){LittleFS.end();return false;}
    Header h{}; int current=latest(*scratch,h);
    if(current==-2){LittleFS.end();return false;}
    if(!force && current>=0 && memcmp(scratch.get(),&v,sizeof(T))==0){LittleFS.end();return true;}
    const int target=current==0?1:0;
    Header next{Magic,static_cast<uint32_t>(sizeof(T)),current<0?uint32_t(1):uint32_t(h.generation+1),0};
    next.crc=digest(next,v);
    File f=LittleFS.open(path(target),"w");
    bool ok=f && f.write(reinterpret_cast<const uint8_t*>(&next),sizeof(next))==sizeof(next) &&
      f.write(reinterpret_cast<const uint8_t*>(&v),sizeof(v))==sizeof(v);
    if(f){f.flush();f.close();}
    Header verified{};
    ok=ok && readSlot(target,*scratch,verified) && verified.generation==next.generation &&
        memcmp(&v,scratch.get(),sizeof(T))==0;
    LittleFS.end();
    if(!ok)Serial.println(F("[STORAGE] Journal verification failed; EEPROM write blocked"));
    return ok;
  }
  // Legacy migration needs a verified independent copy, never compatibility mode.
  bool preserveVerified(const T &v) { return preserve(v) && everMounted && !unavailable; }
  bool replaceAll(const T &v) { return preserve(v,true) && preserve(v,true); }
};
}
