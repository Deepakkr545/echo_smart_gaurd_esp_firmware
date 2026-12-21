#pragma once
#include <Arduino.h>
#include <ESP8266WebServerSecure.h>
#include "device_health.h"
#include "esg_identity_protocol.h"
#include "home_access.h"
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
// A unit with a label code asks for that code too. Setup shuts out every phone
// that had access, and keeps calibration, links and all other settings.
//
// Another account gets access with the Home PIN, and nobody loses it:
//   POST /pair/access/start   our share of the PIN check
//   POST /pair/access         the phone's proof; answers with the login and key
// A phone with access changes the PIN, or also the login and key:
//   POST /pair/access/set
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
  bool (*busy)(); // on guard or alarming: no time for a PIN check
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
inline void restartSoon() { delay(500); EsgHealth::restart("pairing"); }
inline bool trustedOrigin() { return Esg06::mutationAllowed(*server, server->client().localIP().toString()); }
inline String role() { return String(EsgRuntime::roleName()); }

inline void info() {
  EsgSetup::touch();
  const String epoch = EsgIdentity::bootEpoch();
  const bool code = EsgSetupCode::required();
  String text = "|" + role() + "|" + (host.pairingOpen() ? "1" : "0") + "|" + (code ? "1" : "0") + "|" + (host.hasWifi() ? "1" : "0") + "|" +
      epoch + "|" + (code ? EsgSetupCode::proof("device", epoch) : String("-"));
  if (server->arg("v") != "4") { reply(200, "ESG3" + text); return; } // apps before 1.6
  const auto &access = EsgAccess::state();
  reply(200, "ESG4" + text + "|" + String(access.version) + "|" +
      (access.hasHome ? EsgIdentity::toHex(access.home, sizeof(access.home)) : String("-")) + "|" +
      (host.busy() ? "1" : "0") + "|" + String(EsgAccess::waitSeconds()));
}
// Versions only go up. The phone uses the time, so they do after an erase too.
inline bool newerVersion(const String &text, uint32_t &version) {
  if (!text.length() || text.length() > 10) return false;
  uint64_t value = 0;
  for (size_t i = 0; i < text.length(); ++i) { if (text[i] < '0' || text[i] > '9') return false; value = value * 10 + uint8_t(text[i] - '0'); }
  if (value <= EsgAccess::state().version || value > 4102444800ULL) return false;
  version = uint32_t(value);
  return true;
}
inline bool validKey(const String &text, uint8_t (&key)[32]) {
  return EsgIdentity::fromHex(text, key, sizeof(key)) && !EsgAccess::allZero(key, sizeof(key));
}
inline void setup() {
  if (!trustedOrigin()) { reply(403, F("Request blocked")); return; }
  const bool code = EsgSetupCode::required();
  if (!host.pairingOpen()) { reply(403, F("PAIRING_CLOSED")); return; }
  if (code && !EsgIdentity::equalMac(server->arg("label"), EsgSetupCode::proof("phone", EsgIdentity::bootEpoch()))) {
    reply(403, F("SETUP_CODE_REQUIRED")); return;
  }
  if (host.alarmActive()) { reply(409, F("Stop the alarm first")); return; }
  const bool wifi = server->hasArg("ssid");
  const String ssid = server->arg("ssid"), wifiPassword = server->arg("wifiPassword"), user = server->arg("username"),
      login = server->arg("loginPassword"), name = server->arg("name");
  const bool versioned = server->hasArg("version");
  EsgAccess::Record access{}; // without a Home PIN; the app sets it again
  access.version = EsgAccess::state().version + 1U;
  bool valid = server->args() == 4 + (wifi ? 2 : 0) + (code ? 1 : 0) + (versioned ? 1 : 0) &&
      (!versioned || newerVersion(server->arg("version"), access.version)) && validKey(server->arg("key"), access.key) &&
      (wifi ? ssid.length() > 0 && ssid.length() <= 32 && wifiPassword.length() <= 63 : host.hasWifi()) &&
      user.length() > 0 && user.length() <= 19 && user.indexOf(':') < 0 && login.length() >= 12 && login.length() <= 23 &&
      name.length() > 0 && name.length() < host.nameCapacity;
  for (const String *value : {&ssid, &wifiPassword, &user, &login, &name}) valid = valid && Esg17::cleanText(*value);
  if (!valid) { reply(400, F("Invalid setup values")); return; }
  // The phone has stored the same values already. If power fails in between or
  // the answer gets lost, it simply sends them again.
  user.toCharArray(access.user, sizeof(access.user));
  login.toCharArray(access.login, sizeof(access.login));
  const bool saved = EsgAccess::save(access) && host.saveSetup(ssid, wifiPassword, user, login, name);
  memset(&access, 0, sizeof(access));
  if (!saved) { reply(503, F("Setup could not be saved")); return; }
  EsgAccess::setFails(0);
  EsgSetup::close();
  reply(200, wifi ? F("SETUP_SAVED_RESTARTING") : F("SETUP_SAVED"));
  if (wifi) restartSoon();
}

// Reads the stored record for one PIN check, or answers why there is none.
inline bool accessReady(EsgAccess::Record &r) {
  if (!trustedOrigin()) { reply(403, F("Request blocked")); return false; }
  if (!EsgAccess::state().hasHome) { reply(404, F("NO_HOME_PIN")); return false; }
  if (host.busy()) { reply(409, F("ON_GUARD")); return false; }
  const uint32_t wait = EsgAccess::waitSeconds();
  if (wait) { reply(429, String(wait)); return false; }
  if (EsgAccess::store().read(r) == Esg18::ReadResult::Valid) return true;
  reply(503, F("Storage unavailable"));
  return false;
}
// For the serial monitor: how long one PIN step held the unit, and its memory.
inline void reportStep(uint32_t startedAt) {
  Serial.printf_P(PSTR("[ACCESS] PIN step %lu ms, heap %lu\n"), static_cast<unsigned long>(millis() - startedAt), static_cast<unsigned long>(ESP.getFreeHeap()));
}
inline void accessStart() {
  EsgAccess::Record r{};
  if (!accessReady(r)) return;
  const uint32_t at = millis();
  const bool ok = EsgAccess::openExchange(r);
  reportStep(at);
  memset(&r, 0, sizeof(r));
  if (!ok) { reply(503, F("Not enough memory")); return; }
  reply(200, EsgIdentity::toHex(EsgAccess::state().pB, EsgAccess::PointSize));
}
inline void accessFinish() {
  EsgAccess::Record r{};
  uint8_t share[EsgAccess::PointSize], proof[32], answer[32];
  if (server->args() != 2 || !EsgIdentity::fromHex(server->arg("share"), share, sizeof(share)) ||
      !EsgIdentity::fromHex(server->arg("proof"), proof, sizeof(proof))) { reply(400, F("Invalid proof")); return; }
  if (!accessReady(r)) return;
  const uint32_t at = millis();
  const auto result = EsgAccess::finishExchange(r, share, proof, answer);
  reportStep(at);
  if (result == EsgAccess::Result::Ok) {
    EsgAccess::setFails(0);
    const auto hexText = [](const char *text) { return EsgIdentity::toHex(reinterpret_cast<const uint8_t *>(text), strlen(text)); };
    reply(200, EsgIdentity::toHex(answer, sizeof(answer)) + "|" + String(r.version) + "|" + hexText(r.user) + "|" + hexText(r.login) + "|" +
        EsgIdentity::toHex(r.key, sizeof(r.key)));
  } else if (result == EsgAccess::Result::Wrong) {
    EsgAccess::setFails(uint8_t(EsgAccess::state().fails < 250 ? EsgAccess::state().fails + 1 : 250));
    const uint32_t wait = EsgAccess::waitSeconds();
    if (wait) reply(429, String(wait)); else reply(403, F("WRONG_PIN"));
  } else reply(409, F("EXPIRED"));
  memset(&r, 0, sizeof(r));
}
inline void accessSet() {
  if (!host.authorized()) return;
  EsgAccess::Record r{};
  const String user = server->arg("username"), login = server->arg("loginPassword"), version = server->arg("version");
  if (server->args() != 8 || !EsgIdentity::fromHex(server->arg("home"), r.home, sizeof(r.home)) || EsgAccess::allZero(r.home, sizeof(r.home)) ||
      !EsgIdentity::fromHex(server->arg("w"), r.w, sizeof(r.w)) || !EsgIdentity::fromHex(server->arg("wn"), r.wN, sizeof(r.wN)) ||
      !EsgIdentity::fromHex(server->arg("wm"), r.minusWM, sizeof(r.minusWM)) || !validKey(server->arg("key"), r.key) ||
      !user.length() || user.length() > 19 || user.indexOf(':') >= 0 || login.length() < 12 || login.length() > 23 ||
      !Esg17::cleanText(user) || !Esg17::cleanText(login)) { reply(400, F("Invalid access values")); return; }
  if (!newerVersion(version, r.version)) { reply(409, F("OLD_VERSION")); return; }
  user.toCharArray(r.user, sizeof(r.user));
  login.toCharArray(r.login, sizeof(r.login));
  const bool saved = EsgAccess::save(r);
  memset(&r, 0, sizeof(r));
  if (!saved) { reply(503, F("Could not save; nothing changed")); return; }
  EsgAccess::setFails(0);
  reply(200, F("ACCESS_SAVED"));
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
  s.on(F("/pair/access/start"), HTTP_POST, accessStart);
  s.on(F("/pair/access"), HTTP_POST, accessFinish);
  s.on(F("/pair/access/set"), HTTP_POST, accessSet);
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
