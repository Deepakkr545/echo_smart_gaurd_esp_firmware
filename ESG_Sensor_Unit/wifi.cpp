#include "network_recovery.h"
#include "live_config_guard.h"
#include "wifi.h"
#include "setup_code.h"
#include "storage_atomic.h"
#include "config.h"
#include <ESP8266WiFi.h>
#include "esg_peer_protocol.h"

namespace WiFiManager {

static Mode currentMode = MODE_CONNECTING;
static bool recoveryAp = false;
static bool pendingWifiVerify = false;
static uint32_t pendingWifiStart = 0;
static uint32_t directAttemptAt = 0, directLinkAt = 0;
static Esg14Policy::Loss routerLoss;
static uint32_t autoDirectAt=0, routerProbeAt=0;
static bool probeFromLinked=false;
static const uint8_t *selectedDirectKey=nullptr;
static const uint8_t *directKey() {
#if 1
  if(Esg13Direct::enabled())return EsgRuntime::peerCount()==1?EsgRuntime::peer(0)->key:nullptr;
  return selectedDirectKey;
#else
  return nullptr;
#endif
}
static const uint8_t *keyForDirectLabel(const String &label){
#if 1 && 1
  return EsgPeer::keyFor(label);
#else
  (void)label;return nullptr;
#endif
}
static const uint8_t *firstConfiguredKey(const Settings &settings){
  const uint8_t *first=nullptr;
  for(int i=0;i<MAX_BUZZER_UNITS;++i){
    if(!settings.buzzerIps[i][0])continue;
    const uint8_t *key=keyForDirectLabel(settings.buzzerIps[i]);
    if(!key)return nullptr;
    for(int j=0;j<i;++j)if(settings.buzzerIps[j][0] && memcmp(key,keyForDirectLabel(settings.buzzerIps[j]),32)==0)return nullptr;
    if(!first)first=key;
  }
  return first;
}
bool selectDirectPeer(const String &label){
  if(!Esg14::active() || Esg14::probing())return false;
  const uint8_t *key=keyForDirectLabel(label);
  if(!key || !Esg14::eligible(key))return false;
  if(selectedDirectKey!=key){
    selectedDirectKey=key;autoDirectAt=millis();currentMode=MODE_CONNECTING;
    Esg14::directStation(key);return false;
  }
  return Esg13Direct::linked(key);
}
static void directStation() {
  directAttemptAt=millis(); currentMode=MODE_CONNECTING;
  if(Esg13Direct::station(directKey())) Serial.println(F("[DIRECT BENCH] Connecting to provisioned peer; Internet unavailable"));
  else Serial.println(F("[DIRECT BENCH] Provisioning or DHCP configuration rejected"));
}
// Retry timing is owned by EsgConnectivity.

// How often to retry the saved network while disconnected. Deliberately
// not too aggressive — this device may sit disconnected for hours during
// a real power cut (running on an inverter while the router itself is
// down), so there's no benefit to hammering WiFi.begin() every few
// seconds; it just wastes power and floods the log.
// Bounded station retry with association/DHCP grace.

static void attemptConnect(const Settings &settings, bool waitAtBoot = false) {
  Serial.print(F("[WIFI] Attempting to connect to saved network: "));
  Serial.println(settings.wifiSSID);

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  const bool esgDhcpEnabled = WiFi.config(IPAddress(0,0,0,0), IPAddress(0,0,0,0), IPAddress(0,0,0,0));
  Serial.printf("[ESG-NET] DHCP configuration: %s\n", esgDhcpEnabled ? "OK" : "FAILED");
  // Disables the ESP8266's WiFi modem-sleep power-saving mode. With it
  // left at its default, the radio periodically powers its receiver down
  // between a router's DTIM beacons to save power — on some routers
  // (heavy traffic shaping, 2.4/5GHz band-steering, or just a busy
  // network), the ESP can miss enough beacons that it briefly believes
  // the router disconnected, even though nothing is actually wrong. This
  // is the most common real cause of a device flapping "unreachable" for
  // under a minute and then recovering on its own. WIFI_NONE_SLEEP trades
  // a small amount of extra power draw for a meaningfully more stable
  // connection — worth it for a security device that's mains-powered
  // anyway.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  EsgConnectivity::prepare(settings.wifiSSID);
  WiFi.setAutoReconnect(true);
  WiFi.begin(settings.wifiSSID, settings.wifiPassword);

  unsigned long startAttempt = millis();
  while (waitAtBoot && !EsgConnectivity::hasLease() &&
         (millis() - startAttempt) < WIFI_CONNECT_TIMEOUT_MS) {
    delay(300);
    Serial.print(F("."));
  }
  Serial.println();

  if (EsgConnectivity::hasLease()) {
    currentMode = MODE_STATION;
    Serial.print(F("[WIFI] Connected. IP address: "));
    Serial.println(WiFi.localIP());
  } else {
    currentMode = MODE_CONNECTING;
    Serial.println(F("[WIFI] Not connected yet — will keep retrying in the background (no auto-AP-mode)."));
  }

}

void begin(const Settings &settings) {
  if(Esg13Direct::enabled()){directStation();return;}
  recoveryAp = false;
  bool hasSavedCreds = (strlen(settings.wifiSSID) > 0);

  if (!hasSavedCreds) {
    Serial.println(F("[WIFI] No saved SSID — going straight to Access Point mode."));
    forceAccessPoint(true);
    return;
  }

  pendingWifiVerify = Esg18::flagExists("/esg-wifi-pending");
  if (pendingWifiVerify) pendingWifiStart = millis();

  attemptConnect(settings, false);
}

void retry(Settings &settings, bool safeRouterProbe, bool deliveryPending) {
  if (!pendingWifiVerify && !Esg13Direct::enabled() && currentMode!=MODE_ACCESS_POINT && settings.wifiSSID[0]) {
    const uint8_t *first=firstConfiguredKey(settings);
    if(!Esg14::active())selectedDirectKey=first;
    const uint32_t now=millis();
    if(first && Esg14::eligible(directKey()) && EsgRuntime::peerCount()==1) {
      if(Esg14::active()) {
        if(Esg14::probing()) {
          if(EsgConnectivity::hasLease() && WiFi.SSID()==settings.wifiSSID) {
            Esg14::active()=false;Esg14::probing()=false;routerLoss=Esg14Policy::Loss();currentMode=MODE_STATION;
            Serial.println(F("[HANDOVER] Router DHCP restored"));return;
          }
          if(deliveryPending || (probeFromLinked && !safeRouterProbe) || Esg14Policy::elapsed(now,routerProbeAt,Esg14Policy::probeWindowMs)) {
            Esg14::probing()=false;autoDirectAt=now;currentMode=MODE_CONNECTING;Esg14::directStation(directKey());
          }
          return;
        }
        const bool linked=Esg13Direct::linked(directKey());
        currentMode=linked?MODE_STATION:MODE_CONNECTING;
        if(!deliveryPending && Esg14Policy::probeAllowed(linked,safeRouterProbe,now,routerProbeAt)) {
          routerProbeAt=now;probeFromLinked=linked;Esg14::probing()=true;attemptConnect(settings,false);return;
        }
        if(!linked && Esg14Policy::elapsed(now,autoDirectAt,Esg14Policy::directRetryMs)) {
          autoDirectAt=now;Esg14::directStation(directKey());
        }
        return;
      }
      const bool routerLease=EsgConnectivity::hasLease() && WiFi.SSID()==settings.wifiSSID;
      if(routerLoss.due(now,routerLease) && !EsgConnectivity::state().scanning) {
        Esg14::active()=true;Esg14::probing()=false;autoDirectAt=routerProbeAt=now;currentMode=MODE_CONNECTING;
        Esg14::directStation(directKey());Serial.println(F("[HANDOVER] Router unavailable; private peer connection requested"));return;
      }
    } else if(Esg14::active()) {
      Esg14::active()=false;Esg14::probing()=false;attemptConnect(settings,false);return;
    }
  }
  if(Esg13Direct::enabled()) {
    if(EsgConnectivity::hasLease()) {
      if(currentMode==MODE_STATION && millis()-directLinkAt<250UL)return;
      directLinkAt=millis();
      if(Esg13Direct::linked(directKey())){currentMode=MODE_STATION;return;}
    }
    currentMode=MODE_CONNECTING;
    if(millis()-directAttemptAt>=15000UL)directStation();
    return;
  }
  if (currentMode == MODE_ACCESS_POINT) return; // manual override — never auto-leave this

  if (currentMode == MODE_STATION && !EsgConnectivity::hasLease()) {
    // Was connected, just dropped — fall through to retry logic below
    // rather than waiting a full retry interval to notice.
    currentMode = MODE_CONNECTING;
    Serial.println(F("[WIFI] Connection dropped — will retry."));
  }

  if (EsgConnectivity::hasLease()) {
    currentMode = MODE_STATION;
    if (pendingWifiVerify) {
      pendingWifiVerify = false;
      Esg18::flagClear("/esg-wifi-pending");
      Esg18::clearWifiBackup();
      Serial.println(F("[WIFI] New Wi-Fi credentials confirmed."));
    }
    return;
  }
  if (pendingWifiVerify && uint32_t(millis() - pendingWifiStart) >= 45000UL) {
    if (!safeRouterProbe || deliveryPending) return;
    Esg18::WifiBackup backup{};
    if (Esg18::readWifiBackup(backup)) {
      Esg17::LiveConfigGuard<Settings> guard(settings);
      if (guard.ready()) {
        memcpy(settings.wifiSSID, backup.ssid, sizeof(backup.ssid));
        memcpy(settings.wifiPassword, backup.password, sizeof(backup.password));
        if (Storage::save(settings)) {
          guard.commit();
          if (Esg18::clearWifiBackup()) {
            pendingWifiStart = millis();
            attemptConnect(settings, false);
            return;
          }
        }
      }
    }
    pendingWifiVerify = false;
    Esg18::flagClear("/esg-wifi-pending");
    Serial.println(F("[WIFI] Newly configured Wi-Fi failed — auto-returning to setup AP."));
    forceAccessPoint(true);
    return;
  }
  if (currentMode == MODE_STATION) return;

  if (strlen(settings.wifiSSID) == 0) return; // nothing to retry with

  if (!EsgConnectivity::shouldRetryStation()) return;

  Serial.println(F("[WIFI] Retrying connection..."));
  attemptConnect(settings);
}

bool markWifiPending(const char *previousSsid, const char *previousPassword) {
  return Esg18::stageWifi(previousSsid, previousPassword);
}

bool isRecoveryMode() { return currentMode == MODE_ACCESS_POINT && recoveryAp; }

void forceAccessPoint(bool recovery) {
  Esg14::active()=false;Esg14::probing()=false;routerLoss=Esg14Policy::Loss();
  if(Esg13Direct::enabled()){Serial.println(F("[DIRECT BENCH] Setup AP disabled; restore normal firmware for setup"));return;}
  Serial.println(F("[WIFI] Starting setup Access Point mode."));
  recoveryAp = recovery;
  pendingWifiVerify = false;
  Esg18::flagClear("/esg-wifi-pending");
  WiFi.persistent(false);
  WiFi.mode(WIFI_AP);
  const String setupSsid = String(WIFI_AP_SSID) + "-" + String(ESP.getChipId(), HEX);
  bool apOk = WiFi.softAP(setupSsid.c_str(), WIFI_AP_PASSWORD);
  if (apOk) EsgSetupCode::begin();

  currentMode = apOk ? MODE_ACCESS_POINT : MODE_CONNECTING;

  if (apOk) {
#if 1 && 1
    Serial.println(F("[SETUP] App claim available for 10 minutes on unconfigured device"));
#else
    Serial.println(F("[SETUP] Public build: private sketch required for pairing"));
#endif
    Serial.print(F("[WIFI] Access Point started. SSID: "));
    Serial.print(setupSsid);
    Serial.println();
    Serial.print(F("[WIFI] Connect to it, then browse to: "));
    Serial.println(WiFi.softAPIP());
  } else {
    Serial.println(F("[WIFI] ERROR: Failed to start Access Point. Device is unreachable over WiFi."));
  }
}

bool isConnected() {
  if(Esg14::active())return !Esg14::probing() && Esg13Direct::linked(directKey());
  if(Esg13Direct::enabled())return currentMode==MODE_STATION && EsgConnectivity::hasLease();
  return (currentMode == MODE_STATION) && (EsgConnectivity::hasLease());
}

Mode getMode() {
  return currentMode;
}

String getIPAddress() {
  if(Esg14::active())return String(); // no app/dashboard address on private direct link
  if (currentMode == MODE_STATION) {
    return WiFi.localIP().toString();
  } else if (currentMode == MODE_ACCESS_POINT) {
    return WiFi.softAPIP().toString();
  }
  return ""; // MODE_CONNECTING — nothing to show yet
}

int getRSSI() {
  if (currentMode == MODE_STATION) {
    return WiFi.RSSI();
  }
  return 0;
}

String getMacAddress() { return WiFi.macAddress(); }
int getChannel() { return WiFi.channel(); }

} // namespace WiFiManager
