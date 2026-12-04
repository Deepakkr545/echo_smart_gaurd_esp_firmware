#pragma once
#include <Arduino.h>
#include <Updater.h>
#include <bearssl/bearssl.h>
#include "esg_part09_image_binding.h"

// TLS authenticated, signed updater. One owner-authorized image.
namespace EsgMaintenance {
static const char imageIdentity[] PROGMEM = "[ESG09_IMAGE:" ESG_MAINTENANCE_ROLE ":" FIRMWARE_VERSION ":END]";
static Esg09::MarkerScan markerScan;
static String expectedHash, expectedVersion;
static size_t expectedSize = 0, written = 0;
static unsigned long opened = 0, started = 0;
static bool armed = false, active = false, complete = false, failed = false, staged = false;
static br_sha256_context digest;
// Hold the last four bytes until all request-level checks have passed.
static constexpr size_t tailSize = 4;
static uint8_t imageTail[tailSize];
static bool hex64(const String &s) {
  if (s.length() != 64) return false;
  for (unsigned i=0;i<64;i++) if (!((s[i]>='0' && s[i]<='9') || (s[i]>='a' && s[i]<='f'))) return false;
  return true;
}
static bool authorize(const String &line, const char *version, bool safe) {
  if (active || staged || !line.startsWith("OTAARM:")) return false;
  armed=false;
  if (!safe) return false;
  int first=line.indexOf(':',7), second=line.indexOf(':',first+1);
  if (first<0 || second<0) return false;
  String hash=line.substring(7,first), sizeText=line.substring(first+1,second), target=line.substring(second+1);
  if (!hex64(hash) || sizeText.length()==0 || sizeText.length()>7 || !Esg09::newer(target.c_str(),version)) return false;
  for (unsigned i=0;i<sizeText.length();i++) if (sizeText[i]<'0'||sizeText[i]>'9') return false;
  unsigned long size=sizeText.toInt();
  if (size<1024 || size>2097152UL || size>ESP.getFreeSketchSpace()) return false;
  expectedHash=hash; expectedVersion=target; expectedSize=size; opened=millis(); armed=true; return true;
}
static void abortUpload() {
  // ESP8266 core 3.1.2 has no abort(). An incomplete end(false) clears
  // the updater without staging a boot command. Never end a full image here.
  if (active && Update.isRunning() && !Update.isFinished()) {
    (void)Update.end(false);
  }
  active=false; complete=false; failed=true;
}
static String hashHex() {
  uint8_t bytes[32]; br_sha256_out(&digest,bytes); String result; result.reserve(64);
  const char *hex="0123456789abcdef";
  for (int i=0;i<32;i++) { result+=hex[bytes[i]>>4]; result+=hex[bytes[i]&15]; }
  return result;
}
template<class Server, class Safe, class Auth>
static void registerRoute(Server &server, Safe safe, Auth auth) {
  server.on("/esg/maintenance/approval", HTTP_POST, [&server,safe,auth]() {
    if(!auth() || !safe() || server.args()!=3 || !server.hasArg("sha256") || !server.hasArg("size") || !server.hasArg("version")) {server.send(403,"text/plain","Maintenance unavailable");return;}
    const String command=String("OTAARM:")+server.arg("sha256")+":"+server.arg("size")+":"+server.arg("version");
    if(!authorize(command,FIRMWARE_VERSION,true)){server.send(400,"text/plain","Image approval rejected");return;}
    server.send(200,"text/plain","OTA_ARMED");
  });
  server.on("/esg/maintenance/reboot", HTTP_POST, [&server,safe,auth]() {
    if(!auth()||!safe()||!staged){server.send(403,"text/plain","Reboot unavailable");return;}
    server.send(200,"text/plain","SIGNED_IMAGE_REBOOTING");delay(150);ESP.restart();
  });
  server.on("/esg/maintenance/approval", HTTP_GET, [&server,safe,auth]() {
    if (!auth() || !safe() || !armed || active || staged || millis()-opened>120000UL ||
        server.arg("sha256")!=expectedHash || server.arg("size")!=String(expectedSize)) {
      server.send(403,"text/plain","Wireless approval required"); return;
    }
    server.send(200,"text/plain","OTA_ARMED");
  });
  server.on("/esg/maintenance/update", HTTP_POST, [&server,safe,auth]() {
    if (!auth() || !safe() || !active || !complete || failed || written!=expectedSize ||
        millis()-started>180000UL || hashHex()!=expectedHash ||
        !markerScan.valid() || !Esg09::rsa2048Trailer(imageTail)) {
      abortUpload(); server.send(403,"text/plain","Maintenance upload rejected"); return;
    }
    // Exact length and physical digest checked before core RSA signature verification.
    if (Update.write(imageTail,tailSize)!=tailSize) {
      abortUpload(); server.send(422,"text/plain","Final image write failed"); return;
    }
    active=false; complete=false;
    if (!Update.end(false)) { failed=true; server.send(422,"text/plain","Signed image verification failed"); return; }
    staged=true; server.send(200,"text/plain","SIGNED_IMAGE_STAGED_REBOOT_REQUIRED");
  }, [&server,safe,auth]() {
    auto &upload=server.upload();
    if (upload.status==UPLOAD_FILE_START) {
      if (active) { abortUpload(); return; }
      complete=false; failed=true;
      if (!armed || staged || millis()-opened>120000UL || !safe() || !auth() || upload.name!="image") return;
      armed=false; written=0; started=millis(); br_sha256_init(&digest);
      const String marker=String(F("[ESG09_IMAGE:" ESG_MAINTENANCE_ROLE ":"))+expectedVersion+F(":END]");
      if (expectedSize<=260 || !markerScan.begin(marker.c_str(),expectedSize-260)) return;
      if (!Update.begin(expectedSize,U_FLASH)) return;
      active=true; failed=false;
    } else if (upload.status==UPLOAD_FILE_WRITE) {
      if (!active || failed) return;
      if (!safe() || millis()-started>180000UL || upload.currentSize>expectedSize-written) { abortUpload(); return; }
      br_sha256_update(&digest,upload.buf,upload.currentSize);
      markerScan.feed(upload.buf,upload.currentSize);
      const size_t bodyLimit=expectedSize-tailSize;
      const size_t bodyRemaining=written<bodyLimit ? bodyLimit-written : 0;
      const size_t bodyCount=upload.currentSize<bodyRemaining ? upload.currentSize : bodyRemaining;
      if (bodyCount && Update.write(upload.buf,bodyCount)!=bodyCount) { abortUpload(); return; }
      const size_t tailCount=upload.currentSize-bodyCount;
      if (tailCount) {
        const size_t tailOffset=written+bodyCount-bodyLimit;
        if (tailOffset>=tailSize || tailCount>tailSize-tailOffset) { abortUpload(); return; }
        memcpy(imageTail+tailOffset,upload.buf+bodyCount,tailCount);
      }
      written+=upload.currentSize; yield();
    } else if (upload.status==UPLOAD_FILE_END) {
      if (active && !failed && written==expectedSize) complete=true; else abortUpload();
    } else if (upload.status==UPLOAD_FILE_ABORTED) { abortUpload(); }
  });
}
static void tick(bool safe) {
  if (armed && (!safe || millis()-opened>120000UL)) armed=false;
  if (active && (!safe || millis()-started>180000UL)) abortUpload();
}
}
