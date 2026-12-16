// The app's controls and settings, and a small emergency page for a browser.

static const char SETUP_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the Echo Smart Guard app and choose Add device. This page does not accept passwords.</p></body></html>)HTML";
static const char EMERGENCY_HTML[] PROGMEM = R"HTML(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>ESG Buzzer</title><style>body{font:16px system-ui;margin:0;padding:20px;background:#0b1412;color:#e3eeeb}main{max-width:460px;margin:auto}h1{font-size:22px;color:#34d399}p,span{color:#b3c7c1}div{display:flex;justify-content:space-between;padding:10px 0;border-bottom:1px solid #1c2e2a}button{width:100%;min-height:48px;margin-top:12px;border:0;border-radius:10px;font:700 16px system-ui;background:#1f2f2c;color:#e3eeeb}.s{background:#dc2626;color:#fff}</style></head><body><main><h1>Buzzer</h1><p>For emergencies. Use the Echo Smart Guard app for everything else.</p><div><span>State</span><b id="s">--</b></div><button class="s" onclick="a('/stop')">Silence siren</button><button class="s" onclick="a('/estop/on')">Emergency Stop</button><button onclick="a('/estop/off')">End Emergency Stop</button><button onclick="a('/restart')">Restart</button></main><script>const h={'X-ESG-Intent':'1'},g=i=>document.getElementById(i);function r(){fetch('/info',{headers:h}).then(x=>x.json()).then(d=>{g('s').textContent=d.estopActive?'Emergency Stop':d.buzzActive?'SOUNDING':d.buzzerPaused?'Paused':'Ready'}).catch(()=>{g('s').textContent='No connection'})}function a(u){fetch(u,{method:'POST',headers:h}).then(()=>setTimeout(r,400)).catch(r)}r();setInterval(r,5000)</script></body></html>)HTML";

// ---- Access --------------------------------------------------------------------------
void reply(int code, const __FlashStringHelper *text) { server.send(code, F("text/plain"), text); }
void ok() { reply(200, F("OK")); }
bool originAllowed() {
  if (server.method() == HTTP_GET ? Esg06::browserRequestAllowed(server, server.client().localIP().toString())
                                  : Esg06::mutationAllowed(server, server.client().localIP().toString())) return true;
  reply(403, F("Request blocked"));
  return false;
}
bool isOwner() { return cfg.dashUsername[0] && cfg.dashPassword[0] && server.authenticate(cfg.dashUsername, cfg.dashPassword); }
bool isMember() {
  return !setupMode && !EsgDirect::active() && EsgFamily::allowed(server.uri()) && EsgFamily::homeLan(server) && EsgFamily::authenticated(server);
}
bool ownerAllowed() { return originAllowed() && EsgAuth::require(server, isOwner); }
bool memberAllowed() { return originAllowed() && EsgAuth::require(server, []() { return isOwner() || isMember(); }); }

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
  j.number(F("rssi"), WiFi.status() == WL_CONNECTED ? WiFi.RSSI() : 0);
  j.text(F("currentSsid"), WiFi.status() == WL_CONNECTED ? WiFi.SSID() : String(F("--")));
  j.text(F("currentMode"), cfg.currentMode);
  j.flag(F("testMode"), testMode);
  j.flag(F("buzzActive"), siren.active);
  j.text(F("alarmEventKind"), siren.event);
  j.number(F("currentPattern"), siren.pattern);
  j.number(F("lastBuzzSecAgo"), siren.lastAt ? int64_t(uint32_t(millis() - siren.lastAt) / 1000UL) : -1);
  j.flag(F("buzzerPaused"), cfg.buzzerPaused);
  j.flag(F("estopActive"), siren.estop);
  j.number(F("estopRemainingSec"), estopRemainingSec());
  j.number(F("quietRemainingSec"), siren.quietUntil ? int32_t(siren.quietUntil - millis()) / 1000 : 0);
  j.flag(F("telegramConfigured"), cfg.telegramBotToken[0] != 0);
  j.flag(F("telegramEnabled"), cfg.telegramEnabled);
  j.number(F("telegramPending"), telegramQueue.count());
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
  if (!memberAllowed()) return;
  JsonStream j(server);
  writeInfo(j);
  writeSensors(j);
}
void handleRoot() {
  if (setupMode || isSetupRequest()) { server.send_P(200, PSTR("text/html; charset=utf-8"), SETUP_HTML); return; }
  if (!memberAllowed()) return;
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
  startTest();
  ok();
}
void handleApplyMode() {
  if (!onlyArgs({"value"}, 1)) return;
  const String mode = server.arg("value");
  if (mode != "off" && mode != "home" && mode != "red_alert" && mode != "test") { reply(400, F("Unknown mode")); return; }
  const bool off = mode == "off";
  auto edit = [&]() { cfg.buzzerPaused = off; mode.toCharArray(cfg.currentMode, sizeof(cfg.currentMode)); };
  bool saved = true;
  if (off) { edit(); stopSiren(); saved = saveConfig(); } // switching off must always work
  else if (!saveSettings(edit)) return;
  testMode = mode == "test";
  Esg12Buzzer::mute(sirenBlocked());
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
    if (memberAllowed()) { r.run(); Esg06::broadcastStateHint(); }
    return true;
  }
  return false;
}

// ---- Owner settings --------------------------------------------------------------------------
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
void handleSetAuth() {
  String user, password;
  if (!onlyArgs({"username", "password"}, 2) || !textArg("username", 1, sizeof(cfg.dashUsername), user) || !textArg("password", 12, sizeof(cfg.dashPassword), password)) return;
  if (user == "esg-family" || user.indexOf(':') >= 0) { reply(400, F("This user name is not allowed")); return; }
  if (saveSettings([&]() { user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername)); password.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword)); })) ok();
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
  ESP.restart();
}
void handleRestart() {
  saveShutdownTime();
  reply(200, F("Restarting"));
  delay(300);
  ESP.restart();
}
void handleFactoryReset() {
  if (!cfg.buzzerPaused || siren.active) { reply(409, F("Pause the Buzzer and stop the siren first")); return; }
  if (!EsgErase::request()) { reply(503, F("Reset could not be stored")); return; }
  reply(200, F("Reset persisted; restarting"));
  delay(500);
  ESP.restart();
}
bool handleSettings(const String &path) {
  struct Route { char path[20]; void (*run)(); };
  static constexpr Route routes[] PROGMEM = {
    {"/setinfo", handleSetInfo}, {"/setauth", handleSetAuth}, {"/settelegram", handleSetTelegram},
    {"/removetelegram", handleRemoveTelegram}, {"/setextrarecipients", handleSetExtraRecipients},
    {"/setwifi", handleSetWifi}, {"/restart", handleRestart}, {"/factoryreset", handleFactoryReset},
  };
  for (const Route &entry : routes) {
    Route r; memcpy_P(&r, &entry, sizeof(r));
    if (path != r.path) continue;
    if (ownerAllowed()) { r.run(); Esg06::broadcastStateHint(); }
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
    if (path == "/peer/challenge") { peerChallenge(); return; }
    if (path == "/trigger") { peerTrigger(); return; }
    if (path == "/pulse") { peerPulse(); return; }
    if (path == "/test") { peerTest(); return; }
    if (path == "/stop") { peerStop(); return; }
    if (path == "/announce") { peerAnnounce(); return; }
  } else if (server.method() == HTTP_POST && (handleControl(path) || handleSettings(path))) return;
  reply(404, F("Not found"));
}
bool maintenanceAllowed() {
  // In safe mode nothing else runs, so "not paused" must not block a repair.
  return (EsgHealth::safeMode() || cfg.buzzerPaused) && !siren.active && !setupMode && !EsgDirect::active() && WiFi.status() == WL_CONNECTED;
}
bool saveOwner(const String &ssid, const String &wifiPassword, const String &user, const String &login, const String &name) {
  if (!Esg18::stageWifi(cfg.extra.claimed ? cfg.extra.wifiSSID : "", cfg.extra.claimed ? cfg.wifiPassword : "")) return false;
  Esg17::LiveConfigGuard<BuzzerConfig> guard(cfg);
  if (!guard.ready()) return false;
  ssid.toCharArray(cfg.extra.wifiSSID, sizeof(cfg.extra.wifiSSID));
  wifiPassword.toCharArray(cfg.wifiPassword, sizeof(cfg.wifiPassword));
  user.toCharArray(cfg.dashUsername, sizeof(cfg.dashUsername));
  login.toCharArray(cfg.dashPassword, sizeof(cfg.dashPassword));
  name.toCharArray(cfg.name, sizeof(cfg.name));
  cfg.extra.claimed = 1;
  if (!saveRecoveredConfig()) return false;
  guard.commit();
  return true;
}
void registerRoutes() {
  EsgPairing::Host host{};
  host.setupRequest = isSetupRequest;
  host.claimed = []() { return cfg.extra.claimed != 0 || configNeedsRecovery(); };
  host.saveOwner = saveOwner;
  host.nameCapacity = sizeof(cfg.name);
  host.ownerAuthorized = ownerAllowed;
  host.linkingAllowed = []() { return cfg.buzzerPaused && !siren.active && !setupMode && !EsgDirect::active() && WiFi.status() == WL_CONNECTED; };
  host.unlinkingAllowed = []() { return !siren.active; };
  host.peerRemoved = [](size_t) {};
  host.alarmActive = []() { return siren.active && siren.real; };
  host.alarmCount = []() { return siren.alarms; };
  EsgPairing::registerRoutes(server, host);
  EsgMaintenance::registerRoute(server, maintenanceAllowed, []() {
    return (server.method() == HTTP_GET || Esg06::mutationAllowed(server, server.client().localIP().toString())) && isOwner();
  });
  server.onNotFound(dispatch); // one dispatcher uses far less memory than a handler object per route
  server.collectHeaders("X-ESG-Nonce", "X-ESG-Mac", "Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
}
