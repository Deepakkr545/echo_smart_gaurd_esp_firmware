#pragma once
#include <Arduino.h>
#include <ESP8266WebServerSecure.h>
#include "esg_identity_protocol.h"
#include "family_access.h"
#include "live_config_guard.h"
#include "network_recovery.h"
#include "setup_code.h"
#include "web_security.h"

// Routes that both units share: first setup, owner recovery, proof of
// identity, family access, linked units and the background alarm check.
//
// First setup of a new or erased unit:
//   GET  /pair/info    role, whether it has an owner, whether it has a label code
//   POST /pair/enroll  one phone takes the claim and gets the temporary key
//   POST /pair/setup   Wi-Fi, login and name, signed with that key
// The unit then makes its permanent key from the temporary key and the new
// random login. Someone who read the temporary key earlier cannot follow.
//
// A unit that has an owner needs proof made with the permanent key instead.
// Without it, only the deliberate erase pattern makes the unit claimable.
namespace EsgPairing {
using Server = BearSSL::ESP8266WebServerSecure;

struct Host {
  bool (*setupRequest)();   // arrived through the open setup hotspot
  bool (*claimed)();
  bool (*saveOwner)(const String &ssid, const String &wifiPassword, const String &user, const String &login, const String &name);
  size_t nameCapacity;
  bool (*ownerAuthorized)(); // answers the request itself when refused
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
  if (!host.setupRequest()) { reply(403, F("Setup is not open")); return; }
  EsgSetup::touch();
  const String epoch = EsgIdentity::bootEpoch();
  const bool code = EsgSetupCode::required();
  reply(200, "ESG2|" + role() + "|" + (host.claimed() ? "1" : "0") + "|" + (code ? "1" : "0") + "|" + epoch + "|" +
      (code ? EsgSetupCode::proof("device", epoch) : String("-")));
}
inline void epoch() {
  if (!host.setupRequest()) { reply(403, F("Setup is not open")); return; }
  EsgSetup::touch();
  const String value = EsgIdentity::bootEpoch();
  reply(value.length() == 32 ? 200 : 503, value);
}
inline void scan() {
  if (!host.setupRequest()) { reply(403, F("Setup is not open")); return; }
  EsgSetup::touch();
  if (!EsgConnectivity::requestSetupScan()) { reply(202, F("pending")); return; }
  reply(200, EsgConnectivity::setupScanText());
}
inline void enroll() {
  const IPAddress phone = server->client().remoteIP();
  if (!host.setupRequest() || server->arg("code") != "auto" || !trustedOrigin()) { reply(403, F("Setup is not open")); return; }
  const String epoch = EsgIdentity::bootEpoch();
  if (host.claimed()) {
    if (!EsgIdentity::equalMac(server->arg("owner"), EsgIdentity::sign("esg-owner-v1:" + role() + ":" + epoch))) {
      reply(403, F("OWNER_PROOF_REQUIRED")); return;
    }
  } else if (EsgSetupCode::required() &&
      !EsgIdentity::equalMac(server->arg("label"), EsgSetupCode::proof("phone", epoch))) {
    reply(403, F("SETUP_CODE_REQUIRED")); return;
  }
  if (!EsgSetup::claim(phone)) { reply(403, F("Another phone is setting up this device")); return; }
  reply(200, role() + ":" + EsgIdentity::toHex(EsgRuntime::identityKey, sizeof(EsgRuntime::identityKey)));
}
inline void setup() {
  static bool done = false;
  if (done || !host.setupRequest() || !trustedOrigin() || !EsgSetup::claimActive(server->client().remoteIP())) {
    reply(403, F("Setup is not open")); return;
  }
  for (const char *name : {"ssid", "wifiPassword", "username", "loginPassword", "name", "epoch", "mac"})
    if (!server->hasArg(name)) { reply(400, F("Invalid setup fields")); return; }
  if (server->args() != 7) { reply(400, F("Invalid setup fields")); return; }
  const String ssid = server->arg("ssid"), wifiPassword = server->arg("wifiPassword"), user = server->arg("username"),
      login = server->arg("loginPassword"), name = server->arg("name"), epoch = server->arg("epoch");
  for (const String *value : {&ssid, &wifiPassword, &user, &login, &name})
    if (!Esg17::cleanText(*value)) { reply(400, F("Invalid setup values")); return; }
  if (!ssid.length() || ssid.length() > 32 || wifiPassword.length() > 63 || !user.length() || user.length() > 19 ||
      user.indexOf(':') >= 0 || user == "esg-family" || login.length() < 12 || login.length() > 23 ||
      !name.length() || name.length() >= host.nameCapacity) { reply(400, F("Invalid setup values")); return; }
  auto field = [](const String &value) { return String(value.length()) + ":" + value; };
  if (epoch != EsgIdentity::bootEpoch() || !EsgIdentity::equalMac(server->arg("mac"), EsgIdentity::sign(
      "esg-setup-v2:" + role() + ":" + epoch + field(ssid) + field(wifiPassword) + field(user) + field(login) + field(name)))) {
    reply(403, F("Setup authentication failed")); return;
  }
  // The owner keeps the same key when only changing Wi-Fi, so links stay valid.
  // The key is stored before the settings: if power fails in between, the unit
  // is still unclaimed and setup can simply be repeated.
  if (!host.claimed()) {
    uint8_t next[32];
    const bool ok = EsgIdentity::fromHex(EsgIdentity::sign("esg-claim-key-v2:" + role() + ":" + epoch + ":" + login), next, sizeof(next)) &&
        EsgRuntime::replaceIdentityKey(next);
    memset(next, 0, sizeof(next));
    if (!ok) { reply(503, F("The device key could not be saved")); return; }
  }
  if (!host.saveOwner(ssid, wifiPassword, user, login, name)) { reply(503, F("Setup could not be saved")); return; }
  done = true;
  EsgSetup::close();
  reply(200, F("Setup persisted; restarting"));
  restartSoon();
}

inline void proof() {
  const String value = EsgIdentity::proof(role(), server->arg("nonce"));
  if (server->args() != 1 || value.length() != 64) { reply(400, F("Invalid challenge")); return; }
  reply(200, value);
}
// Read-only alarm state for the app's background check.
inline void alarm() {
  const String nonce = server->arg("nonce"), query = "esg-alarm-query-v2:" + role() + ":" + nonce;
  uint8_t key[32];
  const bool owner = EsgIdentity::equalMac(server->arg("proof"), EsgIdentity::sign(query));
  if (server->args() != 2 || !EsgIdentity::validNonce(nonce) || (!owner && !EsgFamily::alarmSigner(query, server->arg("proof"), key))) {
    reply(403, F("Authentication required")); return;
  }
  const String state = EsgIdentity::bootEpoch() + "|" + (host.alarmActive() ? "1" : "0") + "|" + String(host.alarmCount());
  String text = "esg-alarm-v2:" + role() + ":" + nonce + ":" + state;
  text.replace("|", ":");
  reply(200, state + "|" + (owner ? EsgIdentity::sign(text) : EsgIdentity::signWith(key, sizeof(key), text)));
}
inline void family() {
  if (!host.ownerAuthorized()) return;
  if (EsgDirect::active() || !EsgFamily::homeLan(*server)) { reply(403, F("Home LAN required")); return; }
  EsgFamily::manage(*server);
}
// The phone stores this while the router works and can then join the Buzzer's
// private network when it does not.
inline void offline() {
  if (!host.ownerAuthorized()) return;
  const auto *first = EsgRuntime::peer(0);
  if (!first) { reply(404, F("No linked device")); return; }
  reply(200, EsgDirect::ssid(first->key) + "|" + EsgDirect::passphrase(first->key));
}
inline void addPeer() {
  if (!host.ownerAuthorized()) return;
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
  if (!host.ownerAuthorized()) return;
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
  s.on("/pair/info", HTTP_GET, info);
  s.on("/pair/setup", HTTP_GET, epoch);
  s.on("/pair/wifi-scan", HTTP_GET, scan);
  s.on("/pair/enroll", HTTP_POST, enroll);
  s.on("/pair/setup", HTTP_POST, setup);
  s.on("/pair/proof", HTTP_GET, proof);
  s.on("/pair/alarm/v2", HTTP_GET, alarm);
  s.on("/pair/family/issue", HTTP_POST, family);
  s.on("/pair/family/revoke", HTTP_POST, family);
  s.on("/pair/offline", HTTP_GET, offline);
  s.on("/pair/peer", HTTP_POST, addPeer);
  s.on("/pair/peer/remove", HTTP_POST, removePeer);
}

// Certificate, session cache and memory profile of the secure server.
inline void startTls(Server &s, BearSSL::ServerSessions &cache) {
  if (EsgRuntime::privateKey()->isEC()) s.getServer().setECCert(EsgRuntime::certificate(), BR_KEYTYPE_EC, EsgRuntime::privateKey());
  else s.getServer().setRSACert(EsgRuntime::certificate(), EsgRuntime::privateKey());
  s.getServer().setCache(&cache);
  s.getServer().setBufferSizes(4096 + 325, 1024 + 85);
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
  Serial.printf("[NET] address %s, hotspot %s, heap %lu\n", IPAddress(station).toString().c_str(),
      IPAddress(accessPoint).toString().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()));
}
} // namespace EsgPairing
