#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
namespace Esg06 {
struct JsonSlice {const char *a=nullptr,*b=nullptr;};
inline const char *ws(const char *p,const char *end){while(p<end&&(*p==' '||*p=='\r'||*p=='\n'||*p=='\t'))++p;return p;}
inline bool strEnd(const char *&p,const char *end){
  if(p==end||*p++!='"')return false;
  while(p<end){unsigned char c=*p++;if(c=='"')return true;if(c<32)return false;if(c=='\\'){if(p==end)return false;char e=*p++;if(e=='u'){for(int i=0;i<4;++i){if(p==end)return false;char h=*p++;if(!((h>='0'&&h<='9')||(h>='a'&&h<='f')||(h>='A'&&h<='F')))return false;}}else if(!strchr("\"\\/bfnrt",e))return false;}}
  return false;
}
inline bool skip(const char *&p,const char *end,unsigned depth=0){
  p=ws(p,end);if(p==end||depth>16)return false;
  if(*p=='"')return strEnd(p,end);
  if(*p=='{'||*p=='['){bool obj=*p++=='{';char close=obj?'}':']';p=ws(p,end);if(p<end&&*p==close){++p;return true;}
    while(p<end){if(obj){if(!strEnd(p,end))return false;p=ws(p,end);if(p==end||*p++!=':')return false;}
      if(!skip(p,end,depth+1))return false;
      p=ws(p,end);if(p==end)return false;if(*p==close){++p;return true;}if(*p++!=',')return false;p=ws(p,end);}
    return false;
  }
  const char *start=p;while(p<end&&!strchr(" \r\n\t,]}",*p))++p;return p>start;
}
inline bool literal(JsonSlice s,const char *v){return s.a&&size_t(s.b-s.a)==strlen(v)&&memcmp(s.a,v,strlen(v))==0;}
inline JsonSlice field(JsonSlice obj,const char *key){
  if(!obj.a||*obj.a!='{')return JsonSlice();
  const char *p=ws(obj.a+1,obj.b);JsonSlice result;
  while(p<obj.b&&*p!='}'){
    const char *a=p;if(!strEnd(p,obj.b))return JsonSlice();
    bool match=size_t(p-a)==strlen(key)+2&&memcmp(a+1,key,strlen(key))==0;
    p=ws(p,obj.b);if(p==obj.b||*p++!=':')return JsonSlice();p=ws(p,obj.b);a=p;
    if(!skip(p,obj.b))return JsonSlice();
    if(match){if(result.a)return JsonSlice();result.a=a;result.b=p;}
    p=ws(p,obj.b);if(p==obj.b||*p=='}')break;if(*p++!=',')return JsonSlice();p=ws(p,obj.b);
  }
  return result;
}
inline bool updateNumber(JsonSlice s,int32_t &n){
  if(!s.a||s.a==s.b)return false;
  uint32_t v=0;
  for(const char *p=s.a;p<s.b;++p){if(*p<'0'||*p>'9'||v>(2147483647UL-uint32_t(*p-'0'))/10UL)return false;v=v*10+uint32_t(*p-'0');}
  if(v==0||v==2147483647UL)return false;
  n=static_cast<int32_t>(v);return true;
}
inline bool configuredChat(JsonSlice s,const char *id){
  if(!s.a||!id||!*id||!literal(s,id))return false;
  const char *p=s.a;if(*p=='-')++p;if(p==s.b)return false;while(p<s.b){if(*p<'0'||*p>'9')return false;++p;}return true;
}
// Callback is invoked only for a fresh message, configured chat, exact command.
template<class Callback> bool authorizedUpdates(const char *data,size_t length,int32_t &last,const char *one,const char *two,const char *three,Callback callback){
  const char *end=data+length,*p=ws(data,end),*start=p;
  if(!skip(p,end)||ws(p,end)!=end)return false;
  JsonSlice root;root.a=start;root.b=p;if(!literal(field(root,"ok"),"true"))return false;
  JsonSlice array=field(root,"result");if(!array.a||*array.a!='[')return false;
  p=ws(array.a+1,array.b);
  while(p<array.b&&*p!=']'){
    JsonSlice entry;entry.a=p;if(!skip(p,array.b))return false;entry.b=p;
    int32_t id=0;
    if(updateNumber(field(entry,"update_id"),id)&&id>last){
      last=id;JsonSlice message=field(entry,"message"),chat=field(message,"chat"),chatId=field(chat,"id");
      if((configuredChat(chatId,one)||configuredChat(chatId,two)||configuredChat(chatId,three))&&literal(field(message,"text"),"\"/status\""))callback();
    }
    p=ws(p,array.b);if(p==array.b||*p==']')break;if(*p++!=',')return false;p=ws(p,array.b);
  }
  return true;
}
}
