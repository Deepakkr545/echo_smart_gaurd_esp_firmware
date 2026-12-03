#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
namespace Esg09 {
inline bool version(const char *s, uint32_t (&out)[3]) {
  if (!s) return false;
  for (unsigned p=0;p<3;p++) {
    if (*s<'0' || *s>'9') return false;
    if (*s=='0' && s[1]>='0' && s[1]<='9') return false;
    unsigned digits=0; uint32_t n=0;
    while (*s>='0' && *s<='9') { if (++digits>6) return false; n=n*10+(*s++-'0'); }
    out[p]=n;
    if (p<2) { if (*s!='.') return false; ++s; } else if (*s) return false;
  }
  return true;
}
inline bool newer(const char *candidate,const char *current) {
  uint32_t a[3]={},b[3]={}; if (!version(candidate,a)||!version(current,b)) return false;
  for (unsigned i=0;i<3;i++) if (a[i]!=b[i]) return a[i]>b[i];
  return false;
}
// Marker starts with '[' which cannot occur elsewhere in a valid marker.
// Only bytes in the RSA-signed payload, never the detached signature, are scanned.
class MarkerScan {
  char marker[64]={}; size_t length=0,matched=0,limit=0,seen=0; unsigned matches=0;
public:
  bool begin(const char *expected,size_t rawSize) {
    length=strlen(expected); matched=seen=matches=0; limit=rawSize;
    if (!length || length>=sizeof(marker) || rawSize<length || expected[0]!='[' || strchr(expected+1,'[')) { length=0; return false; }
    memcpy(marker,expected,length+1); return true;
  }
  void feed(const uint8_t *data,size_t size) {
    if (!length) return;
    for (size_t i=0;i<size && seen<limit;i++,seen++) {
      char c=static_cast<char>(data[i]);
      if (c==marker[matched]) { if (++matched==length) { if (matches<2) ++matches; matched=0; } }
      else matched=c==marker[0]?1:0;
    }
  }
  bool valid() const { return length && seen==limit && matches==1; }
};
inline bool rsa2048Trailer(const uint8_t *tail) { return tail[0]==0 && tail[1]==1 && tail[2]==0 && tail[3]==0; }
}
