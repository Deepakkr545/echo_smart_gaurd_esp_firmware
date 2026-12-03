#pragma once
#include <Arduino.h>
namespace Esg06 {
inline bool readSerialLine(String &out) {
  static String buffer;
  static bool discard=false;
  static uint32_t lastByte=0;
  if (buffer.length() && uint32_t(millis()-lastByte)>2000UL) { buffer=""; discard=true; }
  for (uint8_t budget=0; budget<64 && Serial.available(); ++budget) {
    const int c=Serial.read(); if (c<0) break; lastByte=millis();
    if (c=='\n') {
      if (discard) { buffer=""; discard=false; return false; }
      out=buffer; buffer=""; out.trim(); return out.length()!=0;
    }
    if (discard) continue;
    if (buffer.length()>=2048 || !buffer.concat(char(c))) { buffer=""; discard=true; }
  }
  return false;
}
inline bool migrationCommand(const String &command,uint8_t &version,String &tag) {
  const String prefix="RECOVERY_MIGRATE_V";
  if(!command.startsWith(prefix)) return false;
  const int sep=command.indexOf(':',prefix.length());
  if(sep<0 || sep>int(prefix.length()+2) || sep==int(prefix.length())) return false;
  const String number=command.substring(prefix.length(),sep);
  for(unsigned i=0;i<number.length();++i) if(number[i]<'0' || number[i]>'9') return false;
  if(number[0]=='0') return false;
  version=static_cast<uint8_t>(number.toInt()); tag=command.substring(sep+1);
  return tag.length()==4;
}
}
