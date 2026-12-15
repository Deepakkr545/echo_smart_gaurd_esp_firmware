#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>
namespace EsgDelivery {
// A bounded, explicitly framed response. EOF alone cannot prove delivery.
// TLS remains synchronous; this parser makes no real-time claim.
enum class Outcome : uint8_t { NotSent, Uncertain, Confirmed };
inline bool retryBeforeSend(Outcome outcome, uint8_t failures) {
  return outcome == Outcome::NotSent && failures < 3;
}
inline bool digit(char c) { return c >= '0' && c <= '9'; }
inline const char* whitespace(const char* p, const char* e) {
  while (p<e && (*p==' ' || *p=='\t' || *p=='\r' || *p=='\n')) ++p;
  return p;
}
inline bool quoted(const char*& p, const char* e) {
  if(p==e || *p++!='"') return false;
  while(p<e) {
    unsigned char c=*p++; if(c=='"') return true; if(c<32) return false;
    if(c=='\\') {
      if(p==e) return false;
      char esc=*p++;
      if(esc=='u') { for(unsigned i=0;i<4;++i) { if(p==e) return false; char h=*p++; if(!digit(h)&&!(h>='a'&&h<='f')&&!(h>='A'&&h<='F')) return false; } }
      else if(!strchr("\"\\/bfnrt",esc) || !esc) return false;
    }
  }
  return false;
}
inline bool jsonValue(const char*& p,const char* e,unsigned depth=0) {
  p=whitespace(p,e); if(p==e || depth>16) return false;
  if(*p=='"') return quoted(p,e);
  if(*p=='{' || *p=='[') {
    bool obj=*p++=='{'; char close=obj?'}':']'; p=whitespace(p,e);
    if(p<e && *p==close) { ++p; return true; }
    while(p<e) {
      if(obj) { if(!quoted(p,e)) return false; p=whitespace(p,e); if(p==e || *p++!=':') return false; }
      if(!jsonValue(p,e,depth+1)) return false;
      p=whitespace(p,e); if(p==e) return false; if(*p==close) { ++p; return true; }
      if(*p++!=',') return false;
      p=whitespace(p,e);
    }
    return false;
  }
  const char* const words[]={"true","false","null"};
  for(const char* word : words) {
    size_t n=strlen(word); if(size_t(e-p)>=n && memcmp(p,word,n)==0) { p+=n; return true; }
  }
  if(*p=='-') ++p;
  if(p==e || !digit(*p)) return false;
  if(*p=='0') ++p; else while(p<e && digit(*p)) ++p;
  if(p<e && *p=='.') { ++p; if(p==e || !digit(*p)) return false; while(p<e && digit(*p)) ++p; }
  if(p<e && (*p=='e'||*p=='E')) { ++p; if(p<e && (*p=='+'||*p=='-')) ++p; if(p==e || !digit(*p)) return false; while(p<e && digit(*p)) ++p; }
  return true;
}
struct Slice { const char* a=nullptr; const char* b=nullptr; };
inline Slice field(Slice obj,const char* key) {
  Slice result; if(!obj.a || *obj.a!='{') return result;
  const char* p=whitespace(obj.a+1,obj.b);
  while(p<obj.b && *p!='}') {
    const char* start=p; if(!quoted(p,obj.b)) return Slice();
    for(const char* q=start+1;q<p-1;++q) if(*q=='\\') return Slice();
    bool match=size_t(p-start)==strlen(key)+2 && !memcmp(start+1,key,strlen(key));
    p=whitespace(p,obj.b); if(p==obj.b || *p++!=':') return Slice();
    start=p=whitespace(p,obj.b); if(!jsonValue(p,obj.b)) return Slice();
    if(match) { if(result.a) return Slice(); result.a=start; result.b=p; }
    p=whitespace(p,obj.b); if(p==obj.b || *p=='}') break;
    if(*p++!=',') return Slice();
    p=whitespace(p,obj.b);
  }
  return result;
}
inline bool confirmedJson(const char* body,size_t size) {
  const char* end=body+size; const char* p=whitespace(body,end); Slice root; root.a=p;
  if(p==end || *p!='{' || !jsonValue(p,end) || whitespace(p,end)!=end) return false;
  root.b=p; Slice ok=field(root,"ok");
  if(!ok.a || ok.b-ok.a!=4 || memcmp(ok.a,"true",4)) return false;
  Slice result=field(root,"result"); Slice id=field(result,"message_id");
  if(!id.a || id.a==id.b) return false;
  for(p=id.a;p<id.b;++p) if(!digit(*p)) return false;
  return true;
}
inline char lower(char c) { return c>='A'&&c<='Z'?char(c+32):c; }
inline bool iequal(const char* a,const char* b) { while(*a&&*b&&lower(*a)==lower(*b)){++a;++b;} return !*a&&!*b; }
class Response {
  enum State { Status, Headers, Fixed, ChunkSize, Chunk, ChunkCR, ChunkLF, Trailers, Done, Bad };
  State state=Status; char line[512]={}; size_t used=0, meta=0, bodyUsed=0, remaining=0;
  bool cr=false, lengthSeen=false, chunked=false, encodingSeen=false; size_t length=0;
  char* body; size_t cap;
  void fail(){state=Bad;}
  bool number(const char* p,unsigned base,size_t& n) {
    if(!*p) return false;
    n=0;
    while(*p) { unsigned d; char c=*p++; if(digit(c)) d=unsigned(c-'0'); else if(base==16&&lower(c)>='a'&&lower(c)<='f')d=unsigned(lower(c)-'a'+10); else return false;
      if(d>=base || d>cap || n>(cap-d)/base) return false;
      n=n*base+d; }
    return true;
  }
  void finishLine() {
    line[used]=0;
    if(state==Status) {
      if(used<12 || (strncmp(line,"HTTP/1.0 ",9)&&strncmp(line,"HTTP/1.1 ",9)) || strncmp(line+9,"200",3) || (used>12&&line[12]!=' ')) { fail(); return; }
      state=Headers;
    } else if(state==Headers) {
      if(!used) {
        if(chunked && lengthSeen) { fail(); return; }
        if(chunked)state=ChunkSize;
        else if(lengthSeen && length) {remaining=length;state=Fixed;}
        else fail();
      } else {
        char* colon=strchr(line,':'); if(!colon || colon==line){fail();return;}
        *colon++=0; while(*colon==' '||*colon=='\t')++colon;
        char* end=colon+strlen(colon); while(end>colon && (end[-1]==' '||end[-1]=='\t'))*--end=0;
        if(iequal(line,"content-length")) { if(lengthSeen||!number(colon,10,length)){fail();return;}lengthSeen=true; }
        else if(iequal(line,"transfer-encoding")) { if(chunked||!iequal(colon,"chunked")){fail();return;}chunked=true; }
        else if(iequal(line,"content-encoding")) { if(encodingSeen||!iequal(colon,"identity")){fail();return;}encodingSeen=true; }
      }
    } else if(state==ChunkSize) {
      if(!number(line,16,remaining)||remaining>cap-bodyUsed){fail();return;}
      state=remaining?Chunk:Trailers;
    } else if(state==Trailers) {
      if(!used) state=Done; else if(!strchr(line,':'))fail();
    }
    used=0;
  }
public:
  Response(char* buffer,size_t capacity):body(buffer),cap(capacity) { if(!buffer||!capacity)fail(); }
  void feed(char c) {
    if(state==Done||state==Bad) return;
    if(state==Fixed||state==Chunk) {
      if(bodyUsed==cap||!remaining){fail();return;} body[bodyUsed++]=c;
      if(!--remaining)state=state==Fixed?Done:ChunkCR;
      return;
    }
    if(state==ChunkCR){state=c=='\r'?ChunkLF:Bad;return;}
    if(state==ChunkLF){state=c=='\n'?ChunkSize:Bad;return;}
    if(++meta>8192){fail();return;}
    if(cr){cr=false;if(c!='\n'){fail();return;}finishLine();return;}
    if(c=='\r'){cr=true;return;}
    if(c=='\n'||((unsigned char)c<32&&c!='\t')||used>=sizeof(line)-1){fail();return;}
    line[used++]=c;
  }
  bool finished() const{return state==Done||state==Bad;}
  bool confirmed() const{return state==Done&&confirmedJson(body,bodyUsed);}
};
}
