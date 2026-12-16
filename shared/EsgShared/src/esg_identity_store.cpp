#include "esg_identity_store.h"
#include "esg_identity_record.h"
#include <flash_hal.h>
#include <ESP8266WiFi.h>
#include <LittleFS.h>

#include <memory>
#include <new>
#include <StackThunk.h>
// Pure BearSSL operations must not consume the 4 KiB Arduino continuation stack.
// The ESP8266 core supplies a temporary heap-backed crypto stack. No I/O,
// yield, nested thunk or SDK callback is permitted inside these operations.
extern "C" __attribute__((used,noinline)) size_t esg_identity_crypto_dispatch(size_t (*fn)(void *), void *arg) {
  return fn(arg);
}
make_stack_thunk(esg_identity_crypto_dispatch);
extern "C" size_t thunk_esg_identity_crypto_dispatch(size_t (*fn)(void *), void *arg);

template<class Fn> static size_t esgIdentityOnCryptoStack(Fn fn) {
  if (stack_thunk_get_refcnt()==0 && ESP.getMaxFreeBlockSize()<6400U) return 0;
  stack_thunk_add_ref();
  const size_t result=thunk_esg_identity_crypto_dispatch(+[](void *p)->size_t {
    return (*static_cast<Fn *>(p))();
  }, &fn);
  stack_thunk_del_ref();
  return result;
}

namespace EsgRuntime {
static uint8_t role=0;
const char *roleName(){return role==RoleSensor?"sensor":role==RoleBuzzer?"buzzer":"unknown";}
static const char *Record="/esg-prov20.bin", *Stage="/esg-prov20.tmp";
uint8_t identityKey[32]={};
static Peer peers[5]={};
static size_t count=0;
static BearSSL::X509List *cert=nullptr;
static BearSSL::PrivateKey *key=nullptr;
static const char *state="UNMOUNTED";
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
  if(!EsgProvisionRecord::parse(buf.get(),n,role,ESP.getChipId(),v))return false;
  std::unique_ptr<BearSSL::X509List> c(new(std::nothrow) BearSSL::X509List());
  std::unique_ptr<BearSSL::PrivateKey> k(new(std::nothrow) BearSSL::PrivateKey());
  if(!c||!k||!c->append(v.cert.data,v.cert.size)||c->getCount()!=1||!k->parse(v.privateKey.data,v.privateKey.size))return false;
  const auto *anchor=c->getTrustAnchors();
  if(!anchor)return false;
  if(k->isRSA()){
    if(anchor->pkey.key_type!=BR_KEYTYPE_RSA||anchor->pkey.key.rsa.nlen!=256||anchor->pkey.key.rsa.elen!=3||memcmp(anchor->pkey.key.rsa.e,"\x01\x00\x01",3)||!k->getRSA()||k->getRSA()->n_bitlen!=2048)return false;
    uint8_t modulus[256];if(esgIdentityOnCryptoStack([&]()->size_t{return br_rsa_i15_compute_modulus(modulus,k->getRSA());})!=sizeof(modulus)||memcmp(modulus,anchor->pkey.key.rsa.n,sizeof(modulus)))return false;
  } else if(k->isEC()){
    const auto *sk=k->getEC();uint8_t pub[65];const auto *ec=br_ec_get_default();
    if(!sk||!ec||sk->curve!=BR_EC_secp256r1||anchor->pkey.key_type!=BR_KEYTYPE_EC||anchor->pkey.key.ec.curve!=BR_EC_secp256r1||anchor->pkey.key.ec.qlen!=sizeof(pub)||esgIdentityOnCryptoStack([&]()->size_t{return ec->mulgen(pub,sk->x,sk->xlen,sk->curve);})!=sizeof(pub)||memcmp(pub,anchor->pkey.key.ec.q,sizeof(pub)))return false;
  } else return false;
  std::unique_ptr<BearSSL::PublicKey> publicKeys[5];
  if(role==RoleSensor){for(size_t i=0;i<v.count;++i){
    publicKeys[i].reset(new(std::nothrow) BearSSL::PublicKey());
    if(!publicKeys[i]||!publicKeys[i]->parse(v.peers[i].publicKey.data,v.peers[i].publicKey.size)||!((publicKeys[i]->isRSA()&&publicKeys[i]->getRSA()->nlen==256)||(publicKeys[i]->isEC()&&publicKeys[i]->getEC()->curve==BR_EC_secp256r1)))return false;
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
// Device-local P-256 X.509 identity. Standard DER template; no embedded private key.
// Only invoked with Wi-Fi radio on, on first boot of an initialized filesystem.
static bool createIdentity() {
  static const uint8_t tbsTemplate[] PROGMEM = {0x30,0x81,0xfa,0xa0,0x03,0x02,0x01,0x02,0x02,0x10,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x30,0x0a,0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x04,0x03,0x02,0x30,0x1b,0x31,0x19,0x30,0x17,0x06,0x03,0x55,0x04,0x03,0x0c,0x10,0x45,0x63,0x68,0x6f,0x20,0x53,0x6d,0x61,0x72,0x74,0x20,0x47,0x75,0x61,0x72,0x64,0x30,0x1e,0x17,0x0d,0x32,0x30,0x30,0x31,0x30,0x31,0x30,0x30,0x30,0x30,0x30,0x30,0x5a,0x17,0x0d,0x34,0x39,0x31,0x32,0x33,0x31,0x30,0x30,0x30,0x30,0x30,0x30,0x5a,0x30,0x1b,0x31,0x19,0x30,0x17,0x06,0x03,0x55,0x04,0x03,0x0c,0x10,0x45,0x63,0x68,0x6f,0x20,0x53,0x6d,0x61,0x72,0x74,0x20,0x47,0x75,0x61,0x72,0x64,0x30,0x59,0x30,0x13,0x06,0x07,0x2a,0x86,0x48,0xce,0x3d,0x02,0x01,0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x03,0x01,0x07,0x03,0x42,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xa3,0x20,0x30,0x1e,0x30,0x0c,0x06,0x03,0x55,0x1d,0x13,0x01,0x01,0xff,0x04,0x02,0x30,0x00,0x30,0x0e,0x06,0x03,0x55,0x1d,0x0f,0x01,0x01,0xff,0x04,0x04,0x03,0x02,0x07,0x80};
  static const uint8_t secTemplate[] PROGMEM = {0x30,0x77,0x02,0x01,0x01,0x04,0x20,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xa0,0x0a,0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x03,0x01,0x07,0xa1,0x44,0x03,0x42,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00};
  static const uint8_t alg[]={0x30,0x0a,0x06,0x08,0x2a,0x86,0x48,0xce,0x3d,0x04,0x03,0x02};
  static const uint8_t order[]={0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xbc,0xe6,0xfa,0xad,0xa7,0x17,0x9e,0x84,0xf3,0xb9,0xca,0xc2,0xfc,0x63,0x25,0x51};
  uint8_t secret[32], pub[65], serial[16], identity[32];
  bool valid=false;
  for(unsigned i=0;i<16&&!valid;++i){ESP.random(secret,sizeof(secret));valid=EsgProvisionRecord::nonzero(secret,sizeof(secret))&&memcmp(secret,order,32)<0;yield();}
  if(!valid)return false;
  const br_ec_impl *ec=br_ec_get_default();
  if(!ec||esgIdentityOnCryptoStack([&]()->size_t{return ec->mulgen(pub,secret,sizeof(secret),BR_EC_secp256r1);})!=sizeof(pub))return false;
  ESP.random(serial,sizeof(serial));serial[0]=(serial[0]&0x3f)|0x40;
  ESP.random(identity,sizeof(identity));if(!EsgProvisionRecord::nonzero(identity,sizeof(identity)))return false;
  std::unique_ptr<uint8_t[]> tbsBuf(new(std::nothrow) uint8_t[sizeof(tbsTemplate)]),secBuf(new(std::nothrow) uint8_t[sizeof(secTemplate)]);
  if(!tbsBuf||!secBuf)return false;uint8_t *tbs=tbsBuf.get(),*sec=secBuf.get();memcpy_P(tbs,tbsTemplate,sizeof(tbsTemplate));memcpy_P(sec,secTemplate,sizeof(secTemplate));
  memcpy(tbs+10,serial,sizeof(serial));memcpy(tbs+154,pub,sizeof(pub));memcpy(sec+7,secret,sizeof(secret));memcpy(sec+56,pub,sizeof(pub));
  br_sha256_context ctx;uint8_t digest[32],sig[80];br_sha256_init(&ctx);br_sha256_update(&ctx,tbs,sizeof(tbsTemplate));br_sha256_out(&ctx,digest);
  br_ec_private_key sk;sk.curve=BR_EC_secp256r1;sk.x=secret;sk.xlen=sizeof(secret);
  const auto sign=br_ecdsa_sign_asn1_get_default();if(!sign)return false;
  size_t sigLen=esgIdentityOnCryptoStack([&]()->size_t{return sign(ec,&br_sha256_vtable,digest,&sk,sig);});if(sigLen<8||sigLen>72)return false;
  br_ec_public_key pk;pk.curve=BR_EC_secp256r1;pk.q=pub;pk.qlen=sizeof(pub);
  const auto verify=br_ecdsa_vrfy_asn1_get_default();if(!verify||!esgIdentityOnCryptoStack([&]()->size_t{return verify(ec,digest,sizeof(digest),&pk,sig,sigLen);}))return false;
  const size_t body=sizeof(tbsTemplate)+sizeof(alg)+3+sigLen,certLen=4+body;
  const size_t n=EsgProvisionRecord::Header+certLen+sizeof(secTemplate)+4;
  std::unique_ptr<uint8_t[]> buf(new(std::nothrow) uint8_t[n]());if(!buf)return false;
  uint8_t *p=buf.get();memcpy(p,"ESP2",4);p[4]=role; p[5]=0;
  const uint32_t chip=ESP.getChipId();for(unsigned i=0;i<4;++i)p[6+i]=uint8_t(chip>>(8*i));memcpy(p+10,identity,32);
  p[42]=uint8_t(certLen);p[43]=uint8_t(certLen>>8);p[44]=uint8_t(sizeof(secTemplate));p[45]=uint8_t(sizeof(secTemplate)>>8);
  size_t pos=46;p[pos++]=0x30;p[pos++]=0x82;p[pos++]=uint8_t(body>>8);p[pos++]=uint8_t(body);
  memcpy(p+pos,tbs,sizeof(tbsTemplate));pos+=sizeof(tbsTemplate);memcpy(p+pos,alg,sizeof(alg));pos+=sizeof(alg);
  p[pos++]=0x03;p[pos++]=uint8_t(sigLen+1);p[pos++]=0;memcpy(p+pos,sig,sigLen);pos+=sigLen;
  memcpy(p+pos,sec,sizeof(secTemplate));pos+=sizeof(secTemplate);const uint32_t crc=EsgProvisionRecord::crc(p,pos);for(unsigned i=0;i<4;++i)p[pos++]=uint8_t(crc>>(8*i));
  if(pos!=n)return false;
  File f=LittleFS.open(Stage,"w");if(!f)return false;const bool written=f.write(p,n)==n;f.flush();f.close();
  return written && load(Stage,false) && !LittleFS.exists(Record) && LittleFS.rename(Stage,Record);
}

// Read the stored record into buf and view it. The caller keeps LittleFS mounted.
static bool readRecord(std::unique_ptr<uint8_t[]> &buf,EsgProvisionRecord::View &v){
  File f=LittleFS.open(Record,"r");if(!f)return false;
  const size_t n=f.size();if(n>EsgProvisionRecord::MaxBytes||n<EsgProvisionRecord::Header+4)return false;
  buf.reset(new(std::nothrow) uint8_t[n]);
  return buf&&f.read(buf.get(),n)==n&&EsgProvisionRecord::parse(buf.get(),n,role,ESP.getChipId(),v);
}
// Write a whole record, prove that it loads, then replace the old one in one step.
static bool writeRecord(const EsgProvisionRecord::View &v){
  size_t n=EsgProvisionRecord::Header+v.cert.size+v.privateKey.size+4;
  for(size_t i=0;i<v.count;++i)n+=34+v.peers[i].publicKey.size;
  if(n>EsgProvisionRecord::MaxBytes)return false;
  std::unique_ptr<uint8_t[]> buf(new(std::nothrow) uint8_t[n]);if(!buf)return false;
  uint8_t *p=buf.get();size_t pos=0;
  auto put=[&](const void *data,size_t size){if(size)memcpy(p+pos,data,size);pos+=size;};
  auto put16=[&](size_t value){p[pos++]=uint8_t(value);p[pos++]=uint8_t(value>>8);};
  put("ESP2",4);p[pos++]=role;p[pos++]=v.count;
  const uint32_t chip=ESP.getChipId();for(unsigned i=0;i<4;++i)p[pos++]=uint8_t(chip>>(8*i));
  put(v.identity.data,32);put16(v.cert.size);put16(v.privateKey.size);
  put(v.cert.data,v.cert.size);put(v.privateKey.data,v.privateKey.size);
  for(size_t i=0;i<v.count;++i){put(v.peers[i].key.data,32);put16(v.peers[i].publicKey.size);put(v.peers[i].publicKey.data,v.peers[i].publicKey.size);}
  const uint32_t crc=EsgProvisionRecord::crc(p,pos);for(unsigned i=0;i<4;++i)p[pos++]=uint8_t(crc>>(8*i));
  if(pos!=n)return false;
  File f=LittleFS.open(Stage,"w");if(!f)return false;
  const bool written=f.write(p,n)==n;f.flush();f.close();
  return written&&load(Stage,false)&&LittleFS.rename(Stage,Record);
}
struct MountScope{bool ok=mount();~MountScope(){if(ok)LittleFS.end();}};

int appendPeer(const uint8_t *peerKey,const uint8_t *spki,size_t spkiLen) {
  if(!ready()||!peerKey||!EsgProvisionRecord::nonzero(peerKey,32)||!memcmp(peerKey,identityKey,32)||
     (role==RoleSensor&&(!spki||spkiLen<64||spkiLen>512))||(role==RoleBuzzer&&spkiLen))return -1;
  if(role==RoleSensor){BearSSL::PublicKey check;if(!check.parse(spki,spkiLen)||!((check.isRSA()&&check.getRSA()->nlen==256)||(check.isEC()&&check.getEC()->curve==BR_EC_secp256r1)))return -1;}
  MountScope fs;if(!fs.ok)return -1;
  std::unique_ptr<uint8_t[]> buf;EsgProvisionRecord::View v;if(!readRecord(buf,v))return -1;
  for(size_t i=0;i<v.count;++i)if(!memcmp(peerKey,v.peers[i].key.data,32)){
    if(spkiLen!=v.peers[i].publicKey.size||(spkiLen&&memcmp(spki,v.peers[i].publicKey.data,spkiLen)))return -1;
    return int(i+1); // safe idempotent retry
  }
  size_t slot=v.count;
  // The same Buzzer linked again after a new setup replaces its old key.
  if(spkiLen)for(size_t i=0;i<v.count;++i)if(v.peers[i].publicKey.size==spkiLen&&!memcmp(spki,v.peers[i].publicKey.data,spkiLen))slot=i;
  if(slot>=EsgProvisionRecord::MaxPeers)return -1;
  v.peers[slot].key.data=peerKey;v.peers[slot].key.size=32;v.peers[slot].publicKey.data=spki;v.peers[slot].publicKey.size=spkiLen;
  if(slot==v.count)++v.count;
  return writeRecord(v)?int(slot+1):-1;
}
bool removePeer(size_t index) {
  if(!ready())return false;
  MountScope fs;if(!fs.ok)return false;
  std::unique_ptr<uint8_t[]> buf;EsgProvisionRecord::View v;if(!readRecord(buf,v)||index>=v.count)return false;
  for(size_t i=index+1;i<v.count;++i)v.peers[i-1]=v.peers[i];
  --v.count;return writeRecord(v);
}
// The new key is live at once, because setup answers with it before restarting.
bool replaceIdentityKey(const uint8_t *nextKey) {
  if(!ready()||!nextKey||!EsgProvisionRecord::nonzero(nextKey,32))return false;
  MountScope fs;if(!fs.ok)return false;
  std::unique_ptr<uint8_t[]> buf;EsgProvisionRecord::View v;if(!readRecord(buf,v))return false;
  v.identity.data=nextKey;if(!writeRecord(v))return false;
  memcpy(identityKey,nextKey,32);return true;
}

const char *certificateFingerprint(){return fingerprint;}
void printStatus(){Serial.printf("[IDENTITY] %s %s\n",roleName(),state);}
static bool erasedFilesystem(){
  if(!flashMap()||FS_PHYS_SIZE==0||FS_PHYS_ADDR>ESP.getFlashChipSize()||FS_PHYS_SIZE>ESP.getFlashChipSize()-FS_PHYS_ADDR||(FS_PHYS_SIZE%4))return false;
  uint32_t words[64];for(uint32_t off=0;off<FS_PHYS_SIZE;){
    const uint32_t remaining=FS_PHYS_SIZE-off;const uint32_t n=remaining<sizeof(words)?remaining:sizeof(words);
    if(!ESP.flashRead(FS_PHYS_ADDR+off,words,n))return false;
    for(unsigned i=0;i<n/4;++i)if(words[i]!=0xffffffffUL)return false;off+=n;yield();
  }return true;
}
bool begin(uint8_t deviceRole){
  role=deviceRole;
  WiFi.persistent(false);WiFi.setAutoConnect(false);WiFi.setAutoReconnect(false);WiFi.mode(WIFI_OFF);
  bool mounted=mount();
  for(uint8_t i=0;i<2&&!mounted;++i){delay(100);mounted=mount();}
  if(!mounted){
    // Never format nonempty, unknown or corrupt filesystem media.
    if(!erasedFilesystem()||!LittleFS.format()||!mount()){state="STORAGE UNAVAILABLE";printStatus();return false;}
  }
  if(!LittleFS.exists(Record)){
    // RF entropy must be active before generating identity; do not join a saved network.
    WiFi.mode(WIFI_STA);WiFi.disconnect(false);yield();delay(20);
    const bool created=createIdentity();WiFi.mode(WIFI_OFF);
    if(!created){LittleFS.end();state="IDENTITY SAVE FAILED";printStatus();return false;}
  }
  state=load(Record,true)?"READY":"IDENTITY INVALID";LittleFS.end();printStatus();return ready();
}
}
