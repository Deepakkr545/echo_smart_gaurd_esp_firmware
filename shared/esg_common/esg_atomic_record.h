#pragma once
#include <Arduino.h>
#include <LittleFS.h>
#include <memory>
#include <new>
#include <cstring>
#include "esg_storage_policy.h"
namespace Esg18 {
enum class ReadResult { Valid, Missing, Unavailable, Corrupt };
// One authoritative record; staging is never considered committed.
// A rename on the same LittleFS volume is the only commit point.
// Never format automatically. Legacy EEPROM is migration input only.
template<class T,uint32_t Magic> class AtomicRecord {
  struct Header { uint32_t magic,size,generation,crc; };
  const char *committed;
  const char *stage;
  struct Mount {
    bool ok=false;
    Mount(){
      if(ESP.getFlashChipRealSize()!=ESP.getFlashChipSize() || ESP.getFlashChipSize()<4UL*1024UL*1024UL)return;
      LittleFSConfig cfg;cfg.setAutoFormat(false);
      ok=LittleFS.setConfig(cfg) && LittleFS.begin();
    }
    ~Mount(){if(ok)LittleFS.end();}
  };
  static uint32_t digest(const Header &h,const T &v){
    return Esg06::journalCrc32(&v,sizeof(T),Esg06::journalCrc32(&h,offsetof(Header,crc)))^0xffffffffUL;
  }
  static ReadResult readFile(const char *name,T &v,Header &h){
    if(!LittleFS.exists(name))return ReadResult::Missing;
    File f=LittleFS.open(name,"r");
    if(!f)return ReadResult::Unavailable;
    if(f.size()!=sizeof(h)+sizeof(v) || f.read(reinterpret_cast<uint8_t*>(&h),sizeof(h))!=sizeof(h) ||
       h.magic!=Magic || h.size!=sizeof(T) || f.read(reinterpret_cast<uint8_t*>(&v),sizeof(v))!=sizeof(v) || h.crc!=digest(h,v))return ReadResult::Corrupt;
    return ReadResult::Valid;
  }
public:
  AtomicRecord(const char *name,const char *tmp):committed(name),stage(tmp){}
  ReadResult read(T &v){Mount m;if(!m.ok)return ReadResult::Unavailable;Header h{};return readFile(committed,v,h);}
  bool commit(const T &v){
    Mount m;if(!m.ok)return false;
    std::unique_ptr<T> scratch(new(std::nothrow) T{});if(!scratch)return false;
    Header previous{};const auto status=readFile(committed,*scratch,previous);
    if(status!=ReadResult::Valid && status!=ReadResult::Missing)return false;
    if(status==ReadResult::Valid && memcmp(scratch.get(),&v,sizeof(T))==0)return true;
    Header h{Magic,static_cast<uint32_t>(sizeof(T)),status==ReadResult::Valid?previous.generation+1U:1U,0};h.crc=digest(h,v);
    File f=LittleFS.open(stage,"w");
    if(!f)return false;
    const bool written=f.write(reinterpret_cast<const uint8_t*>(&h),sizeof(h))==sizeof(h) && f.write(reinterpret_cast<const uint8_t*>(&v),sizeof(v))==sizeof(v);
    f.flush();f.close();
    Header checked{};
    if(!written || readFile(stage,*scratch,checked)!=ReadResult::Valid || checked.generation!=h.generation || memcmp(scratch.get(),&v,sizeof(T))!=0)return false;
    // LittleFS atomic replacement; do NOT remove the existing record first.
    return LittleFS.rename(stage,committed);
  }
};
}
