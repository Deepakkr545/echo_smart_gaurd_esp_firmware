// The app's controls and settings, and a small emergency page for a browser.

#define ESG_EMERGENCY_STATUS "/info"
#include "emergency_dashboard.h"
#undef ESG_EMERGENCY_STATUS

// ---- Access --------------------------------------------------------------------------
void reply(int code, const __FlashStringHelper *text) { server.send(code, F("text/plain"), text); }
void ok() { reply(200, F("OK")); }
bool originAllowed() {
  if (server.method() == HTTP_GET ? Esg06::browserRequestAllowed(server, server.client().localIP().toString())
                                  : Esg06::mutationAllowed(server, server.client().localIP().toString())) return true;
  reply(403, F("Request blocked"));
  return false;
}
bool loginValid() { return cfg.dashUsername[0] && cfg.dashPassword[0] && server.authenticate(cfg.dashUsername, cfg.dashPassword); }
bool allowed() { return originAllowed() && EsgAuth::require(server, loginValid); }

// Every listed argument may appear once; the first `required` must be present.
bool onlyArgs(std::initializer_list<const char *> names, size_t required) {
  for (int i = 0; i < server.args(); ++i) {
    bool known = false;
    for (const char *name : names) known = known || server.argName(i) == name;
    for (int j = 0; j < i; ++j) known = known && server.argName(j) != server.argName(i);
    if (!known) { reply(400, F("Unexpected field")); return false; }
  }
  size_t n = 0;
  for (const char *name : names) {
    if (n++ >= required) break;
    if (!server.hasArg(name)) { reply(400, F("Missing field")); return false; }
  }
  return true;
}
bool textArg(const char *name, size_t minimum, size_t capacity, String &value) {
  value = server.arg(name);
  if (Esg17::cleanText(value) && value.length() >= minimum && value.length() < capacity) return true;
  reply(400, F("Text is empty or too long"));
  return false;
}
// Changes settings and stores them, or restores the old values and answers 503.
template<class Edit> bool saveSettings(Edit edit) {
  Esg17::LiveConfigGuard<BuzzerConfig> guard(cfg);
  if (!guard.ready()) { reply(503, F("Not enough memory; nothing changed")); return false; }
  edit();
  if (!saveConfig()) { reply(503, F("Could not save; nothing changed")); return false; }
  guard.commit();
  return true;
}

// ---- Status -----------------------------------------------------------------------------
void writeSensors(JsonStream &j) {
  j.openArray(F("sensors"));
  for (int i = 0; i < MAX_SENSORS; ++i) {
    if (!sensorOnline(i)) continue;
    const SensorInfo &s = sensors[i];
    j.openObject();
    j.text(F("ip"), s.address.toString());
    j.text(F("name"), s.name);
    j.text(F("id"), s.id);
    j.number(F("shortPattern"), s.shortPattern);
    j.number(F("shortSec"), s.shortSec);
    j.number(F("longPattern"), s.longPattern);
    j.number(F("longSec"), s.longSec);
    j.number(F("thresholdSec"), s.thresholdSec);
    j.number(F("lastAnnounceSecAgo"), uint32_t(millis() - s.seenAt) / 1000UL);
    j.closeObject();
  }
  j.closeArray();
  j.openArray(F("peers"));
  for (size_t i = 0; i < EsgPeer::keyCount() && i < MAX_SENSORS; ++i) {
    j.openObject();
    j.number(F("index"), i + 1);
    j.text(F("ip"), sensors[i].seen ? sensors[i].address.toString() : String());
    j.text(F("name"), sensors[i].name);
    j.flag(F("active"), sensorOnline(i));
    j.text(F("link"), String(!sensors[i].seen ? F("unknown") : sensors[i].oldLink ? F("https") : F("packet")));
    j.closeObject();
  }
  j.closeArray();
  j.openArray(F("recentCallers"));
  for (int n = 1; n <= 5; ++n) {
    const CallerInfo &c = callers[(nextCaller + 5 - n) % 5];
    if (!c.used) continue;
    j.openObject();
    j.text(F("name"), sensors[c.sensor].name);
    j.number(F("epoch"), c.epoch);
    j.closeObject();
  }
  j.closeArray();
}
void writeInfo(JsonStream &j) {
  j.text(F("name"), cfg.name);
  j.text(F("id"), cfg.id);
  j.text(F("firmwareVersion"), FIRMWARE_VERSION);
  j.text(F("buildId"), ESG_BUILD_ID);
  j.text(F("buildRole"), "buzzer");
  j.text(F("bootEpoch"), EsgIdentity::bootEpoch());
  j.number(F("uptimeSeconds"), millis() / 1000UL);
  j.text(F("resetReason"), ESP.getResetReason());
  j.flag(F("persistenceBlocked"), configNeedsRecovery() || configSaveFailed());
  j.flag(F("safeMode"), EsgHealth::safeMode());
  j.text(F("updateCheck"), EsgHealth::updateState());
  j.number(F("cpuMHz"), ESP.getCpuFreqMHz());
  j.number(F("freeHeapBytes"), ESP.getFreeHeap());
  j.number(F("minFreeHeapBytes"), EsgHealth::state().minHeap);
  j.number(F("minMaxBlockBytes"), EsgHealth::state().minBlock);
  j.number(F("restartsSincePowerOn"), EsgHealth::restartsSincePowerOn());
  j.text(F("lastCrash"), EsgHealth::lastCrash());
  if (minSupplyMv != 0xffff) j.number(F("minSupplyMv"), minSupplyMv);
  j.number(F("rssi"), WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0);
  j.text(F("currentSsid"), WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(F("--")));
  j.text(F("currentMode"), cfg.currentMode);
  j.number(F("modeRev"), EsgMode::current().rev); // mode sync (mode_sync.h)
  j.flag(F("testMode"), testMode);
  j.flag(F("buzzActive"), siren.active);
  j.text(F("alarmEventKind"), siren.event);
  j.number(F("soundStartUs"), siren.soundUs);
  j.number(F("packetWaitMs"), siren.waitMs);
  j.number(F("currentPattern"), siren.pattern);
  j.number(F("lastBuzzSecAgo"), siren.lastAt ? int64_t(uint32_t(millis() - siren.lastAt) / 1000UL) : -1);
  j.flag(F("buzzerPaused"), cfg.buzzerPaused);
  j.flag(F("estopActive"), siren.estop);
  j.number(F("estopRemainingSec"), estopRemainingSec());
  j.number(F("quietRemainingSec"), siren.quietUntil ? int32_t(siren.quietUntil - millis()) / 1000 : 0);
  j.flag(F("telegramConfigured"), cfg.telegramBotToken[0] != 0);
  j.flag(F("telegramEnabled"), cfg.telegramEnabled);
  j.number(F("telegramPending"), telegram.queue.count());
  j.number(F("sessionStartEpoch"), cfg.sessionStartEpoch);
  const int count = cfg.historyCount, shown = count < 5 ? count : 5;
  for (int pass = 0; pass < 2; ++pass) {
    j.openArray(pass ? F("historyEnd") : F("historyStart"));
    for (int n = 0; n < shown; ++n) j.number(nullptr, (pass ? cfg.historyEnd : cfg.historyStart)[(count - 1 - n) % 5]);
    j.closeArray();
  }
}
void handleInfo() {
  // Without a login this answers only "I am a Buzzer", for discovery.
  if (!server.hasHeader("Authorization")) {
    server.send(200, F("application/json"), F("{\"deviceType\":\"buzzer\",\"authenticationRequired\":true}"));
    return;
  }
  if (!allowed()) return;
  JsonStream j(server);
  writeInfo(j);
  writeSensors(j);
}
void handleRoot() {
  if (setupMode) { server.send_P(200, PSTR("text/html; charset=utf-8"), SETUP_HTML); return; }
  if (!allowed()) return;
  server.sendHeader(F("X-Frame-Options"), F("DENY"));
  server.sendHeader(F("Cache-Control"), F("no-store"));
  server.send_P(200, PSTR("text/html; charset=utf-8"), EMERGENCY_HTML);
}

// ---- Everyday controls ---------------------------------------------------------------------
void okSaved(bool saved) { saved ? ok() : reply(200, F("OK; not saved yet, the old state may return after a restart")); }
void handlePause() {
  cfg.buzzerPaused = true; // pausing must always work, saved or not
  stopSiren();
  okSaved(saveConfig());
  if (!server.hasArg("silent")) sendTelegram(F("🔕 The Buzzer is paused and will not sound"));
}
void handleResume() {
  if (!saveSettings([]() { cfg.buzzerPaused = false; })) return;
  Esg12Buzzer::mute(sirenBlocked());
  ok();
  if (!server.hasArg("silent")) sendTelegram(F("🔔 The Buzzer is ready again"));
}
void handleTest() {
  if (siren.active && siren.real) { reply(409, F("An alarm is in progress")); return; }
  if (sirenBlocked()) { reply(409, siren.estop ? F("Emergency Stop is on") : F("Buzzer is paused")); return; }
  const long pattern = server.arg("pattern").toInt(), duration = server.arg("duration").toInt();
  startTest(pattern >= 1 && pattern <= 4 ? int(pattern) : 1, duration > 0 && duration <= 5000 ? uint32_t(duration) : 5000UL);
  ok();
}
// Puts a mode in force. False: not saved (switching off still happened).
bool setMode(const String &mode, bool &saved) {
  const bool off = mode == "off";
  auto edit = [&]() { cfg.buzzerPaused = off; mode.toCharArray(cfg.currentMode, sizeof(cfg.currentMode)); };
  saved = true;
  if (off) { edit(); stopSiren(); saved = saveConfig(); } // switching off must always work
  else { // as saveSettings(), without its reply
    Esg17::LiveConfigGuard<BuzzerConfig> guard(cfg);
    if (!guard.ready()) return false;
    edit();
    if (!saveConfig()) return false;
    guard.commit();
  }
  testMode = mode == "test";
  Esg12Buzzer::mute(sirenBlocked());
  return true;
}
// A mode that a linked Sensor reported as newer (mode_sync.h).
void applyPeerMode(const char *mode) {
  bool saved = true;
  const bool done = setMode(String(mode), saved);
  Serial.print(done ? F("[MODE] Took mode from a linked Sensor: ") : F("[MODE] Could not take mode: ")); Serial.println(mode);
}
void handleApplyMode() {
  if (!onlyArgs({"value", "rev"}, 1)) return;
  const String mode = server.arg("value");
  if (mode != "off" && mode != "home" && mode != "red_alert" && mode != "test") { reply(400, F("Unknown mode")); return; }
  // "rev": the app repeats an earlier change for a unit that missed it.
  const uint32_t rev = server.hasArg("rev") ? uint32_t(strtoul(server.arg("rev").c_str(), nullptr, 10)) : 0;
  if (server.hasArg("rev") && (!rev || rev < EsgMode::current().rev)) { reply(409, F("A newer mode is in force")); return; }
  bool saved = true;
  if (!setMode(mode, saved)) { reply(503, F("Could not save; nothing changed")); return; }
  EsgMode::stampLocal(cfg.currentMode, rev, cfg.id);
  okSaved(saved);
}
bool handleControl(const String &path) {
  struct Route { char path[16]; void (*run)(); };
  static constexpr Route routes[] PROGMEM = {
    {"/stop", []() { stopSiren(); ok(); }},
    {"/test", handleTest},
    {"/pause", handlePause},
    {"/resume", handleResume},
    {"/applymode", handleApplyMode},
    {"/estop/on", []() { setEmergencyStop(true); ok(); }},
    {"/estop/off", []() { setEmergencyStop(false); ok(); }},
    {"/mute", []() { if (saveSettings([]() { cfg.telegramEnabled = false; })) ok(); }},
    {"/unmute", []() { if (saveSettings([]() { cfg.telegramEnabled = true; })) ok(); }},
    {"/testmode/on", []() { testMode = true; ok(); }},
    {"/testmode/off", []() { testMode = false; ok(); }},
  };
  for (const Route &entry : routes) {
    Route r; memcpy_P(&r, &entry, sizeof(r));
    if (path != r.path) continue;
    if (allowed()) { r.run(); Esg06::broadcastStateHint(); }
    return true;
  }
  return false;
}

// ---- Settings --------------------------------------------------------------------------
void saveShutdownTime() {
  const time_t now = time(nullptr);
  if (now <= 100000 || !cfg.sessionStartEpoch) return;
  cfg.lastAliveEpoch = uint32_t(now);
  saveConfig();
}
void handleSetInfo() {
  String name, id;
  if (!onlyArgs({"name", "id"}, 2) || !textArg("name", 1, sizeof(cfg.name), name) || !textArg("id", 1, sizeof(cfg.id), id)) return;
  if (saveSettings([&]() { name.toCharArray(cfg.name, sizeof(cfg.name)); id.toCharArray(cfg.id, sizeof(cfg.id)); })) ok();
}
void handleSetTelegram() {
  String token, chat;
  if (!onlyArgs({"token", "chatid"}, 2) || !textArg("token", 1, sizeof(cfg.telegramBotToken), token) || !textArg("chatid", 1, sizeof(cfg.telegramChatId), chat)) return;
  if (!saveSettings([&]() { token.toCharArray(cfg.telegramBotToken, sizeof(cfg.telegramBotToken)); chat.toCharArray(cfg.telegramChatId, sizeof(cfg.telegramChatId)); })) return;
  ok();
  sendTelegram(F("✅ Telegram is connected to this Buzzer"));
}
void handleRemoveTelegram() {
  if (saveSettings([]() { cfg.telegramBotToken[0] = cfg.telegramChatId[0] = cfg.telegramChatId2[0] = cfg.telegramChatId3[0] = 0; })) ok();
}
void handleSetExtraRecipients() {
  String second(cfg.telegramChatId2), third(cfg.telegramChatId3);
  if (!onlyArgs({"chatid2", "chatid3"}, 0) || (server.hasArg("chatid2") && !textArg("chatid2", 0, sizeof(cfg.telegramChatId2), second)) ||
      (server.hasArg("chatid3") && !textArg("chatid3", 0, sizeof(cfg.telegramChatId3), third))) return;
  if (saveSettings([&]() { second.toCharArray(cfg.telegramChatId2, sizeof(cfg.telegramChatId2)); third.toCharArray(cfg.telegramChatId3, sizeof(cfg.telegramChatId3)); })) ok();
}
void handleSetWifi() {
  String ssid, password;
  if (!onlyArgs({"ssid", "password"}, 1) || !textArg("ssid", 1, sizeof(cfg.extra.wifiSSID), ssid) || !textArg("password", 0, sizeof(cfg.wifiPassword), password)) return;
  if (siren.active) { reply(409, F("Wait until the alarm has ended")); return; }
  if (!Esg18::stageWifi(cfg.extra.wifiSSID, cfg.wifiPassword)) { reply(503, F("Could not save; nothing changed")); return; }
  if (!saveSettings([&]() { ssid.toCharArray(cfg.extra.wifiSSID, sizeof(cfg.extra.wifiSSID)); password.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword)); })) return;
  saveShutdownTime();
  reply(200, F("OK - restarting"));
  delay(300);
  EsgHealth::restart("new Wi-Fi");
}
void handleRestart() {
  saveShutdownTime();
  reply(200, F("Restarting"));
  delay(300);
  EsgHealth::restart("restart request");
}
void handleFactoryReset() {
  if (!cfg.buzzerPaused || siren.active) { reply(409, F("Pause the Buzzer and stop the siren first")); return; }
  if (!EsgErase::request()) { reply(503, F("Reset could not be stored")); return; }
  reply(200, F("Reset persisted; restarting"));
  delay(500);
  EsgHealth::restart("factory reset");
}
bool handleSettings(const String &path) {
  struct Route { char path[20]; void (*run)(); };
  static constexpr Route routes[] PROGMEM = {
    {"/setinfo", handleSetInfo}, {"/settelegram", handleSetTelegram},
    {"/removetelegram", handleRemoveTelegram}, {"/setextrarecipients", handleSetExtraRecipients},
    {"/setwifi", handleSetWifi}, {"/restart", handleRestart}, {"/factoryreset", handleFactoryReset},
  };
  for (const Route &entry : routes) {
    Route r; memcpy_P(&r, &entry, sizeof(r));
    if (path != r.path) continue;
    if (allowed()) { r.run(); Esg06::broadcastStateHint(); }
    return true;
  }
  return false;
}

// ---- Routing -----------------------------------------------------------------------------------
void dispatch() {
  const String &path = server.uri();
  if (server.method() == HTTP_GET) {
    if (path == "/") { handleRoot(); return; }
    if (path == "/info") { handleInfo(); return; }
#if ESG_LEGACY_PEER_HTTPS
    if (path == "/peer/challenge") { peerChallenge(); return; }
    if (path == "/trigger" || path == "/pulse" || path == "/test" || path == "/stop" || path == "/announce") {
      if (peerCommandAllowed()) runPeerCommand(path.substring(1));
      return;
    }
#endif
  } else if (server.method() == HTTP_POST && (handleControl(path) || handleSettings(path))) return;
  reply(404, F("Not found"));
}
bool maintenanceAllowed() {
  // In safe mode nothing else runs, so "not paused" must not block a repair.
  return (EsgHealth::safeMode() || cfg.buzzerPaused) && !siren.active && !setupMode && !EsgDirect::active() && WiFi.status() == WL_CONNECTED;
}
bool saveSetup(const String &ssid, const String &wifiPassword, const String &user, const String &login, const String &name) {
  const bool configured = cfg.extra.configured != 0, wifi = ssid.length() > 0;
  if (wifi && !Esg18::stageWifi(configured ? cfg.extra.wifiSSID : "", configured ? cfg.wifiPassword : "")) return false;
  Esg17::LiveConfigGuard<BuzzerConfig> guard(cfg);
  if (!guard.ready()) return false;
  if (wifi) {
    ssid.toCharArray(cfg.extra.wifiSSID, sizeof(cfg.extra.wifiSSID));
    wifiPassword.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
  }
  user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
  login.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
  name.toCharArray(cfg.name, sizeof(cfg.name));
  cfg.extra.configured = 1;
  if (!saveRecoveredConfig()) return false;
  guard.commit();
  return true;
}
void registerRoutes() {
  EsgPairing::Host host{};
  host.pairingOpen = pairingOpen;
  host.hasWifi = []() { return cfg.extra.wifiSSID[0] != 0; };
  host.saveSetup = saveSetup;
  host.nameCapacity = sizeof(cfg.name);
  host.authorized = allowed;
  host.linkingAllowed = []() { return cfg.buzzerPaused && !siren.active && !setupMode && !EsgDirect::active() && WiFi.status() == WL_CONNECTED; };
  host.unlinkingAllowed = []() { return !siren.active; };
  host.peerRemoved = [](size_t) {};
  host.alarmActive = []() { return siren.active && siren.real; };
  // A PIN check takes no longer than a phone connecting, but never delays a siren.
  host.busy = []() { return siren.active || peerPacketWaiting(); };
  host.alarmCount = []() { return siren.alarms; };
  EsgPairing::registerRoutes(server, host);
  EsgMaintenance::registerRoute(server, maintenanceAllowed, []() {
    return (server.method() == HTTP_GET || Esg06::mutationAllowed(server, server.client().localIP().toString())) && loginValid();
  });
  server.onNotFound(dispatch); // one dispatcher uses far less memory than a handler object per route
  server.collectHeaders("X-ESG-Nonce", "X-ESG-Mac", "Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
}
