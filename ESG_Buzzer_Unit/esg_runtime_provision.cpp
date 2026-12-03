#include "esg_runtime_provision.h"
#include "esg_provision_record.h"
#include "esg_part06_serial.h"
#include <ESP8266WiFi.h>
#include <LittleFS.h>
#include <EEPROM.h>
#include <memory>
#include <new>
namespace EsgRuntime {
// Role is public build metadata only, not a device identity.
static constexpr uint8_t Role=2;
static const char *RoleName="buzzer";
static const char *Record="/esg-prov20.bin", *Stage="/esg-prov20.tmp";
uint8_t identityKey[32]={};
static Peer peers[5]={};
static size_t count=0;
static BearSSL::X509List *cert=nullptr;
static BearSSL::PrivateKey *key=nullptr;
static const char *state="UNMOUNTED";
static File staged;
static size_t expected=0,written=0;
static uint32_t lastByte=0;
static char fingerprint[65]={};
size_t peerCount(){return count;}
const Peer *peer(size_t i){return i<count?&peers[i]:nullptr;}
const Peer *peerByLabel(const String &label){for(size_t i=0;i<count;++i)if(label==peers[i].label)return &peers[i];return nullptr;}
BearSSL::X509List *certificate(){return cert;}
BearSSL::PrivateKey *privateKey(){return key;}
bool ready(){return cert&&key;}
static bool flashMap(){return ESP.getFlashChipRealSize()==ESP.getFlashChipSize()&&ESP.getFlashChipSize()>=4UL*1024UL*1024UL;}
static bool mount(){if(!flashMap())return false;LittleFSConfig cfg;cfg.setAutoFormat(false);return LittleFS.setConfig(cfg)&&LittleFS.begin();}
static bool load(const char *path,bool activate){
  File f=LittleFS.open(path,"r");if(!f)return false;
  const size_t n=f.size();if(n>EsgProvisionRecord::MaxBytes||n<EsgProvisionRecord::Header+4)return false;
  std::unique_ptr<uint8_t[]> buf(new(std::nothrow) uint8_t[n]);
  if(!buf||f.read(buf.get(),n)!=n)return false;f.close();
  EsgProvisionRecord::View v;
  if(!EsgProvisionRecord::parse(buf.get(),n,Role,ESP.getChipId(),v))return false;
  std::unique_ptr<BearSSL::X509List> c(new(std::nothrow) BearSSL::X509List());
  std::unique_ptr<BearSSL::PrivateKey> k(new(std::nothrow) BearSSL::PrivateKey());
  if(!c||!k||!c->append(v.cert.data,v.cert.size)||c->getCount()!=1||!k->parse(v.privateKey.data,v.privateKey.size)||!k->isRSA())return false;
  const auto *anchor=c->getTrustAnchors();
  if(!anchor||anchor->pkey.key_type!=BR_KEYTYPE_RSA||anchor->pkey.key.rsa.nlen!=256||anchor->pkey.key.rsa.elen!=3||memcmp(anchor->pkey.key.rsa.e,"\x01\x00\x01",3)||!k->getRSA()||k->getRSA()->n_bitlen!=2048)return false;
  // Recompute the public modulus from the private CRT parameters; wrong key cannot start TLS.
  uint8_t modulus[256];
  if(br_rsa_i15_compute_modulus(modulus,k->getRSA())!=sizeof(modulus)||memcmp(modulus,anchor->pkey.key.rsa.n,sizeof(modulus)))return false;
  std::unique_ptr<BearSSL::PublicKey> publicKeys[5];
  if(Role==1){for(size_t i=0;i<v.count;++i){
    publicKeys[i].reset(new(std::nothrow) BearSSL::PublicKey());
    if(!publicKeys[i]||!publicKeys[i]->parse(v.peers[i].publicKey.data,v.peers[i].publicKey.size)||!publicKeys[i]->isRSA()||publicKeys[i]->getRSA()->nlen!=256)return false;
  }}
  if(activate){
    if(ready())return false;
    cert=c.release();key=k.release();count=v.count;memcpy(identityKey,v.identity.data,32);
    for(size_t i=0;i<count;++i){snprintf(peers[i].label,sizeof(peers[i].label),"192.0.2.%u",unsigned(i+1));memcpy(peers[i].key,v.peers[i].key.data,32);peers[i].tlsKey=publicKeys[i].release();}
    br_sha256_context ctx;uint8_t hash[32];br_sha256_init(&ctx);br_sha256_update(&ctx,v.cert.data,v.cert.size);br_sha256_out(&ctx,hash);
    const char hex[]="0123456789abcdef";for(size_t i=0;i<32;++i){fingerprint[2*i]=hex[hash[i]>>4];fingerprint[2*i+1]=hex[hash[i]&15];}
    fingerprint[64]=0;
  }
  return true;
}
void printStatus(){Serial.printf("ESG_FACTORY_STATUS %s %06lx %s %s\n",RoleName,(unsigned long)ESP.getChipId(),state,ready()?fingerprint:"-");}
bool begin(){
  WiFi.persistent(false);WiFi.mode(WIFI_OFF);
  if(!mount()){state="UNMOUNTED";printStatus();return false;}
  if(!LittleFS.exists(Record))state="MISSING";
  else state=load(Record,true)?"READY":"INVALID";
  LittleFS.end();printStatus();return ready();
}
static void abandon(){if(staged)staged.close();if(expected){LittleFS.remove(Stage);LittleFS.end();}expected=written=0;}
static int digit(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
static bool blankEeprom(){EEPROM.begin(4096);bool blank=true;for(size_t i=0;i<4096;++i)if(EEPROM.read(i)!=0xff){blank=false;break;}EEPROM.end();return blank;}
void service(){
  if(ready())return;
  if(expected&&uint32_t(millis()-lastByte)>60000UL)abandon();
  String cmd;if(!Esg06::readSerialLine(cmd)){delay(5);return;}
  if(cmd=="ESG_FACTORY_STATUS"){printStatus();return;}
  if(cmd=="ESG_FACTORY_REBOOT"){abandon();ESP.restart();return;}
  char chip[7];snprintf(chip,sizeof(chip),"%06lx",(unsigned long)ESP.getChipId());
  // Deliberate physical UART factory action only; never format mounted or nonblank EEPROM media.
  if(cmd==String("ESG_FACTORY_FORMAT ")+RoleName+" "+chip+" ERASE_FRESH_FS"){
    if(expected||strcmp(state,"UNMOUNTED")||!flashMap()||!blankEeprom()){Serial.println(F("ESG_FACTORY_REJECT FORMAT"));return;}
    if(mount()){LittleFS.end();Serial.println(F("ESG_FACTORY_REJECT MOUNTABLE"));return;}
    if(!LittleFS.format()||!mount()){Serial.println(F("ESG_FACTORY_REJECT FORMAT_FAILED"));return;}
    LittleFS.end();state="MISSING";Serial.println(F("ESG_FACTORY_OK FORMAT"));return;
  }
  if(cmd.startsWith("ESG_FACTORY_BEGIN ")){
    if(expected||strcmp(state,"MISSING")){Serial.println(F("ESG_FACTORY_REJECT STATE"));return;}
    String num=cmd.substring(18);if(!num.length()||num.length()>4){Serial.println(F("ESG_FACTORY_REJECT SIZE"));return;}
    for(size_t i=0;i<num.length();++i)if(num[i]<'0'||num[i]>'9'){Serial.println(F("ESG_FACTORY_REJECT SIZE"));return;}
    const size_t n=num.toInt();if(n<EsgProvisionRecord::Header+4||n>EsgProvisionRecord::MaxBytes||!mount()){Serial.println(F("ESG_FACTORY_REJECT BEGIN"));return;}
    if(LittleFS.exists(Record)){LittleFS.end();state="INVALID";Serial.println(F("ESG_FACTORY_REJECT EXISTS"));return;}
    staged=LittleFS.open(Stage,"w");if(!staged){LittleFS.end();Serial.println(F("ESG_FACTORY_REJECT WRITE"));return;}
    expected=n;written=0;lastByte=millis();Serial.println(F("ESG_FACTORY_OK BEGIN"));return;
  }
  if(cmd.startsWith("ESG_FACTORY_DATA ")&&expected){
    const size_t len=cmd.length()-17;uint8_t bytes[96];
    if(!len||len%2||len>sizeof(bytes)*2||written+len/2>expected){abandon();Serial.println(F("ESG_FACTORY_REJECT DATA"));return;}
    for(size_t i=0;i<len/2;++i){int a=digit(cmd[17+2*i]),b=digit(cmd[18+2*i]);if(a<0||b<0){abandon();Serial.println(F("ESG_FACTORY_REJECT HEX"));return;}bytes[i]=uint8_t((a<<4)|b);}
    if(staged.write(bytes,len/2)!=len/2){abandon();Serial.println(F("ESG_FACTORY_REJECT WRITE"));return;}
    written+=len/2;lastByte=millis();Serial.println(F("ESG_FACTORY_OK DATA"));return;
  }
  if(cmd=="ESG_FACTORY_COMMIT"&&expected){
    staged.flush();staged.close();
    const bool ok=written==expected&&!LittleFS.exists(Record)&&load(Stage,false)&&LittleFS.rename(Stage,Record);
    if(!ok){abandon();Serial.println(F("ESG_FACTORY_REJECT COMMIT"));return;}
    expected=written=0;LittleFS.end();Serial.println(F("ESG_FACTORY_OK COMMIT"));Serial.flush();delay(100);ESP.restart();return;
  }
  Serial.println(F("ESG_FACTORY_REJECT COMMAND"));
}
}
