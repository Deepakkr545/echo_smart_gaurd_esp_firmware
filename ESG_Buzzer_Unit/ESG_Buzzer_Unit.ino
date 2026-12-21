// Echo Smart Guard - Buzzer Unit
//
// Sounds the siren when a linked Sensor asks for it. The siren and the button
// are driven by a hardware timer (buzzer_driver.h), so they keep working
// while the main loop is busy with the network.
//
// This sketch has four tabs:
//   ESG_Buzzer_Unit.ino  start, main loop, siren state
//   network.ino          Wi-Fi, private link, discovery by Sensors
//   peers.ino            commands from linked Sensors
//   routes.ino           the app's controls and settings

#include "buzzer_driver.h"
#include "buzzer_state.h"
#include "config_storage.h"
#include "alarm_policy.h"
#include "device_health.h"
#include "mode_sync.h"

// The Buzzer does not use A0, so the ADC watches its own 3.3 V supply:
// the lowest value since start tells a supply dip from a firmware fault.
ADC_MODE(ADC_VCC);
uint16_t minSupplyMv = 0xffff;
static void sampleSupply() {
  static uint32_t at = 0;
  if (uint32_t(millis() - at) < 1000UL) return;
  at = millis();
  const uint16_t mv = ESP.getVcc();
  if (mv > 1000 && mv < minSupplyMv) minSupplyMv = mv; // ignore impossible readings
}
#include "esg_identity_protocol.h"
#include "esg_identity_store.h"
#include "esg_oscore.h"
#include "esg_ota_public_key.h"
#include "esg_peer_protocol.h"
#include "json_stream.h"
#include "live_config_guard.h"
#include "network_recovery.h"
#include "pairing_routes.h"
#include "setup_code.h"
#include "storage_atomic.h"
#include "telegram_transport.h"
#include "web_security.h"
#define ESG_MAINTENANCE_ROLE "buzzer"
#include "ota_manager.h"
#include <ESP8266WebServerSecure.h>
#include <ESP8266WiFi.h>
#include <Updater.h>
#include <WiFiClientSecureBearSSL.h>
#include <WiFiUdp.h>
#include <memory>
#include <new>
#include <time.h>

#define AP_SSID     "ESG-Buzzer"
#define AP_PASSWORD "12345678" // public; claiming is protected separately
constexpr uint32_t ALIVE_SAVE_INTERVAL_MS = 21600000UL; // 6 hours, to limit flash wear
constexpr uint32_t BUTTON_QUIET_MS = 60000UL;

static BearSSL::ESP8266WebServerSecure server(443);
static BearSSL::ServerSessions tlsSessions(4); // two phones, each with the app and its background check
static BearSSL::PublicKey otaKey;
static BearSSL::HashSHA256 otaHash;
static BearSSL::SigningVerifier otaVerifier(&otaKey);

static SirenState siren;
static SensorInfo sensors[MAX_SENSORS];
static CallerInfo callers[5];
static uint8_t nextCaller = 0;
bool peerPacketWaiting();
// A handshake ends at once when a Sensor, the button or a phone waits.
static EsgP01Notify::Service telegram([]() { return peerPacketWaiting() || server.getServer().hasClient(); });
static bool testMode = false;   // messages are marked as a test
static bool setupMode = false;  // no Wi-Fi is saved; only the setup hotspot runs
static bool recovery = false;   // setup hotspot beside the normal connection

// ---- Telegram: only what matters about the siren itself ------------------------
void sendTelegram(const String &text) {
  if (!cfg.telegramBotToken[0] || !cfg.telegramEnabled) return;
  String full = testMode ? String(F("🧪 TEST MODE\n\n")) + text : text;
  full += F("\n\n🔊 Buzzer: "); full += cfg.name;
  if (!telegram.queue.push(full, siren.active && siren.real, cfg.telegramBotToken, cfg.telegramChatId, cfg.telegramChatId2, cfg.telegramChatId3))
    Serial.println(F("[TELEGRAM] Queue full; message not queued"));
}
void serviceTelegram() {
  if (!cfg.telegramBotToken[0] || !cfg.telegramEnabled) { telegram.queue.clear(); telegram.release(); return; }
  telegram.queue.expire(millis());
  if (setupMode || EsgDirect::active()) { telegram.release(); return; }
  if (siren.active) return; // the siren, STOP and the phones have the whole processor
  telegram.tick(cfg.telegramBotToken, cfg.telegramChatId, cfg.telegramChatId2, cfg.telegramChatId3, false, false, nullptr);
}

// ---- Siren -----------------------------------------------------------------------
bool sirenBlocked() { return cfg.buzzerPaused || siren.estop; }
void startSiren(int pattern, uint32_t durationMs, const char *event) {
  siren.active = true;
  siren.real = strcmp(event, "test") != 0;
  siren.event = event;
  siren.pattern = pattern;
  siren.durationMs = durationMs;
  siren.startedAt = siren.lastAt = millis();
  if (siren.real) ++siren.alarms;
  Esg12Buzzer::start(pattern, durationMs, sirenBlocked());
  siren.soundAtUs = micros(); ++siren.sounds;
}
void stopSiren() {
  Esg12Buzzer::stop();
  siren.active = siren.real = false;
}
void setEmergencyStop(bool on) {
  siren.estop = on;
  if (on) { siren.estopSince = millis(); stopSiren(); }
  Esg12Buzzer::mute(sirenBlocked());
  Esg06::broadcastStateHint();
}
uint32_t estopRemainingSec() {
  const uint32_t elapsed = millis() - siren.estopSince;
  return siren.estop && elapsed < ESG_ESTOP_DURATION_MS ? (ESG_ESTOP_DURATION_MS - elapsed) / 1000UL : 0;
}
void serviceSiren() {
  if (siren.active && (!Esg12Buzzer::running() || uint32_t(millis() - siren.startedAt) >= siren.durationMs)) {
    const bool real = siren.real;
    stopSiren();
    Esg06::broadcastStateHint();
    if (real) sendTelegram(F("✅ The siren has stopped"));
  }
  if (siren.estop && !estopRemainingSec()) setEmergencyStop(false);
  if (Esg06::due(millis(), siren.quietUntil)) siren.quietUntil = 0;
}
void eraseAndRestart() {
  stopSiren();
  if (EsgErase::request()) { delay(300); EsgHealth::restart("erase"); }
}
void serviceButton() {
  static bool led = false;
  if (Esg12Buzzer::setupHold() != led) {
    led = !led;
    pinMode(EsgBoot::LedPin, OUTPUT); digitalWrite(EsgBoot::LedPin, led ? LOW : HIGH);
  }
  switch (Esg12Buzzer::takeButton()) {
    case Esg12Buzzer::Button::Silence:
      if (!siren.active) break;
      stopSiren();
      siren.quietUntil = Esg06::deadline(millis(), BUTTON_QUIET_MS);
      Esg06::broadcastStateHint();
      sendTelegram(F("🔕 The siren was silenced with the button on the Buzzer"));
      break;
    case Esg12Buzzer::Button::Setup: openRecovery(); break;
    case Esg12Buzzer::Button::Erase: eraseAndRestart(); break;
    default: break;
  }
}

// ---- Start and main loop ------------------------------------------------------------
void recordPreviousSession() {
  if (cfg.sessionStartEpoch && cfg.lastAliveEpoch >= cfg.sessionStartEpoch) {
    const int slot = cfg.historyCount % 5;
    cfg.historyStart[slot] = cfg.sessionStartEpoch;
    cfg.historyEnd[slot] = cfg.lastAliveEpoch;
    cfg.historyCount = cfg.historyCount < 250 ? cfg.historyCount + 1 : 5 + (cfg.historyCount + 1) % 5;
  }
  cfg.sessionStartEpoch = 0; // set again when the time is known
}
void serviceSessionLog() {
  static bool marked = false;
  static uint32_t savedAt = 0;
  const time_t now = time(nullptr);
  if (now <= 100000 || siren.active || (marked && uint32_t(millis() - savedAt) < ALIVE_SAVE_INTERVAL_MS)) return;
  if (!marked) cfg.sessionStartEpoch = uint32_t(now);
  cfg.lastAliveEpoch = uint32_t(now);
  marked = true; savedAt = millis();
  saveConfig();
}
void serviceSerial() {
  static String line;
  while (Serial.available()) {
    const char c = char(Serial.read());
    if (c != '\n') { if (line.length() < 32) line += c; continue; }
    line.trim();
    if (line == F("STATUS")) { EsgRuntime::printStatus(); Serial.printf_P(PSTR("[STATUS] heap %lu, lowest %lu\n"), static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(EsgHealth::state().minHeap)); }
    else if (line == F("OTAIDENTITY")) Serial.println(FPSTR(EsgMaintenance::imageIdentity));
    // Printed only before the first setup, while the unit is being prepared.
    else if (line == F("SETUPCODE") && !cfg.extra.configured) Serial.println("[SETUPCODE] " + EsgSetupCode::createOrRead());
    else Serial.println(F("Commands: STATUS, OTAIDENTITY, SETUPCODE"));
    line = "";
  }
}

void setup() {
  digitalWrite(PIN_BUZZER, LOW);
  pinMode(PIN_BUZZER, OUTPUT);
  pinMode(PIN_BUTTON, INPUT_PULLUP);
  Esg12Buzzer::begin(PIN_BUZZER, PIN_BUTTON);
  { String pem(FPSTR(ESG_OTA_PUBLIC_KEY)); otaKey.parse(pem.c_str()); }
  Update.installSignature(&otaHash, &otaVerifier);
  Serial.begin(115200);
  delay(200);
  Serial.printf_P(PSTR("\n[BOOT] Echo Smart Guard Buzzer %s at %u MHz, %s\n"), FIRMWARE_VERSION, ESP.getCpuFreqMHz(), ESP.getResetReason().c_str());

  const EsgBoot::Action request = EsgBoot::begin();
  if (request == EsgBoot::Action::Erase) EsgErase::request();
  if (!EsgErase::runIfRequested()) Serial.println(F("[BOOT] Erase not finished; it continues at the next start"));
  EsgHealth::begin();
  if (!EsgRuntime::begin(EsgRuntime::RoleBuzzer)) return;

  loadConfig();
  EsgAccess::begin(cfg.dashUsername, cfg.dashPassword);
  EsgMode::begin(cfg.currentMode, cfg.id);
  if (!configNeedsRecovery()) { recordPreviousSession(); saveConfig(); }
  testMode = strcmp(cfg.currentMode, "test") == 0;
  beginWifi();
  if (request == EsgBoot::Action::Recovery) openRecovery();
  registerRoutes();
  EsgPairing::startTls(server, tlsSessions);
  configTime(ESG_GMT_OFFSET_SEC, 0, "pool.ntp.org", "time.nist.gov");
  Serial.printf_P(PSTR("[WEB] Secure server ready, heap %lu\n"), static_cast<unsigned long>(ESP.getFreeHeap()));
}

void loop() {
  EsgBoot::tick();
  serviceButton();
  if (!EsgRuntime::ready()) { delay(10); return; } // erase by button or power still works
  EsgHealth::tick();
  sampleSupply();
  serviceSiren();
  servicePeerPackets(); // alarms go before the phones
  serviceWifi();
  EsgPairing::sizeBuffers(server, EsgMaintenance::uploadExpected());
  if (server.getServer().hasClient() && ESP.getFreeHeap() < 15000UL) telegram.release(); // a phone goes first
  server.handleClient();
  serviceSiren();
  serviceButton();
  servicePeerPackets();
  answerPeerDiscovery();
  EsgMaintenance::tick(maintenanceAllowed());
  serviceSerial();
  if (EsgHealth::safeMode() || configNeedsRecovery()) { delay(1); return; }

  static bool announced = false;
  if (!announced && EsgConnectivity::hasLease() && !EsgDirect::active()) { announced = true; sendTelegram(F("✅ The Buzzer is online")); }
  serviceSessionLog();
  serviceConfig();
  serviceTelegram();
  yield();
}
