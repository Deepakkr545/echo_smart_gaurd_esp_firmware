#pragma once
#include <Arduino.h>
#include <ESP8266WebServerSecure.h>
#include "esg_identity_protocol.h"
#include "live_config_guard.h"
#include "network_recovery.h"
#include "setup_code.h"
#include "web_security.h"

// Routes that both units share: setup, proof of identity, linked units and the
// background alarm check.
//
// Setup is the same for a new unit and for one that is added again:
//   GET  /pair/info    role, whether pairing is open, whether it has a label code
//   POST /pair/setup   new login and device key, and Wi-Fi if it should change
// It is accepted while pairing is open: no Wi-Fi is saved yet, or somebody at the
// unit has just opened it (3 power cycles, or the Buzzer button for 5 seconds).
// A unit with a label code always asks for that code and needs nothing else.
// The last setup wins. It replaces the login and the key, and keeps calibration,
// links and all other settings.
namespace EsgPairing {
using Server = BearSSL::ESP8266WebServerSecure;

struct Host {
  bool (*pairingOpen)();
  bool (*hasWifi)();
  // ssid is empty when the Wi-Fi stays as it is.
  bool (*saveSetup)(const String &ssid, const String &wifiPassword, const String &user, const String &login, const String &name);
  size_t nameCapacity;
  bool (*authorized)(); // answers the request itself when refused
  bool (*linkingAllowed)();
  bool (*unlinkingAllowed)();
  void (*peerRemoved)(size_t index);
  bool (*alarmActive)();
  uint32_t (*alarmCount)();
};

inline Server *server = nullptr;
inline Host host{};

inline void reply(int code, const __FlashStringHelper *text) {
  server->sendHeader(F("Cache-Control"), F("no-store"));
  server->send(code, F("text/plain"), text);
}
inline void reply(int code, const String &text) {
  server->sendHeader(F("Cache-Control"), F("no-store"));
  server->send(code, F("text/plain"), text);
}
inline void restartSoon() { delay(500); ESP.restart(); }
inline bool trustedOrigin() { return Esg06::mutationAllowed(*server, server->client().localIP().toString()); }
inline String role() { return String(EsgRuntime::roleName()); }

inline void info() {
  EsgSetup::touch();
  const String epoch = EsgIdentity::bootEpoch();
  const bool code = EsgSetupCode::required();
  reply(200, "ESG3|" + role() + "|" + (host.pairingOpen() ? "1" : "0") + "|" + (code ? "1" : "0") + "|" + (host.hasWifi() ? "1" : "0") + "|" +
      epoch + "|" + (code ? EsgSetupCode::proof("device", epoch) : String("-")));
}
inline void setup() {
  if (!trustedOrigin()) { reply(403, F("Request blocked")); return; }
  const bool code = EsgSetupCode::required();
  if (code ? !EsgIdentity::equalMac(server->arg("label"), EsgSetupCode::proof("phone", EsgIdentity::bootEpoch())) : !host.pairingOpen()) {
    reply(403, code ? F("SETUP_CODE_REQUIRED") : F("PAIRING_CLOSED")); return;
  }
  if (host.alarmActive()) { reply(409, F("Stop the alarm first")); return; }
  const bool wifi = server->hasArg("ssid");
  const String ssid = server->arg("ssid"), wifiPassword = server->arg("wifiPassword"), user = server->arg("username"),
      login = server->arg("loginPassword"), name = server->arg("name");
  uint8_t key[32];
  bool valid = server->args() == 4 + (wifi ? 2 : 0) + (code ? 1 : 0) && EsgIdentity::fromHex(server->arg("key"), key, sizeof(key)) &&
      (wifi ? ssid.length() > 0 && ssid.length() <= 32 && wifiPassword.length() <= 63 : host.hasWifi()) &&
      user.length() > 0 && user.length() <= 19 && user.indexOf(':') < 0 && login.length() >= 12 && login.length() <= 23 &&
      name.length() > 0 && name.length() < host.nameCapacity;
  for (const String *value : {&ssid, &wifiPassword, &user, &login, &name}) valid = valid && Esg17::cleanText(*value);
  if (!valid) { reply(400, F("Invalid setup values")); return; }
  // The phone has stored the same values already. If power fails in between or
  // the answer gets lost, it simply sends them again.
  const bool saved = EsgRuntime::replaceIdentityKey(key) && host.saveSetup(ssid, wifiPassword, user, login, name);
  memset(key, 0, sizeof(key));
  if (!saved) { reply(503, F("Setup could not be saved")); return; }
  EsgSetup::close();
  reply(200, wifi ? F("SETUP_SAVED_RESTARTING") : F("SETUP_SAVED"));
  if (wifi) restartSoon();
}

inline void proof() {
  const String value = EsgIdentity::proof(role(), server->arg("nonce"));
  if (server->args() != 1 || value.length() != 64) { reply(400, F("Invalid challenge")); return; }
  reply(200, value);
}
// Read-only alarm state for the app's background check.
inline void alarm() {
  const String nonce = server->arg("nonce"), query = "esg-alarm-query-v2:" + role() + ":" + nonce;
  if (server->args() != 2 || !EsgIdentity::validNonce(nonce) ||
      !EsgIdentity::equalMac(server->arg("proof"), EsgIdentity::sign(query))) {
    reply(403, F("Authentication required")); return;
  }
  const String state = EsgIdentity::bootEpoch() + "|" + (host.alarmActive() ? "1" : "0") + "|" + String(host.alarmCount());
  String text = "esg-alarm-v2:" + role() + ":" + nonce + ":" + state;
  text.replace("|", ":");
  reply(200, state + "|" + EsgIdentity::sign(text));
}
// The phone stores this while the router works and can then join the Buzzer's
// private network when it does not.
inline void offline() {
  if (!host.authorized()) return;
  const auto *first = EsgRuntime::peer(0);
  if (!first) { reply(404, F("No linked device")); return; }
  reply(200, EsgDirect::ssid(first->key) + "|" + EsgDirect::passphrase(first->key));
}
inline void addPeer() {
  if (!host.authorized()) return;
  if (!host.linkingAllowed()) { reply(409, F("Disarm or pause before linking")); return; }
  const String key = server->arg("key"), publicKey = server->arg("publicKey");
  uint8_t secret[32], spki[512];
  const size_t size = publicKey.length() / 2;
  if (server->args() != 2 || size > sizeof(spki) || !EsgIdentity::fromHex(key, secret, sizeof(secret)) ||
      !EsgIdentity::fromHex(publicKey, spki, size)) { reply(400, F("Invalid peer fields")); return; }
  const int slot = EsgRuntime::appendPeer(secret, size ? spki : nullptr, size);
  memset(secret, 0, sizeof(secret));
  if (slot < 1) { reply(409, F("Peer rejected or storage unavailable")); return; }
  reply(200, "PEER_SAVED_REBOOT_REQUIRED:" + String(slot));
}
// index is the position in the "peers" list of /status or /info, from 1.
inline void removePeer() {
  if (!host.authorized()) return;
  const String text = server->arg("index");
  if (server->args() != 1 || text.length() != 1 || text[0] < '1' || size_t(text[0] - '0') > EsgRuntime::peerCount()) {
    reply(400, F("Unknown link")); return;
  }
  if (!host.unlinkingAllowed()) { reply(409, F("Disarm and stop the alarm before removing a link")); return; }
  const size_t index = size_t(text[0] - '1');
  if (!EsgRuntime::removePeer(index)) { reply(503, F("Link could not be removed")); return; }
  host.peerRemoved(index);
  reply(200, F("PEER_REMOVED; restarting"));
  restartSoon();
}

inline void registerRoutes(Server &s, const Host &h) {
  server = &s; host = h;
  s.on(F("/pair/info"), HTTP_GET, info);
  s.on(F("/pair/setup"), HTTP_POST, setup);
  s.on(F("/pair/proof"), HTTP_GET, proof);
  s.on(F("/pair/alarm/v2"), HTTP_GET, alarm);
  s.on(F("/pair/offline"), HTTP_GET, offline);
  s.on(F("/pair/peer"), HTTP_POST, addPeer);
  s.on(F("/pair/peer/remove"), HTTP_POST, removePeer);
}

// Memory of each secure connection. Only a firmware upload arrives in large
// records; every other request fits in one small record. Takes effect for the
// next connection, and the app opens a new one for the upload.
inline void sizeBuffers(Server &s, bool upload) {
  s.getServer().setBufferSizes((upload ? 4096 : 2560) + 325, 1024 + 85);
}
// Certificate, session cache and memory profile of the secure server.
inline void startTls(Server &s, BearSSL::ServerSessions &cache) {
  if (EsgRuntime::privateKey()->isEC()) s.getServer().setECCert(EsgRuntime::certificate(), BR_KEYTYPE_EC, EsgRuntime::privateKey());
  else s.getServer().setRSACert(EsgRuntime::certificate(), EsgRuntime::privateKey());
  s.getServer().setCache(&cache);
  sizeBuffers(s, false);
  s.begin();
}
// Reopens the listener when the device gets a different address.
inline void rebindOnChange(Server &s, uint32_t station, uint32_t accessPoint) {
  static uint32_t lastStation = 0, lastAccessPoint = 0;
  static bool seen = false;
  if (seen && station == lastStation && accessPoint == lastAccessPoint) return;
  const bool first = !seen;
  seen = true; lastStation = station; lastAccessPoint = accessPoint;
  if (first) return;
  s.stop();
  if (station || accessPoint) s.begin();
  Serial.printf_P(PSTR("[NET] address %s, hotspot %s, heap %lu\n"), IPAddress(station).toString().c_str(),
      IPAddress(accessPoint).toString().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()));
}
} // namespace EsgPairing
