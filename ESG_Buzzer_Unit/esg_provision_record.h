#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
namespace EsgProvisionRecord {
constexpr size_t MaxBytes=6144, MaxPeers=5, Header=46;
struct Slice { const uint8_t *data=nullptr; size_t size=0; };
struct Peer { Slice key,publicKey; };
struct View { Slice identity,cert,privateKey; uint8_t count=0; Peer peers[MaxPeers]; };
inline uint32_t u32(const uint8_t*p){return uint32_t(p[0])|(uint32_t(p[1])<<8)|(uint32_t(p[2])<<16)|(uint32_t(p[3])<<24);}
inline uint16_t u16(const uint8_t*p){return uint16_t(p[0])|(uint16_t(p[1])<<8);}
inline uint32_t crc(const uint8_t*p,size_t n){uint32_t c=0xffffffffUL;while(n--){c^=*p++;for(unsigned i=0;i<8;++i)c=(c>>1)^(0xedb88320UL&(0U-(c&1U)));}return c^0xffffffffUL;}
inline bool nonzero(const uint8_t*p,size_t n){uint8_t v=0;while(n--)v|=*p++;return v!=0;}
inline bool parse(const uint8_t*p,size_t n,uint8_t role,uint32_t chip,View& out){
  if(!p||n<Header+4||n>MaxBytes||memcmp(p,"ESP2",4)||p[4]!=role||(role!=1&&role!=2)||p[5]>MaxPeers||u32(p+6)!=chip||!nonzero(p+10,32)||crc(p,n-4)!=u32(p+n-4))return false;
  View v;v.identity.data=p+10;v.identity.size=32;v.count=p[5];size_t pos=Header,end=n-4;
  auto take=[&](size_t len,Slice &s){if(pos>end||len>end-pos)return false;s.data=p+pos;s.size=len;pos+=len;return true;};
  const size_t cert=u16(p+42),key=u16(p+44);
  if(cert<128||cert>1536||key<128||key>2048||!take(cert,v.cert)||!take(key,v.privateKey))return false;
  for(size_t i=0;i<v.count;++i){
    if(!take(32,v.peers[i].key)||!nonzero(v.peers[i].key.data,32)||!memcmp(v.identity.data,v.peers[i].key.data,32)||end-pos<2)return false;
    for(size_t j=0;j<i;++j)if(!memcmp(v.peers[j].key.data,v.peers[i].key.data,32))return false;
    const size_t len=u16(p+pos);pos+=2;
    if((role==1&&(len<128||len>512))||(role==2&&len!=0)||!take(len,v.peers[i].publicKey))return false;
  }
  if(pos!=end)return false;
  out=v;return true;
}
}
