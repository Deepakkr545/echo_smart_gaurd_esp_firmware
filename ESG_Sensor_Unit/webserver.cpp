#include "esg_part14_auto.h"
#include "esg_alarm_policy.h"
#include "esg_live_config_guard.h"
#include "esg_connectivity.h"
#include "esg_part06_web_policy.h"
#include "webserver.h"
#include "esg_setup_code.h"
#include "esg_family_access.h"
#include "config.h"
#include "sensor.h"
#include "alarm.h"
#include "wifi.h"
#include "calibration.h"
#include "notify.h"
#include "stats.h"
#include <ESP8266WebServer.h>
#include <time.h>

#if 1
#include "esg_identity_protocol.h"
#endif
#if 1
#include <ESP8266WebServerSecure.h>
#include <WiFiUdp.h>
#include "esg_identity_store.h"
static BearSSL::ESP8266WebServerSecure httpServer(443);
// Four bounded session slots (100 bytes each); reduce app/peer session eviction.
static BearSSL::ServerSessions esgLanTlsSessions(4);
static void esgLanHint(bool ap) {
  static unsigned long lastSent = 0;
  if (ap || WiFi.status() != WL_CONNECTED || millis() - lastSent < 3000UL ||
      ESP.getFreeHeap() < 14000UL) return;
  const IPAddress ip = WiFi.localIP(), mask = WiFi.subnetMask();
  const uint32_t addr = static_cast<uint32_t>(ip), netmask = static_cast<uint32_t>(mask);
  if (!addr || !netmask || netmask == 0xffffffffUL) return;
  lastSent = millis();
  const IPAddress broadcast(addr | ~netmask);
  WiFiUDP udp;
  static const char hint[] = "ESG-LAN-HINT";
  if (udp.beginPacket(broadcast, 42174)) {
    udp.write(reinterpret_cast<const uint8_t*>(hint), sizeof(hint) - 1);
    udp.endPacket();
  }
  udp.stop();
}
#else
static ESP8266WebServer httpServer(80);
#endif
#if 1 && __has_include("esg_ota_public_key.h")
#define ESG_MAINTENANCE_ROLE "sensor"
#include "esg_maintenance_ota.h"
#endif
static Settings *gSettings = nullptr;
static bool *gArmed = nullptr;
static bool *gArmedByNightMode = nullptr;
static float *gLastDistanceCm = nullptr;
static bool *gEStopActive = nullptr;
static unsigned long *gEStopStartMillis = nullptr;
static unsigned long *gMuteStartMillis = nullptr;

static const char SETUP_HTML[] PROGMEM = R"SETUPPAGE(<!doctype html><html><head><meta name="viewport" content="width=device-width,initial-scale=1"><title>Echo Smart Guard setup</title></head><body style="font:16px system-ui;padding:24px;background:#10191b;color:#e3eeeb"><h1>Echo Smart Guard</h1><p>Open the ESG Android app and choose Set up a new device. Select the device in the app and follow Wi-Fi setup. This page does not accept Wi-Fi passwords.</p></body></html>)SETUPPAGE";


static const uint8_t ESG_DASHBOARD_GZIP[] PROGMEM = {
  0x1f, 0x8b, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0xff, 0xad, 0x5a, 0xfd, 0x72, 0x9b, 0x48,
  0x12, 0xff, 0xdf, 0x4f, 0x41, 0x94, 0xbd, 0x20, 0x5d, 0x04, 0x16, 0x8a, 0xe5, 0xb5, 0x91, 0xe5,
  0x54, 0x36, 0x4e, 0x76, 0x55, 0xe5, 0x78, 0x53, 0xb1, 0xb3, 0xbb, 0x75, 0x5b, 0x5b, 0x5b, 0x23,
  0x18, 0x24, 0x36, 0x08, 0x38, 0x18, 0x2c, 0x3b, 0xb2, 0xab, 0xee, 0x59, 0xee, 0xd1, 0xee, 0x49,
  0xee, 0xd7, 0x33, 0x80, 0x10, 0x42, 0xb1, 0x9c, 0x4d, 0x3e, 0x24, 0x98, 0x8f, 0xfe, 0xf8, 0x4d,
  0x77, 0x4f, 0xf7, 0x8c, 0x4e, 0x9e, 0xb8, 0x91, 0x23, 0x6e, 0x63, 0xae, 0xcd, 0xc4, 0x3c, 0x38,
  0x3d, 0xa1, 0x4f, 0x2d, 0x60, 0xe1, 0x74, 0xd4, 0xe2, 0x61, 0x0b, 0xef, 0x9c, 0xb9, 0xa7, 0x27,
  0x73, 0x2e, 0x98, 0xe6, 0xcc, 0x58, 0x92, 0x72, 0x31, 0x6a, 0x65, 0xc2, 0x33, 0x8e, 0x5a, 0x79,
  0x6b, 0xc8, 0xe6, 0x7c, 0xd4, 0xba, 0xf6, 0xf9, 0x22, 0x8e, 0x12, 0xd1, 0xd2, 0x9c, 0x28, 0x14,
  0x3c, 0xc4, 0xa8, 0x85, 0xef, 0x8a, 0xd9, 0xc8, 0xe5, 0xd7, 0xbe, 0xc3, 0x0d, 0xf9, 0xd2, 0xf5,
  0x43, 0x5f, 0xf8, 0x2c, 0x30, 0x52, 0x87, 0x05, 0x7c, 0x64, 0x81, 0x84, 0xf0, 0x45, 0xc0, 0x4f,
  0xdf, 0x5c, 0xfe, 0xa8, 0x5d, 0xf2, 0x30, 0x8d, 0x12, 0xed, 0x23, 0x86, 0x9c, 0xec, 0xab, 0xe6,
  0x93, 0x54, 0xdc, 0xe2, 0x6b, 0xcf, 0x4e, 0xa2, 0x48, 0x2c, 0x0d, 0x63, 0x32, 0xb5, 0x9f, 0xf6,
  0x06, 0x3d, 0xa7, 0xc7, 0x86, 0x86, 0xe1, 0xb0, 0xc4, 0xc5, 0xab, 0x6b, 0x1d, 0x5b, 0x87, 0x78,
  0x9d, 0xe0, 0xc5, 0x62, 0x7d, 0xaf, 0x7f, 0x8c, 0x17, 0x71, 0x63, 0x3f, 0xe5, 0x8e, 0x37, 0xf0,
  0x2c, 0xbc, 0xcc, 0x33, 0x61, 0x3f, 0xfd, 0xde, 0x39, 0x66, 0xc7, 0x3d, 0xbc, 0xf1, 0x39, 0xc6,
  0xf5, 0x26, 0xc7, 0x47, 0xd4, 0x95, 0x70, 0xcc, 0xe2, 0xde, 0x01, 0xfe, 0xe0, 0x8d, 0xcd, 0x27,
  0xf6, 0x53, 0x6f, 0x70, 0xcc, 0x7b, 0x93, 0xfb, 0xbd, 0x7f, 0x2e, 0x27, 0xd1, 0x8d, 0x91, 0xfa,
  0x9f, 0xfd, 0x70, 0x6a, 0x4f, 0xa2, 0xc4, 0xe5, 0x89, 0x81, 0x96, 0xe1, 0x9c, 0x25, 0x53, 0x3f,
  0xb4, 0x7b, 0xc3, 0x98, 0xb9, 0x2e, 0xf5, 0xf5, 0xee, 0xf7, 0x26, 0x91, 0x7b, 0xbb, 0xf4, 0xa0,
  0xb7, 0xe1, 0xb1, 0xb9, 0x1f, 0xdc, 0xda, 0xe9, 0x6d, 0x2a, 0xf8, 0xdc, 0xc8, 0xfc, 0xae, 0xc1,
  0xe2, 0x38, 0xe0, 0x86, 0x6a, 0xe8, 0x5e, 0xf2, 0x69, 0xc4, 0xb5, 0x8f, 0xe3, 0xee, 0x87, 0x68,
  0x12, 0x89, 0xa8, 0x9b, 0xb2, 0x30, 0x35, 0x52, 0x9e, 0xf8, 0xde, 0x70, 0xc2, 0x9c, 0x4f, 0xd3,
  0x24, 0xca, 0x42, 0xd7, 0xbe, 0x66, 0x49, 0x9b, 0x94, 0xed, 0x0c, 0x9d, 0x28, 0x88, 0x92, 0xfc,
  0x5d, 0xdc, 0x74, 0x86, 0x81, 0x1f, 0x72, 0x63, 0xc6, 0xfd, 0xe9, 0x4c, 0xd8, 0x96, 0x79, 0x30,
  0x28, 0x85, 0xb0, 0x0e, 0x63, 0x12, 0xed, 0x46, 0xe1, 0x6c, 0x1f, 0x1f, 0xf6, 0xe2, 0x95, 0xa8,
  0x1a, 0xcb, 0x44, 0x74, 0xbf, 0x47, 0x2b, 0xc9, 0x93, 0xa5, 0xeb, 0xa7, 0x71, 0xc0, 0x6e, 0x6d,
  0x2f, 0xe0, 0x37, 0x43, 0x16, 0xf8, 0xd3, 0xd0, 0xf0, 0x21, 0x5b, 0x6a, 0x3b, 0x58, 0x35, 0x9e,
  0x0c, 0xff, 0xca, 0x52, 0xe1, 0x7b, 0xb7, 0x46, 0xbe, 0x8e, 0x76, 0x1a, 0x33, 0xac, 0xdf, 0x84,
  0x8b, 0x05, 0xe7, 0xe1, 0x70, 0xca, 0x62, 0xdb, 0xea, 0x97, 0xc4, 0x01, 0x89, 0x10, 0xd1, 0x5c,
  0xf1, 0x2f, 0x85, 0x39, 0x88, 0x6f, 0x34, 0xd9, 0xb2, 0xa1, 0x14, 0x2d, 0x5a, 0x67, 0xa8, 0xe0,
  0xb4, 0x2d, 0x0c, 0x4b, 0xa3, 0xc0, 0x77, 0xb5, 0x5c, 0xe3, 0xb2, 0xcb, 0x48, 0x98, 0xeb, 0x67,
  0xa9, 0x24, 0x7b, 0xbf, 0x67, 0x4e, 0x12, 0x16, 0xba, 0x0f, 0x0a, 0x2e, 0x45, 0xeb, 0xc9, 0x09,
  0x2e, 0xcc, 0x45, 0x21, 0x41, 0x0d, 0xc3, 0x02, 0x31, 0x7a, 0x5e, 0x67, 0x30, 0xe8, 0xfd, 0x63,
  0x53, 0x48, 0x3e, 0x27, 0x39, 0xb0, 0xf8, 0x33, 0xe6, 0x46, 0x0b, 0xe0, 0xd7, 0xd3, 0x68, 0xaa,
  0x56, 0xf6, 0x2a, 0x0e, 0x66, 0xe4, 0x79, 0xcb, 0x8d, 0xc9, 0xb0, 0xb6, 0xb5, 0xd9, 0x61, 0x14,
  0xf2, 0x7c, 0x3c, 0x0b, 0x36, 0x87, 0xc3, 0x02, 0x37, 0x99, 0xf5, 0x4b, 0x66, 0xd4, 0x8d, 0x95,
  0xb3, 0x94, 0x75, 0xc1, 0x1a, 0xb9, 0x6d, 0x7d, 0x0f, 0x2d, 0xe4, 0xeb, 0x42, 0xa9, 0xf5, 0x7d,
  0xaf, 0x37, 0x0c, 0xb8, 0x00, 0x04, 0x06, 0xad, 0x15, 0xad, 0x80, 0x61, 0xf6, 0x25, 0x0e, 0x69,
  0x36, 0xa9, 0xce, 0xa4, 0x75, 0xab, 0x9a, 0x14, 0xc9, 0x8a, 0x51, 0xb1, 0x1f, 0x04, 0xd5, 0x61,
  0x56, 0x03, 0x83, 0x62, 0x6d, 0xe5, 0xd2, 0x6e, 0xe2, 0x78, 0x7c, 0xbc, 0xbe, 0xda, 0xc9, 0x74,
  0xc2, 0xda, 0xd6, 0x61, 0xd7, 0x3a, 0x1a, 0x74, 0xad, 0xfe, 0x71, 0xd7, 0xb4, 0x0e, 0xd6, 0xad,
  0x59, 0x61, 0x5c, 0x33, 0x83, 0x8d, 0x59, 0x2f, 0x3a, 0xc3, 0xc5, 0x0c, 0x8b, 0x2c, 0x15, 0xe3,
  0xc0, 0x72, 0x91, 0xb0, 0x38, 0x97, 0xb8, 0x06, 0xa7, 0x9c, 0xdb, 0x7f, 0x71, 0xdc, 0x3d, 0x3c,
  0xa2, 0x7f, 0xa6, 0x75, 0x58, 0x30, 0x7c, 0xea, 0x39, 0x6c, 0xc0, 0x06, 0x85, 0xc4, 0xaa, 0xb1,
  0x3e, 0xfc, 0xa0, 0x00, 0xc2, 0x5c, 0x84, 0x9b, 0x64, 0x0f, 0x20, 0xcf, 0xe0, 0xa8, 0x6b, 0x59,
  0xa0, 0x3b, 0xa8, 0xd0, 0x75, 0x5f, 0x1c, 0xb8, 0x4d, 0x74, 0x2b, 0xe3, 0x5f, 0x0c, 0x88, 0xf2,
  0x34, 0xf1, 0x57, 0x06, 0x4c, 0x2f, 0x43, 0xfa, 0x30, 0x60, 0xbe, 0x68, 0x81, 0x7e, 0x98, 0x9c,
  0xcd, 0xc3, 0xd4, 0x4e, 0x78, 0xcc, 0x99, 0x68, 0x93, 0xc3, 0x1a, 0x9e, 0x2f, 0xba, 0x73, 0x3f,
  0x84, 0x57, 0xb7, 0xfb, 0xc7, 0x80, 0xbc, 0x6b, 0x79, 0x49, 0xa7, 0x53, 0x7a, 0x20, 0xa8, 0x92,
  0x37, 0x2d, 0xbf, 0x85, 0x8f, 0xad, 0xc5, 0x91, 0x9c, 0xb0, 0x36, 0xeb, 0x57, 0x8d, 0xe2, 0x05,
  0x46, 0x09, 0x7e, 0x23, 0x0c, 0x01, 0x67, 0x4c, 0xbd, 0x28, 0x99, 0xdb, 0x59, 0x1c, 0xf3, 0xc4,
  0x61, 0x29, 0xaf, 0x9b, 0x9f, 0xf9, 0x7d, 0x83, 0xa1, 0xd5, 0x23, 0x46, 0x6e, 0xa1, 0x82, 0x89,
  0xf4, 0x11, 0xc8, 0xf4, 0x25, 0x0a, 0xa5, 0xaf, 0x6f, 0x27, 0xba, 0xb9, 0x88, 0x83, 0x41, 0xb7,
  0xf8, 0x6f, 0xf6, 0xfa, 0x8f, 0x41, 0xa8, 0x5f, 0x45, 0x88, 0x22, 0x41, 0x85, 0x8f, 0x66, 0x7e,
  0xaa, 0xfb, 0x4e, 0x83, 0x8b, 0xa9, 0x91, 0xd7, 0xd5, 0x91, 0x47, 0x0d, 0x5e, 0x26, 0xdf, 0x31,
  0xd1, 0x67, 0xf8, 0x0e, 0xb3, 0x39, 0x76, 0x06, 0xc7, 0x16, 0x6c, 0x92, 0x05, 0x2c, 0xa1, 0xf7,
  0xb4, 0xd0, 0x57, 0x44, 0xb1, 0xad, 0x64, 0x48, 0xa2, 0xc5, 0x7a, 0x64, 0xa4, 0x0f, 0x83, 0xfc,
  0xc4, 0xa6, 0x0f, 0x89, 0xd4, 0x11, 0x8d, 0x9c, 0x64, 0x80, 0x28, 0x5c, 0x52, 0xb7, 0x6d, 0x69,
  0xf8, 0x2b, 0xf1, 0xdb, 0x50, 0xab, 0xae, 0xfb, 0xca, 0xd7, 0x9b, 0x91, 0x5a, 0xa1, 0xfc, 0xd4,
  0x7a, 0xd1, 0x3f, 0xb0, 0xbc, 0x8d, 0x4d, 0xab, 0x66, 0x44, 0x55, 0x9d, 0x0f, 0xa1, 0xb3, 0x93,
  0x25, 0xd8, 0xf7, 0xed, 0x38, 0xf2, 0x65, 0x14, 0x97, 0xe6, 0x85, 0x2c, 0x21, 0x0a, 0x6d, 0xf8,
  0x5a, 0x5a, 0xc8, 0x6d, 0xcf, 0xa2, 0x6b, 0x6c, 0x5e, 0x6b, 0xbe, 0x56, 0x89, 0xc7, 0x6a, 0x90,
  0x19, 0x27, 0xfe, 0xb2, 0x31, 0x9c, 0xe7, 0x1e, 0xdb, 0x7b, 0xd1, 0xef, 0x21, 0x5b, 0x78, 0x80,
  0x8a, 0xcb, 0xc2, 0x2f, 0x46, 0x96, 0xc1, 0xe3, 0x23, 0x8b, 0x37, 0x6d, 0x58, 0x24, 0xd7, 0x4f,
  0xb8, 0x23, 0x35, 0x55, 0x46, 0x5e, 0xac, 0x55, 0xdd, 0xa8, 0xe5, 0x9e, 0x16, 0xb0, 0x09, 0x0f,
  0x1e, 0x0a, 0xe6, 0xc3, 0x1d, 0x99, 0x1c, 0x10, 0x45, 0x3f, 0x8c, 0x33, 0xd1, 0x4d, 0x79, 0x80,
  0xfe, 0x72, 0xb7, 0xc4, 0x7e, 0x58, 0x98, 0xc4, 0x31, 0x59, 0x84, 0xf5, 0xb7, 0x2c, 0xa2, 0x77,
  0x64, 0xf5, 0x7b, 0x0f, 0x59, 0x44, 0x2e, 0x89, 0xed, 0x45, 0x4e, 0x96, 0x2e, 0xa3, 0x4c, 0x50,
  0x96, 0x23, 0xf7, 0xcd, 0xad, 0x0b, 0x65, 0x8a, 0x88, 0xa5, 0x62, 0x19, 0x47, 0xb9, 0xa5, 0x78,
  0xfe, 0x0d, 0xa7, 0x40, 0xbc, 0xca, 0x45, 0x02, 0xee, 0x09, 0xb9, 0xbb, 0xaf, 0xc2, 0x95, 0x7c,
  0xa2, 0x98, 0xf2, 0x5b, 0xdb, 0x40, 0x4f, 0xcd, 0x76, 0x7b, 0xb0, 0x5d, 0xbe, 0x4d, 0xaf, 0x95,
  0x09, 0xad, 0x94, 0x58, 0xf7, 0x9c, 0xc3, 0x4d, 0x9c, 0xfa, 0x85, 0xb1, 0x6f, 0xb7, 0xfd, 0x62,
  0xb9, 0xa4, 0xb2, 0x9f, 0x0d, 0x3f, 0x74, 0xe1, 0x9c, 0xc7, 0xc7, 0xeb, 0x09, 0x01, 0x2c, 0x42,
  0xeb, 0xd3, 0xbe, 0x2b, 0x2d, 0xab, 0xd7, 0xa5, 0xbf, 0xe6, 0xa0, 0x44, 0xc1, 0x4c, 0x67, 0x95,
  0x10, 0x30, 0x09, 0x22, 0xe7, 0xd3, 0xfd, 0xde, 0xc9, 0xbe, 0x4a, 0x9d, 0x4f, 0xf6, 0x55, 0xfe,
  0x4e, 0x19, 0xea, 0xe9, 0xde, 0x89, 0x4a, 0x01, 0x4f, 0xf7, 0x34, 0xed, 0xc4, 0xf5, 0xaf, 0x35,
  0x27, 0x60, 0x69, 0x3a, 0x6a, 0xc9, 0xf4, 0x0a, 0xb9, 0x38, 0xc2, 0x77, 0xa8, 0xf9, 0xee, 0xa8,
  0x85, 0x64, 0xa5, 0x55, 0x74, 0xd2, 0x33, 0xc8, 0x50, 0xdf, 0x29, 0x4d, 0x42, 0x45, 0x60, 0xa9,
  0x41, 0x94, 0xf8, 0xb7, 0x36, 0x53, 0xf7, 0x99, 0x25, 0xc7, 0xa9, 0x31, 0x54, 0x21, 0x94, 0xa4,
  0x90, 0x8d, 0xb4, 0x4e, 0x5f, 0x47, 0x61, 0x48, 0x06, 0x19, 0x4e, 0x4d, 0xd3, 0x3c, 0xd9, 0x97,
  0x14, 0x2b, 0x9f, 0x24, 0x5a, 0x29, 0x07, 0x45, 0x4d, 0xfe, 0x1e, 0x9b, 0x72, 0x49, 0x82, 0x76,
  0xe8, 0xd6, 0xe9, 0xf9, 0xcf, 0xaf, 0xce, 0xc6, 0x17, 0x3f, 0xe6, 0x52, 0xed, 0x29, 0x25, 0x49,
  0xaf, 0xaa, 0x56, 0xb4, 0x8d, 0xb4, 0x14, 0x3d, 0xe5, 0x00, 0x45, 0x07, 0x6d, 0x6e, 0xb2, 0x03,
  0x5d, 0xb3, 0xfe, 0xe9, 0xb9, 0x7f, 0xcd, 0xb5, 0x2b, 0x78, 0x01, 0x64, 0x4d, 0x6e, 0xb5, 0x67,
  0x1a, 0x24, 0x14, 0x49, 0x14, 0x80, 0x6a, 0x3f, 0x1f, 0x55, 0xa1, 0x2a, 0xf7, 0xab, 0x7c, 0xf6,
  0x66, 0x4f, 0xeb, 0xb4, 0xda, 0xf2, 0xa9, 0x75, 0x7a, 0xe6, 0xa3, 0x39, 0x74, 0x78, 0xae, 0x62,
  0x89, 0x0b, 0x9a, 0x4b, 0x9d, 0xae, 0x5b, 0xa7, 0x86, 0xa1, 0x39, 0xf3, 0x1a, 0x0c, 0x3b, 0xd1,
  0xbf, 0x4a, 0xfc, 0xe9, 0x94, 0x27, 0xda, 0xbf, 0x60, 0x40, 0x35, 0x1e, 0x02, 0x5d, 0xbf, 0x7c,
  0x13, 0x26, 0xef, 0x22, 0xb7, 0x4e, 0x7c, 0x8e, 0xa6, 0x1a, 0xf1, 0xaf, 0xa1, 0xfc, 0x43, 0xf6,
  0xf9, 0x33, 0xa4, 0x3f, 0xf7, 0xc3, 0x4f, 0x35, 0x06, 0x93, 0xec, 0xf3, 0x43, 0xf4, 0xab, 0x8f,
  0x15, 0xb2, 0xd8, 0x10, 0x57, 0xeb, 0xa3, 0x22, 0x7a, 0x69, 0x3d, 0x89, 0xdf, 0xd2, 0xa2, 0xd0,
  0x09, 0x7c, 0xe7, 0x13, 0xec, 0x60, 0xee, 0xb6, 0xf5, 0x7d, 0x96, 0xcc, 0xf5, 0x4e, 0xeb, 0xf4,
  0x55, 0x02, 0x68, 0xd4, 0xe8, 0xfa, 0xe4, 0xda, 0x04, 0xac, 0x5d, 0x3e, 0xe7, 0x4c, 0x3e, 0xed,
  0x38, 0x4d, 0xf0, 0x54, 0xd0, 0xa4, 0x2b, 0x7c, 0xef, 0x38, 0x05, 0x45, 0xb2, 0x0f, 0xdf, 0x14,
  0x9c, 0xe6, 0xbd, 0x2e, 0x5e, 0x1e, 0x9c, 0x2c, 0xa2, 0xe9, 0x05, 0x45, 0x98, 0x36, 0x66, 0xc9,
  0x07, 0x4d, 0x2d, 0xe0, 0xc3, 0xd3, 0xde, 0x65, 0x82, 0xd3, 0x2c, 0xfa, 0xd6, 0x5e, 0x05, 0x3c,
  0x11, 0xe9, 0x2e, 0xd3, 0xb0, 0x8a, 0x34, 0xeb, 0x2a, 0x9a, 0x4e, 0x03, 0xae, 0xa9, 0x35, 0xdd,
  0x36, 0xaf, 0x88, 0x2a, 0x2c, 0xdc, 0x58, 0x09, 0x00, 0x13, 0xc5, 0xfb, 0x42, 0x52, 0x21, 0x8d,
  0xdf, 0x20, 0xfd, 0x99, 0xf2, 0xd0, 0xb9, 0xd5, 0x2e, 0xd1, 0xb1, 0x4e, 0x70, 0x15, 0x2c, 0xf6,
  0x73, 0xef, 0xde, 0xc1, 0xd3, 0xcf, 0xb8, 0xc8, 0xfb, 0x9f, 0xe5, 0x52, 0x6a, 0x57, 0x3e, 0x32,
  0xec, 0x69, 0xb3, 0xab, 0x7b, 0xd3, 0x95, 0x1d, 0xc9, 0xdd, 0xb7, 0xf4, 0xb6, 0xc2, 0xab, 0xb5,
  0xb6, 0x33, 0xef, 0x9c, 0xc8, 0xdd, 0xab, 0x74, 0xb9, 0x31, 0x14, 0xa3, 0xe3, 0x94, 0x51, 0x0b,
  0xf9, 0xda, 0x84, 0x27, 0x2d, 0x0d, 0x95, 0x7f, 0x3c, 0x6a, 0xf5, 0xcc, 0x41, 0x4b, 0x03, 0xb3,
  0x51, 0xab, 0xdf, 0x33, 0x2d, 0x3c, 0xb2, 0x9b, 0x51, 0xeb, 0x60, 0xd0, 0x6b, 0x69, 0x88, 0xdb,
  0x0e, 0x9f, 0x45, 0x01, 0x22, 0x18, 0xce, 0x5c, 0xcc, 0xa9, 0x89, 0x3c, 0xac, 0x47, 0x31, 0x57,
  0x31, 0xdd, 0xc5, 0x94, 0x53, 0x76, 0xcd, 0x49, 0x38, 0x5a, 0x86, 0x4b, 0x46, 0xf1, 0x4c, 0x49,
  0xba, 0x05, 0xb4, 0x0d, 0x3d, 0x35, 0xb9, 0x5b, 0xc0, 0xad, 0x57, 0xd9, 0x25, 0x6d, 0x5f, 0x8d,
  0x71, 0xae, 0xea, 0x5f, 0x05, 0x32, 0xc5, 0x7c, 0x95, 0x5c, 0x42, 0x86, 0x19, 0x8e, 0x82, 0xb4,
  0x76, 0x5a, 0x05, 0x67, 0x22, 0x1b, 0xeb, 0xe0, 0x48, 0x44, 0x0a, 0x38, 0x48, 0x6f, 0xec, 0xb8,
  0x41, 0x86, 0x01, 0x83, 0x0d, 0x04, 0xb6, 0x31, 0x3b, 0x8f, 0xc2, 0x69, 0x9d, 0x17, 0xb5, 0x7d,
  0x91, 0xd5, 0x8b, 0xde, 0x8a, 0x95, 0xd5, 0xdb, 0x99, 0xd7, 0xd5, 0x2c, 0xe1, 0x29, 0xad, 0x55,
  0x9d, 0x21, 0x3a, 0x1a, 0xf9, 0xf5, 0x73, 0x7e, 0x87, 0x5f, 0xe6, 0xb7, 0x35, 0x6c, 0xee, 0x8e,
  0xf6, 0x7b, 0x46, 0x35, 0x58, 0xa8, 0xb5, 0x2d, 0xe3, 0x60, 0x1d, 0xf7, 0xf8, 0x8b, 0x48, 0x1c,
  0xac, 0xe4, 0x7a, 0x1c, 0xe4, 0x5b, 0x19, 0x9e, 0xef, 0xca, 0xb0, 0xff, 0x00, 0x0e, 0xf5, 0x58,
  0x43, 0x66, 0x0e, 0xc7, 0x85, 0xd3, 0xf2, 0xb4, 0x34, 0xf5, 0x35, 0x4f, 0x4e, 0xbf, 0x41, 0x98,
  0xa0, 0xdd, 0x88, 0xbb, 0x39, 0xdd, 0x14, 0xb1, 0xe2, 0x3d, 0xc7, 0xf7, 0xae, 0x31, 0x22, 0x17,
  0x67, 0xfc, 0x3e, 0x45, 0x74, 0x88, 0xe6, 0x73, 0xa6, 0xa5, 0x3c, 0x66, 0x14, 0xb8, 0xdd, 0x35,
  0x90, 0xb2, 0xcf, 0xe3, 0x38, 0xad, 0x39, 0xbf, 0x75, 0xdc, 0xc7, 0xb9, 0xc5, 0x91, 0x69, 0x99,
  0x83, 0xed, 0x01, 0xa0, 0x8e, 0x06, 0xc8, 0xd4, 0xb1, 0x00, 0xf3, 0x8d, 0xf8, 0xab, 0x68, 0x5d,
  0xfa, 0x13, 0x64, 0xd7, 0xd3, 0x22, 0x63, 0x7b, 0x48, 0xca, 0xd4, 0x9f, 0x7c, 0x51, 0x4a, 0x6b,
  0x37, 0x29, 0xc1, 0x75, 0x25, 0x63, 0x2e, 0x42, 0xfa, 0x4d, 0x02, 0x3a, 0x9d, 0x2d, 0x77, 0xb5,
  0x5f, 0x7d, 0xe3, 0xad, 0x8f, 0x85, 0xba, 0xe4, 0x28, 0x26, 0x7d, 0x71, 0xfb, 0xf0, 0x5a, 0x3d,
  0xd2, 0xc3, 0x2e, 0x90, 0xea, 0x56, 0x60, 0xc1, 0x99, 0x36, 0xb5, 0xd4, 0x70, 0x79, 0x9b, 0x20,
  0x71, 0xd4, 0xce, 0x22, 0xe0, 0xaa, 0xe0, 0xdd, 0xd9, 0x9d, 0xc6, 0x67, 0xeb, 0xc4, 0xc7, 0x6e,
  0x8d, 0xb4, 0x52, 0x54, 0x1b, 0x9f, 0x7d, 0x85, 0xc3, 0x60, 0x6e, 0x89, 0xfd, 0xd8, 0xc5, 0x51,
  0xa9, 0x04, 0xa8, 0x66, 0x1d, 0x8f, 0xc4, 0x43, 0x01, 0x7e, 0x79, 0xb9, 0x26, 0xf8, 0xe2, 0x32,
  0xf5, 0xeb, 0x82, 0xf7, 0xcd, 0x83, 0x1f, 0x7f, 0xfa, 0x2c, 0x47, 0xee, 0x8c, 0x86, 0x22, 0xfe,
  0x1e, 0xc2, 0x2c, 0x50, 0x50, 0x55, 0x19, 0x50, 0x5b, 0x11, 0x5a, 0xe2, 0xbc, 0xbf, 0xc6, 0xb0,
  0x98, 0xf6, 0x15, 0x40, 0xfd, 0xea, 0x7b, 0x3e, 0x21, 0xf5, 0x31, 0x76, 0xe1, 0x07, 0xca, 0xa8,
  0xfe, 0x2e, 0x50, 0xe7, 0x11, 0xf6, 0x53, 0xed, 0x23, 0x8e, 0xf8, 0x2b, 0x7a, 0x30, 0x7a, 0xaf,
  0xc9, 0xcd, 0x5c, 0x84, 0xaf, 0x9d, 0x21, 0xba, 0xe0, 0x8b, 0x12, 0x20, 0xc4, 0xdf, 0xfe, 0xf3,
  0xaa, 0xd3, 0xb2, 0x1d, 0x60, 0x7a, 0x07, 0xa9, 0xac, 0xbe, 0xba, 0xd1, 0xf9, 0x0a, 0xa8, 0x5e,
  0x65, 0x62, 0x56, 0x81, 0x4a, 0x6a, 0xf9, 0x77, 0xa1, 0xa2, 0x12, 0x6c, 0x9a, 0xb0, 0xb9, 0xf6,
  0x43, 0x24, 0xb4, 0xab, 0xe8, 0x13, 0x0f, 0xab, 0x99, 0x15, 0x1a, 0x6a, 0x2a, 0xd0, 0x30, 0x41,
  0xc3, 0x76, 0x46, 0xed, 0xf5, 0x0c, 0x87, 0x70, 0x6b, 0x26, 0x2b, 0xa8, 0xa9, 0x46, 0x37, 0x1f,
  0xf5, 0xd5, 0x5b, 0x74, 0x13, 0x5e, 0x57, 0x95, 0xcc, 0x2c, 0x57, 0xb3, 0x0e, 0xd7, 0x4e, 0x29,
  0x72, 0xc2, 0xe7, 0x38, 0x06, 0x13, 0x39, 0x09, 0x4a, 0x92, 0x3f, 0xc8, 0x96, 0xad, 0x54, 0xbf,
  0x28, 0x74, 0x43, 0xd6, 0x77, 0x58, 0x49, 0xfa, 0xb6, 0xd6, 0x25, 0x48, 0x81, 0x04, 0x4b, 0x84,
  0x62, 0x2f, 0x1f, 0x1f, 0xa9, 0x8c, 0xef, 0x61, 0xd3, 0x09, 0x3d, 0x3f, 0x99, 0xb7, 0xf5, 0xb7,
  0xcc, 0x11, 0x11, 0xea, 0x6e, 0x10, 0xe5, 0x42, 0x53, 0xb7, 0x85, 0x2f, 0xf5, 0x4e, 0x47, 0xb1,
  0xf2, 0x54, 0xaf, 0xec, 0x24, 0x7e, 0xc5, 0xe8, 0x0f, 0xd4, 0xf0, 0x05, 0x65, 0x9b, 0xb6, 0x93,
  0xbc, 0x6d, 0x55, 0x20, 0xd3, 0xe9, 0x49, 0x59, 0x63, 0xaa, 0xb7, 0xa2, 0xbe, 0x3c, 0x49, 0x9d,
  0xc4, 0x8f, 0xc5, 0xe9, 0x1e, 0x4e, 0xb6, 0x01, 0xd3, 0x68, 0x79, 0x3f, 0xdc, 0x83, 0xc8, 0xa9,
  0xd0, 0xbe, 0x1b, 0x61, 0xee, 0x29, 0xee, 0x4c, 0x71, 0x3a, 0x1b, 0x0a, 0x73, 0xca, 0xc5, 0x1b,
  0x3a, 0x3a, 0x08, 0xc5, 0x0f, 0xb7, 0x63, 0xb7, 0xed, 0xe3, 0x00, 0x6c, 0xcf, 0xcb, 0x42, 0xb5,
  0x6b, 0x49, 0x9a, 0xed, 0x79, 0x67, 0xa9, 0xa6, 0x8a, 0xd1, 0x77, 0x6d, 0x5d, 0xb6, 0xe9, 0x9d,
  0xa1, 0x30, 0xe9, 0x34, 0xfd, 0x75, 0x7e, 0x59, 0x3a, 0xc7, 0xbb, 0x14, 0xe4, 0x1c, 0xa5, 0x85,
  0x89, 0x93, 0xa5, 0xb6, 0x4e, 0xc7, 0x3a, 0x18, 0xe7, 0x04, 0x9c, 0x25, 0x94, 0xf1, 0xe0, 0x60,
  0xac, 0x2d, 0xcc, 0x3f, 0x05, 0x4d, 0xfd, 0x53, 0x8c, 0xa0, 0x7f, 0xd1, 0xda, 0xee, 0x8c, 0x4e,
  0xab, 0xd3, 0x95, 0x95, 0x14, 0x14, 0xba, 0x7d, 0xe4, 0x9e, 0x9d, 0xe1, 0xfd, 0x1e, 0x4b, 0x6f,
  0x43, 0x47, 0x2b, 0x85, 0xc3, 0xe1, 0x99, 0x68, 0xc7, 0x5d, 0x3a, 0x19, 0xea, 0x2c, 0x81, 0x94,
  0x92, 0x31, 0x8a, 0xa1, 0x2c, 0x4e, 0x42, 0x66, 0x91, 0x6b, 0xeb, 0xef, 0x7f, 0xbe, 0xbc, 0xd2,
  0xbb, 0xb8, 0x83, 0x92, 0x67, 0x88, 0xb6, 0xce, 0x93, 0x24, 0x4a, 0xf4, 0xae, 0x3a, 0x6d, 0x49,
  0xed, 0xa5, 0xfe, 0x9b, 0x81, 0xe3, 0x1f, 0x63, 0x2c, 0x75, 0xd0, 0x6d, 0xdd, 0xd2, 0xef, 0x81,
  0x93, 0xa6, 0x61, 0x7d, 0x89, 0xec, 0x93, 0xd1, 0x08, 0x67, 0x6b, 0xdc, 0xc3, 0x71, 0x9e, 0xdb,
  0x59, 0x82, 0xb2, 0x99, 0xcf, 0xfc, 0x5d, 0xcf, 0xf5, 0x36, 0xae, 0x10, 0xa4, 0xf4, 0x3f, 0x46,
  0x3a, 0xdd, 0x92, 0xfa, 0x0e, 0x23, 0xc1, 0xf6, 0x71, 0x7a, 0xbd, 0x58, 0x18, 0x74, 0x64, 0x67,
  0x64, 0x49, 0x80, 0x02, 0x10, 0xd5, 0xab, 0xab, 0x0f, 0x69, 0x3e, 0x51, 0x1d, 0xd1, 0x07, 0xd4,
  0x29, 0x24, 0x4e, 0x46, 0x6c, 0xc1, 0x7c, 0xa1, 0x79, 0x5c, 0x38, 0x33, 0x28, 0x84, 0x71, 0x9d,
  0x21, 0x24, 0x78, 0x92, 0x98, 0xd1, 0xa7, 0x8e, 0x98, 0xc1, 0xd2, 0xb5, 0x10, 0xf1, 0xf2, 0x0d,
  0x09, 0xdf, 0x56, 0x63, 0x13, 0x09, 0x7e, 0xbb, 0x73, 0x77, 0xd7, 0xd6, 0x7f, 0xba, 0xba, 0x7a,
  0xaf, 0xe9, 0xcf, 0x13, 0x79, 0x46, 0x9f, 0xa5, 0xb8, 0x61, 0x49, 0xb8, 0xc8, 0x90, 0xd7, 0x26,
  0xc3, 0xbd, 0x0d, 0xd0, 0xc8, 0x2a, 0xe3, 0xce, 0x12, 0x07, 0x45, 0x4b, 0x45, 0x49, 0xa1, 0x88,
  0x35, 0x91, 0x4b, 0xad, 0x9f, 0xe1, 0x1c, 0x46, 0x27, 0x0a, 0x1e, 0xd5, 0x09, 0x6d, 0xc0, 0x0e,
  0xa5, 0x20, 0x16, 0xc7, 0x1c, 0x39, 0x82, 0x9b, 0xc8, 0x5d, 0x53, 0x36, 0xe5, 0x77, 0x77, 0x30,
  0x7d, 0x3f, 0x80, 0x66, 0x18, 0x74, 0x5f, 0xb5, 0x99, 0xa2, 0x7a, 0x5f, 0x12, 0x33, 0x2c, 0x67,
  0x48, 0xaf, 0x54, 0xc2, 0xbf, 0xd4, 0xf7, 0xe5, 0x33, 0x1d, 0xbe, 0xec, 0xe3, 0xf2, 0x11, 0x88,
  0x57, 0x1b, 0x42, 0xa2, 0xb4, 0x46, 0x48, 0xd5, 0xf3, 0x05, 0x1d, 0x86, 0x4b, 0x84, 0xf9, 0x9b,
  0x90, 0x4d, 0xc0, 0x74, 0x34, 0x1a, 0x79, 0x2c, 0x48, 0x89, 0x64, 0x16, 0xe2, 0xe4, 0x98, 0x13,
  0x2d, 0xf9, 0x5d, 0xa7, 0x21, 0x8b, 0xfb, 0x82, 0xc4, 0x44, 0xe6, 0x97, 0xef, 0xa0, 0x08, 0x4f,
  0x36, 0x29, 0xa9, 0x5e, 0x12, 0xc4, 0x5e, 0xbd, 0x40, 0xcc, 0x06, 0xe3, 0x5b, 0x15, 0xac, 0xb9,
  0x6f, 0x5c, 0x4b, 0xdf, 0x90, 0xf5, 0xb3, 0xde, 0x31, 0x65, 0x7d, 0x20, 0x17, 0xf1, 0xba, 0x93,
  0xaf, 0x46, 0x0e, 0xf0, 0x1b, 0xba, 0x24, 0xd0, 0xdc, 0xbc, 0x00, 0x27, 0xff, 0x90, 0x71, 0x02,
  0xde, 0x20, 0x54, 0xc9, 0xfb, 0x52, 0xd5, 0x16, 0xfa, 0x73, 0x65, 0x38, 0x1f, 0x3f, 0x8c, 0x5f,
  0x47, 0xf3, 0x18, 0xcb, 0x12, 0x8a, 0xf6, 0x75, 0x67, 0x8b, 0x28, 0xab, 0xa2, 0x62, 0xe5, 0x09,
  0x93, 0x11, 0x39, 0x50, 0x22, 0x40, 0x0a, 0xa2, 0xa9, 0xea, 0xb5, 0x10, 0xed, 0xb9, 0xfe, 0x2c,
  0x40, 0x09, 0x94, 0x77, 0x51, 0x35, 0x54, 0xe9, 0x11, 0x45, 0x8d, 0x98, 0x77, 0xa3, 0x34, 0xac,
  0xf4, 0x4a, 0x9a, 0x79, 0xe9, 0x54, 0x90, 0x8e, 0x6b, 0x74, 0xd7, 0xbb, 0xcf, 0xcb, 0x6e, 0xf2,
  0xad, 0x9a, 0xe9, 0x49, 0xd5, 0x15, 0xd6, 0x82, 0x34, 0xd0, 0xbb, 0x93, 0xd2, 0x18, 0xf3, 0x92,
  0x48, 0x6a, 0xe8, 0xee, 0x66, 0x95, 0x84, 0xcf, 0x36, 0x84, 0x64, 0xa1, 0xb1, 0xdc, 0xce, 0xdf,
  0x8f, 0xc1, 0x5d, 0x0f, 0xb0, 0x34, 0xcd, 0xe8, 0x93, 0x2e, 0x92, 0x4a, 0xa1, 0x4e, 0xa7, 0x94,
  0xb4, 0xa8, 0xb5, 0x1e, 0x27, 0x69, 0xa3, 0xa0, 0xaa, 0xd6, 0x68, 0x14, 0x33, 0xcd, 0x2b, 0x8f,
  0x87, 0xa4, 0x54, 0x55, 0xcf, 0xa6, 0x94, 0x45, 0xe5, 0xf2, 0x2d, 0xc4, 0x94, 0x59, 0x79, 0x6e,
  0xfb, 0x21, 0xd9, 0x7e, 0x5e, 0x53, 0x14, 0x5c, 0xbb, 0x7e, 0xde, 0x38, 0x76, 0xd7, 0xfc, 0x21,
  0xbc, 0xbb, 0x7b, 0xe2, 0x37, 0xfa, 0x04, 0x1d, 0xc7, 0xa3, 0x06, 0x1a, 0x9f, 0xd1, 0xe6, 0xd2,
  0xa0, 0xbd, 0xda, 0x5a, 0xfd, 0xd0, 0x8b, 0xa0, 0xbf, 0xfc, 0xd1, 0x4e, 0xa3, 0xfe, 0x61, 0x07,
  0x46, 0xe8, 0xbb, 0xcd, 0x9d, 0x7e, 0x05, 0x8c, 0xbf, 0x8f, 0x81, 0x4a, 0xb8, 0x73, 0x10, 0x52,
  0xd2, 0x57, 0x96, 0x10, 0x25, 0x04, 0xb1, 0x6c, 0xa2, 0x6c, 0x76, 0x0d, 0x82, 0xb4, 0x51, 0x7d,
  0x2a, 0x31, 0xb6, 0x68, 0xbe, 0x00, 0x1f, 0xe8, 0x9c, 0xa6, 0xdb, 0xd4, 0x4a, 0x49, 0xe7, 0x22,
  0x53, 0x6e, 0x1e, 0x12, 0xaf, 0x34, 0x57, 0xf5, 0x49, 0x46, 0xa9, 0xaf, 0xba, 0xc5, 0xd0, 0xbf,
  0xc6, 0xa1, 0x54, 0x0a, 0x9d, 0x2b, 0x9f, 0x91, 0xa6, 0xb2, 0x2c, 0x58, 0x57, 0x9e, 0x6d, 0x28,
  0x9f, 0xdd, 0xdd, 0xc5, 0x26, 0x36, 0xc5, 0xa9, 0x98, 0x9d, 0x58, 0xfd, 0x1a, 0x12, 0x44, 0x40,
  0x7b, 0x8e, 0xc4, 0xfe, 0xb9, 0xcc, 0xec, 0xb5, 0x42, 0x25, 0x24, 0x57, 0xff, 0xce, 0xb0, 0x87,
  0xbb, 0x5b, 0x00, 0xc2, 0xcf, 0x0d, 0x66, 0x00, 0x28, 0xc3, 0xf4, 0xed, 0x86, 0x91, 0x3d, 0x0a,
  0x24, 0x55, 0xf8, 0x48, 0x90, 0xd4, 0x16, 0xf7, 0x68, 0x80, 0xae, 0x56, 0x9b, 0x83, 0x4a, 0x9c,
  0x50, 0x02, 0x94, 0xe8, 0x38, 0xb2, 0x85, 0x52, 0xf5, 0x35, 0x74, 0x04, 0xbc, 0xc3, 0x69, 0x34,
  0x0f, 0x59, 0x29, 0xc0, 0x3d, 0x1c, 0x95, 0xdd, 0x6f, 0x01, 0xa2, 0xcc, 0xac, 0xbb, 0xba, 0x9c,
  0xd0, 0xac, 0xa6, 0x20, 0x24, 0x88, 0xd0, 0x36, 0x7b, 0x72, 0x56, 0x38, 0x94, 0x55, 0x4d, 0x11,
  0x33, 0x1e, 0x07, 0x44, 0xe9, 0x5d, 0xcb, 0x3c, 0xf4, 0xcb, 0xec, 0xb6, 0x29, 0xf1, 0x81, 0xfc,
  0x32, 0x7f, 0xd1, 0xbb, 0xcb, 0x7a, 0xc2, 0x76, 0xbf, 0x91, 0x0f, 0xf5, 0x86, 0x15, 0x3a, 0xee,
  0xa8, 0x48, 0x8a, 0xfe, 0x4a, 0xa3, 0x10, 0x8e, 0x8c, 0xd0, 0xe8, 0xaa, 0x01, 0x14, 0x82, 0x42,
  0x15, 0x95, 0xaa, 0xd9, 0xaa, 0x6b, 0xaa, 0x60, 0x42, 0x01, 0x0b, 0x79, 0x4c, 0xed, 0x0a, 0x50,
  0x5f, 0xcd, 0xa5, 0xeb, 0xbf, 0xda, 0x5c, 0xfd, 0x5a, 0x7f, 0xde, 0x76, 0x4d, 0x4a, 0xfe, 0x17,
  0x2c, 0xe1, 0xbf, 0x20, 0xec, 0x43, 0x51, 0x50, 0x41, 0xd2, 0xff, 0x5c, 0xd7, 0xfe, 0xf7, 0x9f,
  0xff, 0x62, 0x79, 0x34, 0x39, 0x46, 0x31, 0x19, 0xbb, 0xe8, 0x34, 0x0c, 0x40, 0x57, 0x92, 0xf5,
  0x29, 0x83, 0xae, 0x49, 0x14, 0xe0, 0x1a, 0xaf, 0x38, 0x97, 0x7f, 0x3d, 0x7f, 0x32, 0x0a, 0xb3,
  0x20, 0x78, 0x79, 0x21, 0xcf, 0x1f, 0xdb, 0xf5, 0x5e, 0xcc, 0x8d, 0xde, 0xd2, 0x95, 0x71, 0xdb,
  0x22, 0x9e, 0xce, 0x1c, 0x09, 0x0b, 0x38, 0x94, 0x0c, 0xe4, 0xd5, 0xd9, 0x06, 0x87, 0x3c, 0xc1,
  0xd8, 0xce, 0x64, 0x63, 0xc0, 0x43, 0x7c, 0xe4, 0x2d, 0x5a, 0x8d, 0x0f, 0xe8, 0xe0, 0x10, 0x2b,
  0xc1, 0x23, 0xa5, 0x7c, 0x48, 0x50, 0x5d, 0x13, 0x69, 0x1b, 0x77, 0x5f, 0xea, 0xf2, 0x0b, 0x14,
  0xd4, 0x05, 0x14, 0x19, 0x13, 0xd1, 0xff, 0x48, 0x3f, 0xc2, 0x79, 0x8d, 0x1f, 0xe1, 0xb4, 0x57,
  0x00, 0xd1, 0xe5, 0xd9, 0x86, 0xf8, 0x5f, 0xcc, 0xdd, 0x7e, 0x7e, 0xfb, 0x56, 0xb7, 0xdb, 0xed,
  0x62, 0x14, 0xb6, 0xbf, 0xbb, 0xbb, 0xdf, 0xff, 0xe8, 0xe4, 0x91, 0x06, 0xb2, 0x07, 0xf2, 0x50,
  0xb4, 0x58, 0x04, 0x65, 0x38, 0x32, 0x44, 0x95, 0x77, 0xb4, 0xa8, 0x34, 0x5c, 0xe9, 0xa8, 0xb8,
  0x31, 0x2e, 0xc6, 0xc1, 0xec, 0x5c, 0x95, 0x77, 0xbe, 0x82, 0x3d, 0x5f, 0xc3, 0xe8, 0xe3, 0x75,
  0x63, 0x18, 0x5f, 0x5c, 0x7d, 0xf8, 0x78, 0x39, 0xfe, 0xf9, 0x42, 0x1f, 0xc6, 0xaa, 0x82, 0xb9,
  0x90, 0x01, 0x88, 0xee, 0x79, 0x35, 0x16, 0xe8, 0x43, 0x57, 0x54, 0x9b, 0x41, 0x5a, 0xb6, 0xde,
  0x4b, 0xea, 0x1c, 0xa2, 0xe7, 0x2c, 0x08, 0x8f, 0x0d, 0xe2, 0xaf, 0x3e, 0xbc, 0x7b, 0x73, 0xd6,
  0x40, 0xb8, 0x81, 0x6a, 0x95, 0x64, 0x9d, 0xcc, 0xd9, 0xf8, 0x72, 0x1b, 0x25, 0x6d, 0x11, 0x36,
  0x89, 0x48, 0x49, 0x6f, 0x4e, 0x90, 0x1c, 0x6f, 0x23, 0xb3, 0x7d, 0xf6, 0xac, 0xc9, 0x58, 0x36,
  0x86, 0x35, 0xd9, 0xdc, 0xb0, 0x4a, 0xb5, 0x96, 0x33, 0x10, 0xd9, 0x95, 0x63, 0x76, 0x36, 0x07,
  0xac, 0x39, 0x6e, 0x9d, 0xd2, 0x2a, 0xd1, 0x58, 0xd1, 0x19, 0xbb, 0x9d, 0x7a, 0xe7, 0x68, 0xd5,
  0xb7, 0x46, 0x61, 0x3d, 0xb5, 0x7b, 0xf6, 0xec, 0x55, 0x92, 0xb0, 0x5b, 0xd3, 0x4f, 0xe5, 0x77,
  0xd5, 0xb0, 0x3a, 0x9d, 0x8d, 0xd1, 0xa3, 0x4a, 0xb7, 0xf9, 0x17, 0x7e, 0x08, 0xd4, 0x46, 0x00,
  0x96, 0x26, 0x94, 0x47, 0xcb, 0x3f, 0x3b, 0xcb, 0x75, 0x53, 0x5b, 0x5f, 0x21, 0x58, 0xef, 0xf9,
  0xf8, 0xe2, 0x8d, 0x3e, 0xac, 0x0d, 0x6a, 0x5a, 0xad, 0xc2, 0x40, 0xb7, 0xac, 0xd9, 0xfd, 0xde,
  0x2a, 0xa1, 0xc1, 0x86, 0x40, 0xa5, 0x6d, 0x02, 0x19, 0xdb, 0x79, 0x6b, 0x17, 0xf7, 0x46, 0x28,
  0xa6, 0xe9, 0xf7, 0x15, 0xea, 0x80, 0x00, 0x67, 0x10, 0xf4, 0xd3, 0x0a, 0x9c, 0x38, 0xd3, 0xaf,
  0xa7, 0xff, 0x0f, 0x4e, 0x1a, 0x98, 0xf8, 0x4d, 0x2d, 0x00, 0x00
};


// Call right before ANY intentional restart — without this, "Last
// Shutdown" in Diagnostics only updates every 5 minutes, so a quick
// restart (e.g. right after a dashboard action) would show a stale or
// missing shutdown time / session history entry.
static void recordShutdownTimestamp() {
  time_t t = time(nullptr);
  if (t > 100000 && gSettings->sessionStartEpoch > 0) {
    gSettings->lastAliveEpoch = (uint32_t)t;
    Storage::save(*gSettings);
  }
}

static bool checkAuth() {
  const bool readOnly=httpServer.method()==HTTP_GET && (httpServer.uri()=="/" || httpServer.uri()=="/status" || httpServer.uri()=="/systemsettings" || httpServer.uri()=="/skins");
  if (!readOnly && !Esg06::mutationAllowed(httpServer,httpServer.client().localIP().toString())) {
    httpServer.send(403,"text/plain","Cross-origin request blocked"); return false;
  }
  // Factory and empty credentials are not accepted for operational routes.
  if (!strlen(gSettings->dashboardUsername) || !strlen(gSettings->dashboardPassword) ||
      strcmp(gSettings->dashboardPassword, DEFAULT_DASHBOARD_PASSWORD) == 0) {
    httpServer.send_P(403, PSTR("text/plain"), PSTR("Configure the device in the ESG app")); return false;
  }
  // Configured dashboard credentials only; no universal recovery bypass.
  if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) && !Esg13Direct::enabled() && !Esg14::active() && EsgFamily::allowed(httpServer.uri()) && EsgFamily::homeLan(httpServer) && httpServer.authenticate("esg-family", EsgFamily::token())) return true;
  if (httpServer.authenticate(gSettings->dashboardUsername, gSettings->dashboardPassword)) {
    return true;
  }
  httpServer.requestAuthentication();
  return false;
}

static void handleRoot() {
  if (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) {
    // First-time setup / no WiFi configured yet — no login needed, since
    // there's nothing to protect until the device joins a real network.
    httpServer.send_P(200, "text/html; charset=utf-8", SETUP_HTML);
    return;
  }
  if (!checkAuth()) return;
  // Authentication and AP-mode checks above remain unchanged. The app asks
  // gzip-only dashboard; the small setup page remains uncompressed.
  httpServer.sendHeader(F("X-Frame-Options"), F("DENY"));
  httpServer.sendHeader(F("ETag"), F("W/\"esg-c495a0f1e8536c9454e0dbb4e48685af04e7914897f97707889e7b84cca9665f\""));

    httpServer.sendHeader(F("Vary"), F("Accept-Encoding"));

  if (httpServer.header("If-None-Match").equals(F("W/\"esg-c495a0f1e8536c9454e0dbb4e48685af04e7914897f97707889e7b84cca9665f\""))) {

    httpServer.sendHeader(F("Cache-Control"), F("no-store"));

    httpServer.send(304);

    return;

  }
  httpServer.sendHeader(F("Cache-Control"), F("no-store"));
  if (Esg06::acceptsGzip(httpServer.header("Accept-Encoding"))) {
    httpServer.sendHeader(F("Content-Encoding"), F("gzip"));
    httpServer.send_P(200, PSTR("text/html; charset=utf-8"),
      reinterpret_cast<const char*>(ESG_DASHBOARD_GZIP), sizeof(ESG_DASHBOARD_GZIP));
    return;
  }
  httpServer.send_P(406, PSTR("text/plain"), PSTR("Dashboard requires gzip-capable browser or ESG app"));
}

static String esg06Seconds(uint64_t ms) {
  char value[24]; snprintf(value,sizeof(value),"%llu",static_cast<unsigned long long>(ms/1000ULL));
  return String(value);
}
static String systemSettingsText() {
  unsigned long muteElapsed = *gMuteStartMillis > 0 ? (millis()-*gMuteStartMillis)/1000 : 0;
  long estopRemaining = 0;
  if (*gEStopActive) {
    long elapsed = (millis()-*gEStopStartMillis)/1000;
    long total = (long)EMERGENCY_STOP_DURATION_MIN*60;
    estopRemaining = total-elapsed; if (estopRemaining<0) estopRemaining=0;
  }
  String s = "Current System Settings\n\n";
  s += "Night Mode: " + String(gSettings->nightMode ? "ON":"OFF") + "\n";
  s += "Pause Telegram Alerts: " + String(!gSettings->alarmEnabled ? "ON":"OFF");
  if (!gSettings->alarmEnabled) s += " (paused " + String(muteElapsed) + "s)";
  s += "\n";
  s += "Emergency Stop: " + String(*gEStopActive ? "ON":"OFF");
  if (*gEStopActive) s += " (resumes in " + String(estopRemaining) + "s)";
  s += "\n";
  s += "OLED: " + String("NOT INSTALLED") + "\n";
  s += "Buzzer Hardware: " + String(gSettings->buzzerMasterEnabled ? "ON":"OFF") + "\n";
  return s;
}

static void handleSystemSettings() { if (!checkAuth()) return;
  String s = systemSettingsText();
  httpServer.send(200, "text/plain", s);
}

static void handleStatusOptions() {
  // CORS preflight — browsers send this before a cross-origin request
  // with a custom Authorization header (used when another device's
  // dashboard polls THIS device's /status for the "Other Devices" card).
  // No auth check here — preflight requests never carry credentials.



  httpServer.send(204);
}

static String esgJsonEscape(const String &value) {
  String out;
  out.reserve(value.length() + 8);
  const char hex[] = "0123456789abcdef";
  for (unsigned int i = 0; i < value.length(); ++i) {
    unsigned char c = (unsigned char)value[i];
    if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
    else if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
    else { out += (char)c; }
  }
  return out;
}

static void handleStatus() {

  if (!checkAuth()) return;
  float distanceCm = (gLastDistanceCm != nullptr) ? *gLastDistanceCm : -1.0f;
  bool distanceValid = (distanceCm > 0);
  bool calibrated = Esg15::usableTrigger(gSettings->triggerDistanceCm);
  String wifiModeStr = (WiFiManager::getMode()==WiFiManager::MODE_STATION) ? "Station":"Access Point";

  unsigned long muteElapsed = *gMuteStartMillis > 0 ? (millis()-*gMuteStartMillis)/1000 : 0;
  long estopRemaining = 0;
  if (*gEStopActive) {
    long elapsed = (millis()-*gEStopStartMillis)/1000;
    long total = (long)EMERGENCY_STOP_DURATION_MIN*60;
    estopRemaining = total-elapsed; if (estopRemaining<0) estopRemaining=0;
  }

  long lastTrig = Alarm::getLastTriggerMillis()>0 ? (millis()-Alarm::getLastTriggerMillis())/1000 : -1;
  long lastAlert = Notify::getLastAlertMillis()>0 ? (millis()-Notify::getLastAlertMillis())/1000 : -1;

  String json = "{";
  json.reserve(2400);
  json += "\"firmwareName\":\"" + String(FIRMWARE_NAME) + "\",";
  json += "\"firmwareVersion\":\"" + String(FIRMWARE_VERSION) + "\",";
  json += "\"persistenceBlocked\":" + String(Storage::persistenceBlocked() ? "true" : "false") + ",";
  json += "\"buildId\":\"" + String(ESG_BUILD_ID) + "\",";
  json += "\"buildRole\":\"sensor\",";
  json += "\"cpuMHz\":" + String(ESP.getCpuFreqMHz()) + ",";
#if 1
  json += "\"peerAuthMode\":\"multi-peer-hmac-candidate\",";
#elif 0
  json += "\"peerAuthMode\":\"provisioned-hmac-candidate\",";
#else
  json += "\"peerAuthMode\":\"unprovisioned-blocked\",";
#endif
  json += "\"freeHeapBytes\":" + String(ESP.getFreeHeap()) + ",";
  json += "\"uptimeSeconds\":" + String(millis() / 1000UL) + ",";
  json += "\"testMode\":" + String(Notify::isTestMode() ? "true" : "false") + ",";
  json += "\"armed\":" + String(*gArmed ? "true":"false") + ",";
  json += "\"alarmEnabled\":" + String(gSettings->alarmEnabled ? "true":"false") + ","; // Telegram mute state — despite the field's historical name, this ONLY gates Telegram alerts, not the buzzer
  json += "\"displaySkin\":0,";
  json += "\"displaySkinName\":\"None\",";
  json += "\"displaySkinCount\":" + String(0) + ",";
  json += "\"armedByNightMode\":" + String(*gArmedByNightMode ? "true":"false") + ",";
  json += "\"alarmActive\":" + String(Alarm::isActive() ? "true":"false") + ",";
  json += "\"alarmEventKind\":\"" + String(Alarm::eventKind()) + "\",";
  json += "\"alarmDeliveryPending\":" + String(Alarm::deliveryPending() ? "true" : "false") + ",";
  json += "\"alarmTargets\":" + String(Alarm::deliveryTargets()) + ",";
  json += "\"alarmAcknowledged\":" + String(Alarm::deliveryAcknowledged()) + ",";
  json += "\"distanceValid\":" + String(distanceValid ? "true":"false") + ",";
  json += "\"distanceCm\":" + String(distanceCm,4) + ",";
  json += "\"calibrated\":" + String(calibrated ? "true":"false") + ",";
  json += "\"triggerDistanceCm\":" + String(gSettings->triggerDistanceCm,1) + ",";
  json += "\"wallDistanceCm\":" + String(gSettings->wallDistanceCm,1) + ",";
  json += "\"lastCalibrationEpoch\":" + String((long)gSettings->lastCalibrationEpoch) + ",";
  json += "\"triggerCount\":" + String(Alarm::getTriggerCount()) + ",";
  json += "\"wifiMode\":\"" + wifiModeStr + "\",";
  json += "\"ipAddress\":\"" + WiFiManager::getIPAddress() + "\",";
  json += "\"ssid\":\"" + esgJsonEscape(String(gSettings->wifiSSID)) + "\",";
  json += "\"rssi\":" + String(WiFiManager::getRSSI()) + ",";
  json += "\"uptimeSec\":" + String(millis()/1000) + ",";
  json += "\"nightMode\":" + String(gSettings->nightMode ? "true":"false") + ",";
  json += "\"muted\":" + String(!gSettings->alarmEnabled ? "true":"false") + ",";
  json += "\"muteElapsedSec\":" + String(muteElapsed) + ",";
  json += "\"estopActive\":" + String(*gEStopActive ? "true":"false") + ",";
  json += "\"estopRemainingSec\":" + String(estopRemaining) + ",";
  json += "\"lastTriggerSecAgo\":" + String(lastTrig) + ",";
  json += "\"botConfigured\":" + String(Notify::isConfigured() ? "true":"false") + ",";
  json += "\"oledOn\":" + String("false") + ",";
  json += "\"todayIntrusions\":" + String(Stats::getTodayIntrusions()) + ",";
  json += "\"sensorHealth\":\"" + Stats::getSensorHealth() + "\",";
  json += "\"sensorFrozen\":" + String(Stats::isSensorFrozen() ? "true":"false") + ",";
  json += "\"minDistToday\":" + String(Stats::getMinDistanceToday(),1) + ",";
  json += "\"maxDistToday\":" + String(Stats::getMaxDistanceToday(),1) + ",";
  json += "\"avgDistToday\":" + String(Stats::getAvgDistanceToday(),1) + ",";
  json += "\"sensorHz\":" + String(Stats::getSensorUpdateRateHz(),1) + ",";
  json += "\"lastAlertSecAgo\":" + String(lastAlert) + ",";
  json += "\"lastAlertEpoch\":" + String((long)Notify::getLastAlertEpoch()) + ",";
  json += "\"totalAlertsSent\":" + String(Notify::getTotalSent()) + ",";
  json += "\"telegramPending\":" + String(Notify::pendingCount()) + ",";
  json += "\"todayAlerts\":" + String(Stats::getTodayAlerts()) + ",";
  json += "\"protectionSec\":" + esg06Seconds(Stats::getProtectionTimeMs()) + ",";
  json += "\"detectionEligibleSec\":" + esg06Seconds(Stats::getDetectionEligibleTimeMs()) + ",";
  json += "\"pauseSec\":" + esg06Seconds(Stats::getPauseTimeMs()) + ",";
  json += "\"estopTotalSec\":" + esg06Seconds(Stats::getEstopTimeMs()) + ",";
  json += "\"longestArmedSec\":" + esg06Seconds(Stats::getLongestArmedMs()) + ",";
  json += "\"buzzerMasterEnabled\":" + String(gSettings->buzzerMasterEnabled ? "true":"false") + ",";
  json += "\"shortBuzzerSec\":" + String(gSettings->alarmDurationSec) + ",";
  json += "\"longBuzzerSec\":" + String(gSettings->longTermBuzzerDurationSec) + ",";
  json += "\"sustainedThresholdSec\":" + String(gSettings->sustainedThresholdSec) + ",";
  json += "\"shortBuzzerPattern\":" + String(gSettings->shortTermBuzzerPattern) + ",";
  json += "\"longBuzzerPattern\":" + String(gSettings->longTermBuzzerPattern) + ",";
  json += "\"deviceName\":\"" + esgJsonEscape(String(gSettings->deviceName)) + "\",";
  json += "\"deviceId\":\"" + esgJsonEscape(String(gSettings->deviceId)) + "\",";
  json += "\"currentMode\":\"" + esgJsonEscape(String(gSettings->currentMode)) + "\",";
  json += "\"notifyOtherEnabled\":" + String(gSettings->notifyOtherEnabled ? "true" : "false") + ",";
  json += "\"nightStartHour\":" + String(gSettings->nightStartHour) + ",";
  json += "\"nightEndHour\":" + String(gSettings->nightEndHour) + ",";
  json += "\"telegramChatId2\":\"" + esgJsonEscape(String(gSettings->telegramChatId2)) + "\",";
  json += "\"telegramChatId3\":\"" + esgJsonEscape(String(gSettings->telegramChatId3)) + "\",";
  json += "\"exitDelaySec\":" + String(gSettings->exitDelaySec) + ",";
  json += "\"entryDelaySec\":" + String(gSettings->entryDelaySec) + ",";
  json += "\"sensitivityProfile\":" + String(gSettings->sensitivityProfile) + ",";

  // --- Multi-buzzer arrays ---
  {
    String ipsArr = "[", reachArr = "[", sinceArr = "[", hist1Arr = "[", hist2Arr = "[";
    bool first = true;
    for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
      if (strlen(gSettings->buzzerIps[i]) == 0) continue;
      if (!first) { ipsArr += ","; reachArr += ","; sinceArr += ","; hist1Arr += ","; hist2Arr += ","; }
      ipsArr += "\"" + esgJsonEscape(Alarm::peerDisplayAddress(String(gSettings->buzzerIps[i]))) + "\"";
      reachArr += Alarm::isBuzzerSlotReachable(i) ? "true" : "false";
      sinceArr += String((long)Alarm::getBuzzerConnectedSince(i));

      uint32_t c1, d1, c2, d2;
      Alarm::getBuzzerHistory(i, 0, c1, d1);
      Alarm::getBuzzerHistory(i, 1, c2, d2);
      hist1Arr += "{\"c\":" + String((long)c1) + ",\"d\":" + String((long)d1) + "}";
      hist2Arr += "{\"c\":" + String((long)c2) + ",\"d\":" + String((long)d2) + "}";
      first = false;
    }
    ipsArr += "]"; reachArr += "]"; sinceArr += "]"; hist1Arr += "]"; hist2Arr += "]";
    json += "\"buzzerIps\":" + ipsArr + ",";
    json += "\"buzzerReachableList\":" + reachArr + ",";
    json += "\"buzzerConnectedSince\":" + sinceArr + ",";
    json += "\"buzzerHistory1\":" + hist1Arr + ",";
    json += "\"buzzerHistory2\":" + hist2Arr + ",";
  }

  json += "\"siblingDevices\":\"" + esgJsonEscape(String(gSettings->siblingDevices)) + "\",";
  json += "\"buzzerReachable\":" + String(Alarm::isBuzzerReachable() ? "true":"false") + ",";

  // --- Diagnostics ---
  {
    long lastShutdown = -1;
    String histStartArr = "[", histEndArr = "[";
    int count = gSettings->historyCount;
    int shown = (count < 5) ? count : 5;
    for (int n = 0; n < shown; n++) {
      int idx = ((count - 1 - n) % 5 + 5) % 5;
      if (n > 0) { histStartArr += ","; histEndArr += ","; }
      histStartArr += String(gSettings->historyStart[idx]);
      histEndArr += String(gSettings->historyEnd[idx]);
      if (n == 0) lastShutdown = gSettings->historyEnd[idx];
    }
    histStartArr += "]"; histEndArr += "]";
    json += "\"lastShutdownEpoch\":" + String(lastShutdown) + ",";
    json += "\"historyStart\":" + histStartArr + ",";
    json += "\"historyEnd\":" + histEndArr + ",";
    json += "\"sessionStartEpoch\":" + String((long)gSettings->sessionStartEpoch);
  }
  json += "}";
  httpServer.send(200, "application/json", json);
}

extern unsigned long entryGraceUntilMillis;
extern unsigned long exitGraceUntilMillis;
extern bool exitGraceConfirmPending;
#if 1
static String esgControlNonce;
static unsigned long esgControlAt = 0;
static String esgControlAction;
static String esgControlRequestNonce;
static bool esgControlSilent = false;
static bool esgControlAuthorized = false;
static void esgControlReply(int code, const char *message) {
  if (!esgControlAuthorized) { httpServer.send(code, "text/plain", message); return; }
  const String status = String(code);
  const String proof = EsgIdentity::sign("esg-control-ack-v1:sensor:" + esgControlRequestNonce + ":" + esgControlAction + ":" + (esgControlSilent ? "1" : "0") + ":" + status);
  if (proof.length() != 64) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
  httpServer.sendHeader("Cache-Control", "no-store");
  httpServer.sendHeader("X-ESG-Control-Ack", proof);
  httpServer.send(code, "text/plain", message);
}
#else
static void esgControlReply(int code, const char *message) { httpServer.send(code, "text/plain", message); }
#endif
static bool esgControlAuth() {
#if 1
  if (esgControlAuthorized) return true;
#endif
  return checkAuth();
}
static bool esgSilentControl() {
#if 1
  if (esgControlAuthorized) return esgControlSilent;
#endif
  return httpServer.hasArg("silent");
}

static void handleArm() { if (!esgControlAuth()) return;
  bool wasArmed = *gArmed;
  const bool priorSavedArmed=gSettings->armed;
  gSettings->armed=true;
  if (!Storage::save(*gSettings)) { gSettings->armed=priorSavedArmed; esgControlReply(503, "Persistence failed; live arm state unchanged; recovery required"); return; }
  *gArmed=true; *gArmedByNightMode=false;
  esgControlReply(200, "OK");
  bool silent = esgSilentControl(); // set by the app during a mode-change, which sends its own single consolidated message instead
  if (!wasArmed) {
    if (gSettings->exitDelaySec > 0) {
      exitGraceUntilMillis = millis() + (unsigned long)gSettings->exitDelaySec * 1000UL;
      if (exitGraceUntilMillis == 0) exitGraceUntilMillis = 1;
      exitGraceConfirmPending = !silent; // only owe a confirmation later if this arm wasn't itself silent
      if (!silent) {
        Notify::sendTextMessage("🚪 Arming in " + String(gSettings->exitDelaySec) + " seconds\n\nLeave now if you're heading out. The sensor won't watch until this window closes.");
      }
    } else if (!silent) {
      Notify::sendTextMessage("🛡️ System Armed");
    }
  }
}
static void handleDisarm() { if (!esgControlAuth()) return;
  bool wasArmed = *gArmed;
  const bool priorSavedArmed=gSettings->armed;
  gSettings->armed=false;
  if (!Storage::save(*gSettings)) { gSettings->armed=priorSavedArmed; esgControlReply(503, "Persistence failed; live arm state unchanged; recovery required"); return; }
  *gArmed=false; *gArmedByNightMode=false;
  esgControlReply(200, "OK");
  bool silent = esgSilentControl();
  // Cancel any pending exit-delay window or entry-delay grace period —
  // disarming should always immediately stand everything down, not
  // leave a countdown quietly running toward an alarm that no longer
  // makes sense.
  exitGraceUntilMillis = 0;
  exitGraceConfirmPending = false;
  entryGraceUntilMillis = 0;
  if (wasArmed && !silent) Notify::sendTextMessage("🔓 System Disarmed");
}
// Records which mode the app just applied to this device — purely a
// label for /status to report back later. The app still makes its own
// separate arm/nightmode/telegram calls; this endpoint doesn't trigger
// any of that itself, it just remembers the name so any phone (or the
// same phone after a reinstall) can find out what mode this device is
// actually in, instead of guessing from local app storage.
// Master toggle for the "Other Notifications" category (everything
// except security alerts, which always go through regardless).
static void handleSetNotifyOther() { if (!checkAuth()) return;
  if (httpServer.args()!=1 || !httpServer.hasArg("value") || (httpServer.arg("value")!="0" && httpServer.arg("value")!="1")) {
    httpServer.send(400,"text/plain","Expected exactly one value: 0 or 1"); return;
  }
  const bool prior=gSettings->notifyOtherEnabled;
  gSettings->notifyOtherEnabled = httpServer.arg("value") == "1";
  if (!Storage::save(*gSettings)) { gSettings->notifyOtherEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
}
// Lets the app set a custom Night Mode window (default 22:00-07:00)
// instead of the old fixed hours, applied on every saved device at
// once from Settings.
static void handleSetNightSchedule() { if (!checkAuth()) return;
  unsigned startHr=0,endHr=0;
  if (httpServer.args()!=2 || !httpServer.hasArg("start") || !httpServer.hasArg("end") ||
      !Esg15::unsignedField(httpServer.arg("start").c_str(),23,startHr) ||
      !Esg15::unsignedField(httpServer.arg("end").c_str(),23,endHr)) {
    httpServer.send(400,"text/plain","Expected start/end hours 0-23"); return;
  }
  const uint8_t priorStart=gSettings->nightStartHour,priorEnd=gSettings->nightEndHour;
  gSettings->nightStartHour = (uint8_t)startHr;
  gSettings->nightEndHour = (uint8_t)endHr;
  if (!Storage::save(*gSettings)) { gSettings->nightStartHour=priorStart; gSettings->nightEndHour=priorEnd; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
}
// Combined authenticated mode application: one save, no per-step WAN work.
static void handleApplyMode() { if (!checkAuth()) return;
  if (httpServer.args() != 1 || !httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing mode"); return; }
  const String value = httpServer.arg("value");
  if (value != "off" && value != "home" && value != "red_alert" && value != "test") {
    httpServer.send(400,"text/plain","Invalid mode"); return;
  }
  const bool wasArmed = *gArmed;
  const bool targetArmed = value == "red_alert" || value == "test";
  const bool changed = String(gSettings->currentMode) != value;
  const bool priorArmed=gSettings->armed,priorNight=gSettings->nightMode,priorEnabled=gSettings->alarmEnabled;
  char priorMode[sizeof(gSettings->currentMode)]; memcpy(priorMode,gSettings->currentMode,sizeof(priorMode));
  gSettings->armed = targetArmed;
  gSettings->nightMode = value == "home";
  if (value != "off") gSettings->alarmEnabled = true;
  value.toCharArray(gSettings->currentMode, sizeof(gSettings->currentMode));
  if (!Storage::save(*gSettings)) {
    gSettings->armed=priorArmed; gSettings->nightMode=priorNight; gSettings->alarmEnabled=priorEnabled;
    memcpy(gSettings->currentMode,priorMode,sizeof(priorMode));
    httpServer.send(503,"text/plain","Persistence failed; live mode unchanged; recovery required"); return;
  }
  *gArmed=targetArmed; *gArmedByNightMode=false;
  Notify::setTestMode(value == "test");
  if (!targetArmed) { exitGraceUntilMillis = 0; exitGraceConfirmPending = false; entryGraceUntilMillis = 0; }
  else if (!wasArmed && gSettings->exitDelaySec > 0) {
    exitGraceUntilMillis = millis() + (unsigned long)gSettings->exitDelaySec * 1000UL;
    if (exitGraceUntilMillis == 0) exitGraceUntilMillis = 1;
    exitGraceConfirmPending = false;
  }
  httpServer.send(200,"text/plain","OK");
  if (changed) Notify::sendTextMessage("Mode Activated: " + value);
}
static void handleSetMode() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="value") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing value"); return; }
  String value = httpServer.arg("value");
  if (value != "off" && value != "home" && value != "red_alert" && value != "test") {
    httpServer.send(400,"text/plain","Invalid value"); return;
  }
  bool changed = String(gSettings->currentMode) != value;
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  value.toCharArray(gSettings->currentMode, sizeof(gSettings->currentMode));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
  if (!changed) return; // re-applying the same mode you're already in, nothing new to report
  String label = value == "off" ? "Off" : value == "home" ? "Home" :
                 value == "red_alert" ? "Red Alert" : value == "test" ? "Test" : value;
  String extra = value == "test" ? "\n\nWalk in front of the sensor to verify the full chain. Every alert while this is on is tagged as a test." : "";
  Notify::sendTextMessage("🔁 " + label + " Mode Activated" + extra);
}
static void sendAlarmDeliveryResult() {
  httpServer.send(Alarm::deliveryComplete() ? 200 : 503, "text/plain",
    String(Alarm::deliveryPending() ? "Delivery queued; check status; " : "") + "Peer acknowledgements: " + String(Alarm::deliveryAcknowledged()) + "/" + String(Alarm::deliveryTargets()) + "; physical output not verified");
}
static void handleTest() { if (!checkAuth()) return;
  if (Alarm::deliveryPending() || Alarm::isActive()) { httpServer.send_P(409, PSTR("text/plain"), PSTR("Alarm delivery in progress")); return; }
  Alarm::testBuzzer(*gSettings); sendAlarmDeliveryResult(); }
static void handleIdentify() { if (!checkAuth()) return; httpServer.send(410,"text/plain","Display hardware removed"); }
static void handlePanic() { if (!checkAuth()) return;
  Alarm::triggerManualPanic(*gSettings);
  sendAlarmDeliveryResult();
  Notify::sendTextMessage("🆘 PANIC BUTTON PRESSED\n\nManually triggered from the app. Check peer delivery and physical buzzer output.\n\nTime: " + Notify::currentTimeString(), true, true);
}
static void handleStop() { if (!checkAuth()) return; Alarm::emergencyStop(*gSettings); sendAlarmDeliveryResult(); }
static void handleBuzzerOn() { if (!checkAuth()) return; const bool prior=gSettings->buzzerMasterEnabled; gSettings->buzzerMasterEnabled = true; if (!Storage::save(*gSettings)) { gSettings->buzzerMasterEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; } httpServer.send(200,"text/plain","OK"); }
static void handleBuzzerOff() { if (!checkAuth()) return; const bool prior=gSettings->buzzerMasterEnabled; gSettings->buzzerMasterEnabled = false; if (!Storage::save(*gSettings)) { gSettings->buzzerMasterEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; } httpServer.send(200,"text/plain","OK"); }
static void handleOledOn() { if (!checkAuth()) return; httpServer.send(410,"text/plain","Display hardware removed"); }
static void handleOledOff() { if (!checkAuth()) return; httpServer.send(410,"text/plain","Display hardware removed"); }
static void handleRestart() { if (!checkAuth()) return;
  recordShutdownTimestamp();
  httpServer.send(200,"text/plain","Restarting");
  delay(300); ESP.restart();
}

static void webCalibrationProgress(int percent) { Serial.printf("[CALIBRATION] %d%%\n",percent); }
static void handleCalibrate() { if (!checkAuth()) return;
  if (*gArmed || Alarm::deliveryPending() || Alarm::isActive()) {
    httpServer.send(409, "text/plain", "Disarm and stop active alarm before calibration"); return;
  }
  bool ok = Calibration::run(*gSettings, webCalibrationProgress);
  httpServer.send(ok ? 200 : 422, "text/plain", ok ? "OK" : "FAILED");
  if (ok) {
    Notify::sendTextMessage("📐 Calibration Complete\n\nBaseline Distance: " + String(gSettings->wallDistanceCm,1) +
                             " cm\nTrigger Distance: " + String(gSettings->triggerDistanceCm,1) + " cm");
  } else {
    Notify::sendTextMessage("📐 Calibration FAILED\n\nCheck sensor wiring/placement and try again.");
  }
}

static bool esg15UniqueArg(const char *name) {
  unsigned count=0;
  for (unsigned i=0; i<httpServer.args(); ++i) if (httpServer.argName(i)==name) ++count;
  return count==1;
}
static bool esg15UIntArg(const char *name,unsigned maximum,unsigned &out) {
  return esg15UniqueArg(name) && Esg15::unsignedField(httpServer.arg(name).c_str(),maximum,out);
}
static void handleSetTrigger() { if (!checkAuth()) return;
  if (!httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing value"); return; }
  float val = 0;
  if (!esg15UniqueArg("value") || !Esg15::distanceField(httpServer.arg("value").c_str(), val)) {
    httpServer.send(400,"text/plain","Out of range"); return;
  }
  const float prior = gSettings->triggerDistanceCm;
  gSettings->triggerDistanceCm = val;
  if (!Storage::save(*gSettings)) { gSettings->triggerDistanceCm=prior; httpServer.send(503,"text/plain","Persistence failed; refresh and check recovery"); return; }
  httpServer.send(200,"text/plain","OK");
}

static void handleSetDeviceInfo() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="name" && arg!="id") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("name") || !httpServer.hasArg("id")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  String name = httpServer.arg("name");
  String id = httpServer.arg("id");
  if (!Esg17::cleanText(name) || !Esg17::cleanText(id) || name.length()==0 || name.length()>=sizeof(gSettings->deviceName) ||
      id.length()==0 || id.length()>=sizeof(gSettings->deviceId)) {
    httpServer.send(400,"text/plain","Empty or too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  name.toCharArray(gSettings->deviceName, sizeof(gSettings->deviceName));
  id.toCharArray(gSettings->deviceId, sizeof(gSettings->deviceId));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetAuth() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="username" && arg!="password") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("username") || !httpServer.hasArg("password")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  String user = httpServer.arg("username");
  String pass = httpServer.arg("password");
  if (!Esg17::cleanText(user) || !Esg17::cleanText(pass) || user.length()==0 || user.length()>=sizeof(gSettings->dashboardUsername) ||
      pass.length()<12 || pass.length()>=sizeof(gSettings->dashboardPassword)) {
    httpServer.send(400,"text/plain","Empty or too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  user.toCharArray(gSettings->dashboardUsername, sizeof(gSettings->dashboardUsername));
  pass.toCharArray(gSettings->dashboardPassword, sizeof(gSettings->dashboardPassword));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
  Notify::sendTextMessage("🔐 Dashboard Login Updated\n\nUsername: " + user + "\n(Password changed — not shown for security.)");
}

static void handleFactoryReset() { if (!checkAuth()) return;
  if (*gArmed || Alarm::isActive() || Alarm::deliveryPending()) { httpServer.send(409,"text/plain","Disarm and stop alarm before reset"); return; }
  if (!Storage::factoryReset()) { httpServer.send(503,"text/plain","Reset persistence failed"); return; }
  httpServer.send(200,"text/plain","Reset persisted; restarting");
  Notify::sendTextMessage("♻️ Factory Reset Initiated\n\nAll settings (WiFi, calibration, Telegram config, login) will be erased and restored to defaults. Device restarting now.");

  // Wipe EVERY piece of persisted state (Settings struct, via defaults())
  // AND every RAM-only counter/history the other modules keep (trigger
  // counts, buzzer connect history, alert totals, session stats). The
  // restart below re-initializes all of RAM anyway, but resetting these
  // explicitly here means the reset is visibly complete immediately,
  // instead of only appearing correct once the restart finishes.
  Alarm::resetAll();
  Stats::resetAll();
  Notify::resetStats();
  *gArmed = true;               // matches Storage::defaults()' s.armed = true
  *gArmedByNightMode = false;
  *gEStopActive = false;
  *gEStopStartMillis = 0;
  *gMuteStartMillis = 0;
  if (gLastDistanceCm != nullptr) *gLastDistanceCm = -1.0f;

  delay(300);
  ESP.restart();
}

static void handleSetSiblings() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="list") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("list")) { httpServer.send(400,"text/plain","Missing list"); return; }
  String list = httpServer.arg("list");
  if (list.length() >= sizeof(gSettings->siblingDevices)) {
    httpServer.send(400,"text/plain","Too long — remove a device or shorten entries"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  list.toCharArray(gSettings->siblingDevices, sizeof(gSettings->siblingDevices));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetBuzzerIps() { if (!checkAuth()) return;
  if(!gArmed || *gArmed || Alarm::isActive() || Alarm::deliveryPending()) {
    httpServer.send(409,"text/plain","Disarm and clear alarm before changing peer targets"); return;
  }
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="list") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("list")) { httpServer.send(400,"text/plain","Missing list"); return; }
  String list = httpServer.arg("list");

  // Validate the entire request before touching the current alarm targets.
  char nextIps[MAX_BUZZER_UNITS][16] = {};
  int slot=0, start=0;
  while (start < int(list.length())) {
    int sep=list.indexOf(';',start);
    String entry=sep<0?list.substring(start):list.substring(start,sep);
    IPAddress parsed;
    if (slot>=MAX_BUZZER_UNITS || !parsed.fromString(entry) || parsed.toString()!=entry) {
      httpServer.send(400,"text/plain","Invalid Buzzer list"); return;
    }
    const String label=Alarm::peerLabelForAddress(entry);
    if(!label.length()) { httpServer.send(409,"text/plain","Buzzer not wirelessly linked or not yet authenticated on LAN"); return; }
    for(int i=0;i<slot;i++) if(label==nextIps[i]) { httpServer.send(400,"text/plain","Duplicate Buzzer peer"); return; }
    label.toCharArray(nextIps[slot++],sizeof(nextIps[0]));
    if(sep<0) break;
    start=sep+1;
    if(start==int(list.length())) { httpServer.send(400,"text/plain","Invalid Buzzer list"); return; }
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  for(int i=0;i<MAX_BUZZER_UNITS;i++) memcpy(gSettings->buzzerIps[i],nextIps[i],sizeof(nextIps[i]));

  // Keep legacy single-IP field in sync (slot 0) for backward compatibility.
  strncpy(gSettings->buzzerDeviceIp, gSettings->buzzerIps[0], sizeof(gSettings->buzzerDeviceIp)-1);

  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleRemoveBuzzerIp() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="ip") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("ip")) { httpServer.send(400,"text/plain","Missing ip"); return; }
  String ip = httpServer.arg("ip");
  IPAddress parsed;
  if (!parsed.fromString(ip) || parsed.toString()!=ip) { httpServer.send(400,"text/plain","Invalid IP"); return; }

  // Rebuild the list without this IP (keeps remaining entries compacted
  // at the front, matching how handleSetBuzzerIps lays them out).
  char remaining[MAX_BUZZER_UNITS][16];
  int keptCount = 0;
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (strlen(gSettings->buzzerIps[i]) == 0) continue;
    if (ip.equals(String(gSettings->buzzerIps[i])) || ip.equals(Alarm::peerDisplayAddress(String(gSettings->buzzerIps[i])))) continue; // remove by logical slot or authenticated address
    strncpy(remaining[keptCount], gSettings->buzzerIps[i], sizeof(remaining[keptCount])-1);
    remaining[keptCount][sizeof(remaining[keptCount])-1] = '\0';
    keptCount++;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  for (int i = 0; i < MAX_BUZZER_UNITS; i++) {
    if (i < keptCount) strncpy(gSettings->buzzerIps[i], remaining[i], sizeof(gSettings->buzzerIps[i]));
    else gSettings->buzzerIps[i][0] = '\0';
  }
  strncpy(gSettings->buzzerDeviceIp, gSettings->buzzerIps[0], sizeof(gSettings->buzzerDeviceIp)-1);

  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetBuzzerTimes() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="short" && arg!="long" && arg!="threshold" && arg!="shortPattern" && arg!="longPattern") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("short") || !httpServer.hasArg("long") || !httpServer.hasArg("threshold")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  unsigned shortSec=0,longSec=0,thresholdSec=0;
  unsigned shortPattern=gSettings->shortTermBuzzerPattern,longPattern=gSettings->longTermBuzzerPattern;
  if (!esg15UIntArg("short",120,shortSec) || shortSec<1 ||
      !esg15UIntArg("long",300,longSec) || longSec<1 ||
      !esg15UIntArg("threshold",600,thresholdSec) || thresholdSec<2 ||
      (httpServer.hasArg("shortPattern") && !esg15UIntArg("shortPattern",4,shortPattern)) ||
      (httpServer.hasArg("longPattern") && !esg15UIntArg("longPattern",4,longPattern)) ||
      shortPattern<1 || shortPattern>4 || longPattern<1 || longPattern>4) {
    httpServer.send(400,"text/plain","Invalid duration or pattern"); return;
  }

  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  gSettings->alarmDurationSec = shortSec;
  gSettings->longTermBuzzerDurationSec = longSec;
  gSettings->sustainedThresholdSec = thresholdSec;
  gSettings->shortTermBuzzerPattern = shortPattern;
  gSettings->longTermBuzzerPattern = longPattern;
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleSetTelegram() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="token" && arg!="chatid") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("token") || !httpServer.hasArg("chatid")) {
    httpServer.send(400,"text/plain","Missing fields"); return;
  }
  String token = httpServer.arg("token");
  String chatid = httpServer.arg("chatid");
  if (!Esg17::cleanText(token) || !Esg17::cleanText(chatid) || token.length()==0 || token.length()>=sizeof(gSettings->telegramBotToken) ||
      chatid.length()==0 || chatid.length()>=sizeof(gSettings->telegramChatId)) {
    httpServer.send(400,"text/plain","Too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  token.toCharArray(gSettings->telegramBotToken, sizeof(gSettings->telegramBotToken));
  chatid.toCharArray(gSettings->telegramChatId, sizeof(gSettings->telegramChatId));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
  Notify::sendTextMessage("✅ Telegram Bot Configuration Updated\n\nThis message confirms the new token/chat ID works.");
}

static void handleRemoveTelegram() { if (!checkAuth()) return;
  // Send the confirmation FIRST, using the still-valid credentials —
  // once cleared, isConfigured() becomes false and no message could go out.
  // Clear credentials only after verified persistence; no speculative disconnect notification.
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  gSettings->telegramBotToken[0] = '\0';
  gSettings->telegramChatId[0] = '\0';
  gSettings->telegramChatId2[0] = '\0';
  gSettings->telegramChatId3[0] = '\0';
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

// Manages the 2 EXTRA Telegram recipients (the primary one is set via
// /settelegram above, as part of bot setup). Either arg can be sent
// empty to clear that slot, letting a household add or remove phones
// without needing to redo the whole bot-token/primary-chat-id setup.
// Sets the exit/entry delay windows (seconds, 0 = instant/off).
static void handleSetDelays() { if (!checkAuth()) return;
  if (!httpServer.hasArg("exit") || !httpServer.hasArg("entry")) {
    httpServer.send(400,"text/plain","Missing exit/entry"); return;
  }
  unsigned exitSec=0, entrySec=0;
  if (!esg15UIntArg("exit",300,exitSec) || !esg15UIntArg("entry",300,entrySec)) {
    httpServer.send(400,"text/plain","Must be 0-300 seconds"); return;
  }
  const uint16_t oldExit=gSettings->exitDelaySec, oldEntry=gSettings->entryDelaySec;
  gSettings->exitDelaySec = (uint16_t)exitSec;
  gSettings->entryDelaySec = (uint16_t)entrySec;
  if (!Storage::save(*gSettings)) { gSettings->exitDelaySec=oldExit; gSettings->entryDelaySec=oldEntry; httpServer.send(503,"text/plain","Persistence failed; refresh and check recovery"); return; }
  httpServer.send(200,"text/plain","OK");
}
// Sets the sensitivity profile: 0=Pet-Friendly, 1=Normal, 2=High.
static void handleSetSensitivity() { if (!checkAuth()) return;
  if (!httpServer.hasArg("value")) { httpServer.send(400,"text/plain","Missing value"); return; }
  unsigned value=0;
  if (!esg15UIntArg("value",2,value)) { httpServer.send(400,"text/plain","Must be 0, 1, or 2"); return; }
  const uint8_t prior = gSettings->sensitivityProfile;
  gSettings->sensitivityProfile = (uint8_t)value;
  if (!Storage::save(*gSettings)) { gSettings->sensitivityProfile=prior; httpServer.send(503,"text/plain","Persistence failed; refresh and check recovery"); return; }
  httpServer.send(200,"text/plain","OK");
}
static void handleSetExtraRecipients() { if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="chatid2" && arg!="chatid3") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  String chatid2 = httpServer.hasArg("chatid2") ? httpServer.arg("chatid2") : String(gSettings->telegramChatId2);
  String chatid3 = httpServer.hasArg("chatid3") ? httpServer.arg("chatid3") : String(gSettings->telegramChatId3);
  if (!Esg17::cleanText(chatid2) || !Esg17::cleanText(chatid3) || chatid2.length() >= sizeof(gSettings->telegramChatId2) ||
      chatid3.length() >= sizeof(gSettings->telegramChatId3)) {
    httpServer.send(400,"text/plain","Too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  chatid2.toCharArray(gSettings->telegramChatId2, sizeof(gSettings->telegramChatId2));
  chatid3.toCharArray(gSettings->telegramChatId3, sizeof(gSettings->telegramChatId3));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  httpServer.send(200,"text/plain","OK");
}

static void handleNightOn() { if (!checkAuth()) return;
  bool wasOff = !gSettings->nightMode; // edge-detect, Vacation/Home mode may call this repeatedly even when already on
  const bool prior=gSettings->nightMode; gSettings->nightMode = true; if (!Storage::save(*gSettings)) { gSettings->nightMode=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
  bool silent = httpServer.hasArg("silent");
  if (wasOff && !silent) {
    Notify::sendTextMessage("🌙 Night Mode Enabled\n\nSystem will auto-arm between 10 PM and 7 AM.");
  }
}
static void handleNightOff() { if (!checkAuth()) return;
  bool wasOn = gSettings->nightMode;
  const bool prior=gSettings->nightMode; gSettings->nightMode = false; if (!Storage::save(*gSettings)) { gSettings->nightMode=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
  bool silent = httpServer.hasArg("silent");
  if (wasOn && !silent) {
    Notify::sendTextMessage("🌙 Night Mode Disabled");
  }
}
// Formats a duration in seconds as whichever unit reads most naturally
// (seconds under a minute, minutes under an hour, hours+minutes under
// a day, otherwise days) — used anywhere a "was off for X" duration
// gets shown, so it never reads as "10000 seconds".
static String formatDuration(unsigned long totalSeconds) {
  if (totalSeconds < 60) return String(totalSeconds) + (totalSeconds == 1 ? " second" : " seconds");
  unsigned long totalMinutes = totalSeconds / 60;
  if (totalMinutes < 60) return String(totalMinutes) + (totalMinutes == 1 ? " minute" : " minutes");
  unsigned long totalHours = totalMinutes / 60;
  unsigned long remMinutes = totalMinutes % 60;
  if (totalHours < 24) {
    String s = String(totalHours) + (totalHours == 1 ? " hour" : " hours");
    if (remMinutes > 0) s += " " + String(remMinutes) + (remMinutes == 1 ? " minute" : " minutes");
    return s;
  }
  unsigned long totalDays = totalHours / 24;
  return String(totalDays) + (totalDays == 1 ? " day" : " days");
}

static void handleMute() { if (!checkAuth()) return;
  const bool prior=gSettings->alarmEnabled;
  gSettings->alarmEnabled = false;
  if (!Storage::save(*gSettings)) { gSettings->alarmEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  *gMuteStartMillis = millis();
  httpServer.send(200,"text/plain","OK");
  Notify::sendTextMessage("🔕 Telegram Alerts Paused\n\nPaused since: " + Notify::currentTimeString() +
                           "\nTelegram notifications are OFF until you resume them manually. The buzzer is unaffected, control it from the buzzer unit's own dashboard.", true);
}
static void handleUnmute() { if (!checkAuth()) return;
  unsigned long elapsed = (millis()-*gMuteStartMillis)/1000;
  const bool prior=gSettings->alarmEnabled;
  gSettings->alarmEnabled = true;
  if (!Storage::save(*gSettings)) { gSettings->alarmEnabled=prior; httpServer.send(503,"text/plain","Persistence failed; recovery required"); return; }
  httpServer.send(200,"text/plain","OK");
  bool silent = httpServer.hasArg("silent");
  if (!silent) {
    Notify::sendTextMessage("🔔 Telegram Alerts Resumed\n\nAlerts were paused for " + formatDuration(elapsed) +
                             ".\nTelegram notifications are fully active again.");
  }
}
static void handleTestModeOn() { if (!checkAuth()) return;
  Notify::setTestMode(true);
  httpServer.send(200,"text/plain","OK");
  if (!httpServer.hasArg("silent")) {
    Notify::sendTextMessage("🧪 Test Mode Started\n\nWalk in front of the sensor to verify the full chain. Every alert while this is on is tagged as a test.");
  }
}
static void handleTestModeOff() { if (!checkAuth()) return;
  Notify::setTestMode(false);
  httpServer.send(200,"text/plain","OK");
  if (!httpServer.hasArg("silent")) {
    Notify::sendTextMessage("✅ Test Mode Ended");
  }
}
static void handleEstopToggle() { if (!checkAuth()) return;
  bool activating = !*gEStopActive;
  if (activating) {
    *gEStopActive = true;
    *gEStopStartMillis = millis();
    Alarm::emergencyStop(*gSettings);
  } else {
    *gEStopActive = false;
  }
  httpServer.send(200,"text/plain","OK");
  if (activating) {
    long resumeIn = (long)EMERGENCY_STOP_DURATION_MIN*60;
    Notify::sendTextMessage("⛔ Emergency Stop Activated\n\nDuration: " + String(EMERGENCY_STOP_DURATION_MIN) +
                             " minutes\nActivated: " + Notify::currentTimeString() +
                             "\nAuto-resumes at: " + Notify::timeStringPlusSeconds(resumeIn));
  } else {
    Notify::sendTextMessage("✅ Emergency Stop Disabled\n\nMonitoring resumed manually at " + Notify::currentTimeString());
  }
}

static void handleSetWifi() {
  // The setup hotspot is not an authentication boundary. A secure build
  // requires wired login and TLS; a legacy AP must be provisioned over USB.
  if (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) {
#if !1 || !1
    httpServer.send(403,"text/plain","USB provisioning required"); return;
#endif
  }
  if (!checkAuth()) return;
  for(unsigned i=0;i<httpServer.args();++i) {
    const String arg=httpServer.argName(i);
    if (arg!="ssid" && arg!="password") { httpServer.send(400,"text/plain","Unexpected configuration argument"); return; }
    for(unsigned j=0;j<i;++j) if (httpServer.argName(j)==arg) { httpServer.send(400,"text/plain","Duplicate configuration argument"); return; }
  }
  if (!httpServer.hasArg("ssid")) { httpServer.send(400,"text/plain","Missing ssid"); return; }
  String ssid = httpServer.arg("ssid");
  String password = httpServer.arg("password");
  if (!Esg17::cleanText(ssid) || !Esg17::cleanText(password) || ssid.length()==0 || ssid.length()>=sizeof(gSettings->wifiSSID) || password.length()>=sizeof(gSettings->wifiPassword)) {
    httpServer.send(400,"text/plain","SSID/password empty or too long"); return;
  }
  Esg17::LiveConfigGuard<Settings> configGuard(*gSettings);
  if (!configGuard.ready()) { httpServer.send(503,"text/plain","Insufficient memory; configuration unchanged"); return; }
  ssid.toCharArray(gSettings->wifiSSID, sizeof(gSettings->wifiSSID));
  password.toCharArray(gSettings->wifiPassword, sizeof(gSettings->wifiPassword));
  if (!Storage::save(*gSettings)) { httpServer.send(503,"text/plain","Persistence failed; live configuration restored; recovery required"); return; }
  configGuard.commit();
  recordShutdownTimestamp();
  httpServer.send(200,"text/plain","OK - restarting");
  Notify::sendTextMessage("📶 WiFi Settings Updated\n\nNew SSID: " + ssid + "\nReconnecting now...");
  delay(500);
  ESP.restart();
}

namespace DashboardServer {

void begin(Settings *settingsPtr, bool *armedPtr, bool *armedByNightModePtr, float *lastDistanceCmPtr,
           bool *emergencyStopActivePtr, unsigned long *emergencyStopStartMillisPtr,
           unsigned long *muteStartMillisPtr) {
  gSettings = settingsPtr;
  gArmed = armedPtr;
  gArmedByNightMode = armedByNightModePtr;
  gLastDistanceCm = lastDistanceCmPtr;
  gEStopActive = emergencyStopActivePtr;
  gEStopStartMillis = emergencyStopStartMillisPtr;
  gMuteStartMillis = muteStartMillisPtr;

#if 1
#if 1
  // Fresh or physically requested AP provisioning. No factory login and no HTTP fallback.
  httpServer.on("/pair/family", HTTP_POST, []() { 
    if ((WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) || Esg13Direct::enabled() || Esg14::active() || !gSettings->wifiSSID[0] || !gSettings->dashboardUsername[0] || !gSettings->dashboardPassword[0] ||
        !EsgFamily::homeLan(httpServer) || httpServer.args()!=1 || httpServer.arg("mode")!="local" ||
        !Esg06::mutationAllowed(httpServer,WiFi.localIP().toString())) {
      httpServer.send(403,"text/plain","Home LAN required"); return;
    }
    httpServer.sendHeader("Cache-Control","no-store");
    httpServer.send(200,"text/plain",String("sensor:esg-family:")+EsgFamily::token());
  });
  httpServer.on("/pair/enroll", HTTP_POST, []() {
    if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT)) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup AP required")); return; }
    // The one-time code is checked only inside the private HTTPS server.
    if (gSettings->wifiSSID[0] != 0 || httpServer.args() != 1 || httpServer.arg("code") != "auto" || httpServer.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(httpServer,WiFi.softAPIP().toString()) || !EsgSetupCode::claim(httpServer.client().remoteIP())) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup claim rejected or expired")); return;
    }
    const char hexDigits[] = "0123456789abcdef";
    String key;
    if (!key.reserve(64)) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Enrollment unavailable")); return; }
    for (size_t i = 0; i < sizeof(EsgRuntime::identityKey); ++i) {
      const uint8_t value = EsgRuntime::identityKey[i];
      key += hexDigits[value >> 4]; key += hexDigits[value & 15];
    }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", String("sensor:") + key);
  });
  httpServer.on("/pair/wifi-scan", HTTP_GET, []() {
    if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) || WiFi.status() == WL_CONNECTED) { httpServer.send_P(403, PSTR("text/plain"), PSTR("setup only")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    if (!EsgConnectivity::requestSetupScan()) { httpServer.send_P(202, PSTR("text/plain"), PSTR("pending")); return; }
    httpServer.send(200, "text/plain", EsgConnectivity::setupScanText());
  });
  httpServer.on("/pair/setup", HTTP_GET, []() {
    Serial.printf("[TLS] Sensor setup GET reached; heap=%lu; maxblock=%lu\n", (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
    if (!(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT)) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup AP required")); return; }
    const String epoch = EsgIdentity::bootEpoch();
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(epoch.length() == 32 ? 200 : 503, "text/plain", epoch);
  });
  httpServer.on("/pair/setup", HTTP_POST, []() {
    static bool committed = false;
    if (committed || !(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) || gSettings->wifiSSID[0] != 0 || httpServer.client().localIP() != WiFi.softAPIP() || !Esg06::mutationAllowed(httpServer,WiFi.softAPIP().toString()) || !EsgSetupCode::claimActive(httpServer.client().remoteIP())) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup AP required")); return; }
    if (httpServer.args() != 7 || !httpServer.hasArg("ssid") || !httpServer.hasArg("wifiPassword") ||
        !httpServer.hasArg("username") || !httpServer.hasArg("loginPassword") || !httpServer.hasArg("name") ||
        !httpServer.hasArg("epoch") || !httpServer.hasArg("mac")) { httpServer.send_P(400, PSTR("text/plain"), PSTR("Invalid setup fields")); return; }
    const String ssid = httpServer.arg("ssid"), wifiPass = httpServer.arg("wifiPassword");
    const String user = httpServer.arg("username"), login = httpServer.arg("loginPassword"), name = httpServer.arg("name");
    const String epoch = httpServer.arg("epoch");
    auto clean = [](const String &value) {
      for (size_t i = 0; i < value.length(); ++i) {
        const uint8_t c = (uint8_t)value[i];
        if (c < 32 || c == 127) return false;
      }
      return true;
    };
    if (ssid.length() == 0 || ssid.length() >= sizeof(gSettings->wifiSSID) || wifiPass.length() >= sizeof(gSettings->wifiPassword) ||
        user.length() == 0 || user.length() >= sizeof(gSettings->dashboardUsername) || user.indexOf(':') >= 0 ||
        login.length() < 12 || login.length() >= sizeof(gSettings->dashboardPassword) || name.length() == 0 || name.length() >= sizeof(gSettings->deviceName) ||
        !clean(ssid) || !clean(wifiPass) || !clean(user) || !clean(login) || !clean(name)) {
      httpServer.send_P(400, PSTR("text/plain"), PSTR("Invalid setup values")); return;
    }
    if (!EsgIdentity::validNonce(epoch) || epoch != EsgIdentity::bootEpoch()) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Expired setup challenge")); return; }
    auto field = [](const String &value) { return String(value.length()) + ":" + value; };
    const String message = String("esg-setup-v1:sensor:") + epoch + field(ssid) + field(wifiPass) + field(user) + field(login) + field(name);
    if (!EsgIdentity::equalMac(httpServer.arg("mac"), EsgIdentity::sign(message))) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Setup authentication failed")); return; }
    Esg17::LiveConfigGuard<Settings> setupGuard(*gSettings);
    if (!setupGuard.ready()) { httpServer.send(503,"text/plain","Setup memory unavailable"); return; }
    ssid.toCharArray(gSettings->wifiSSID, sizeof(gSettings->wifiSSID));
    wifiPass.toCharArray(gSettings->wifiPassword, sizeof(gSettings->wifiPassword));
    user.toCharArray(gSettings->dashboardUsername, sizeof(gSettings->dashboardUsername));
    login.toCharArray(gSettings->dashboardPassword, sizeof(gSettings->dashboardPassword));
    name.toCharArray(gSettings->deviceName, sizeof(gSettings->deviceName));
    if (!Storage::save(*gSettings)) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Setup persistence failed")); return; }
    setupGuard.commit();
    committed = true;
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send_P(200, PSTR("text/plain"), PSTR("Setup persisted; restarting"));
    delay(500);
    ESP.restart();
  });
#endif
  httpServer.on("/pair/proof", HTTP_GET, []() {
    String proof = EsgIdentity::proof("sensor", httpServer.arg("nonce"));
    if (httpServer.args() != 1 || proof.length() != 64) { httpServer.send_P(400, PSTR("text/plain"), PSTR("Invalid challenge")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", proof);
  });
#endif
#if 1
  httpServer.on("/pair/alarm", HTTP_GET, []() {
    String n = httpServer.arg("nonce");
    if (httpServer.args() != 2 || !EsgIdentity::validNonce(n) || !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-alarm-query-v1:sensor:" + n))) { httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return; }
    String active = (Alarm::reportableActive()) ? "1" : "0";
    String count = String((uint32_t)(Alarm::reportedAlarmCount()));
    String proof = EsgIdentity::alarmProof("sensor", n, active, count);
    if (proof.length() != 64) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", active + "|" + count + "|" + proof);
  });
#endif
#if 1
  httpServer.on("/pair/alarm/v2", HTTP_GET, []() {
    const String n = httpServer.arg("nonce");
    if (httpServer.args() != 2 || !EsgIdentity::validNonce(n) ||
        !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-alarm-query-v2:sensor:" + n))) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return;
    }
    const String epoch = EsgIdentity::bootEpoch();
    const String active = (Alarm::reportableActive()) ? "1" : "0";
    const String count = String((uint32_t)(Alarm::reportedAlarmCount()));
    const String proof = EsgIdentity::sign("esg-alarm-v2:sensor:" + n + ":" + epoch + ":" + active + ":" + count);
    if (epoch.length() != 32 || proof.length() != 64) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", epoch + "|" + active + "|" + count + "|" + proof);
  });
#endif
#if 1
  httpServer.on("/pair/control/challenge", HTTP_POST, []() {
    const String client = httpServer.arg("client");
    if (httpServer.args() != 2 || !EsgIdentity::validNonce(client) ||
        !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-control-challenge-v1:sensor:" + client))) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return;
    }
    if (esgControlNonce.length() && millis() - esgControlAt < 8000UL) { httpServer.send_P(409, PSTR("text/plain"), PSTR("Challenge busy")); return; }
    uint8_t raw[16]; ESP.random(raw, sizeof(raw));
    const char hex[] = "0123456789abcdef";
    esgControlNonce = "";
    if (!esgControlNonce.reserve(32)) { httpServer.send_P(503, PSTR("text/plain"), PSTR("Nonce unavailable")); return; }
    for (size_t i=0; i<sizeof(raw); ++i) { esgControlNonce += hex[raw[i]>>4]; esgControlNonce += hex[raw[i]&15]; }
    esgControlAt = millis();
    const String proof = EsgIdentity::sign("esg-control-server-v1:sensor:" + client + ":" + esgControlNonce);
    if (proof.length() != 64) { esgControlNonce = ""; httpServer.send_P(503, PSTR("text/plain"), PSTR("Proof unavailable")); return; }
    httpServer.sendHeader("Cache-Control", "no-store");
    httpServer.send(200, "text/plain", esgControlNonce + "|" + proof);
  });
  httpServer.on("/pair/control", HTTP_POST, []() {
    const String action = httpServer.arg("action");
    const String silent = httpServer.arg("quiet");
    const String nonce = httpServer.arg("nonce");
    if (httpServer.args() != 4 || (action != "arm" && action != "disarm") || (silent != "0" && silent != "1") ||
        !EsgIdentity::validNonce(nonce) || nonce != esgControlNonce || millis() - esgControlAt >= 8000UL ||
        !EsgIdentity::equalMac(httpServer.arg("proof"), EsgIdentity::sign("esg-control-request-v1:sensor:" + nonce + ":" + action + ":" + silent))) {
      httpServer.send_P(403, PSTR("text/plain"), PSTR("Authentication required")); return;
    }
    esgControlNonce = "";
    esgControlRequestNonce = nonce; esgControlAction = action; esgControlSilent = silent == "1";
    esgControlAuthorized = true;
    if (action == "arm") handleArm(); else if (action == "disarm") handleDisarm(); else {}
    esgControlAuthorized = false; esgControlRequestNonce = ""; esgControlAction = "";
  });
#endif
  // ESG-P02 heap: one exact-method dispatcher instead of 42 heap-owned route objects.
  // Pairing and signed OTA retain their dedicated core handlers.
  const unsigned long heapBeforeCompactRoutes = ESP.getFreeHeap();
  httpServer.onNotFound([]() {
    const String &path = httpServer.uri();
    const HTTPMethod method = httpServer.method();
    if (method == HTTP_GET && path.length() == sizeof("/") - 1 && strcmp_P(path.c_str(), PSTR("/")) == 0) { handleRoot(); return; }
    if (method == HTTP_GET && path.length() == sizeof("/status") - 1 && strcmp_P(path.c_str(), PSTR("/status")) == 0) { handleStatus(); return; }
    if (method == HTTP_OPTIONS && path.length() == sizeof("/status") - 1 && strcmp_P(path.c_str(), PSTR("/status")) == 0) { handleStatusOptions(); return; }
    if (method == HTTP_GET && path.length() == sizeof("/systemsettings") - 1 && strcmp_P(path.c_str(), PSTR("/systemsettings")) == 0) { handleSystemSettings(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/arm") - 1 && strcmp_P(path.c_str(), PSTR("/arm")) == 0) { handleArm(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/disarm") - 1 && strcmp_P(path.c_str(), PSTR("/disarm")) == 0) { handleDisarm(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/applymode") - 1 && strcmp_P(path.c_str(), PSTR("/applymode")) == 0) { handleApplyMode(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setmode") - 1 && strcmp_P(path.c_str(), PSTR("/setmode")) == 0) { handleSetMode(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setnotifyother") - 1 && strcmp_P(path.c_str(), PSTR("/setnotifyother")) == 0) { handleSetNotifyOther(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setnightschedule") - 1 && strcmp_P(path.c_str(), PSTR("/setnightschedule")) == 0) { handleSetNightSchedule(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/test") - 1 && strcmp_P(path.c_str(), PSTR("/test")) == 0) { handleTest(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/identify") - 1 && strcmp_P(path.c_str(), PSTR("/identify")) == 0) { handleIdentify(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/panic") - 1 && strcmp_P(path.c_str(), PSTR("/panic")) == 0) { handlePanic(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/stop") - 1 && strcmp_P(path.c_str(), PSTR("/stop")) == 0) { handleStop(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/calibrate") - 1 && strcmp_P(path.c_str(), PSTR("/calibrate")) == 0) { handleCalibrate(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setwifi") - 1 && strcmp_P(path.c_str(), PSTR("/setwifi")) == 0) { handleSetWifi(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/settelegram") - 1 && strcmp_P(path.c_str(), PSTR("/settelegram")) == 0) { handleSetTelegram(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/removetelegram") - 1 && strcmp_P(path.c_str(), PSTR("/removetelegram")) == 0) { handleRemoveTelegram(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setextrarecipients") - 1 && strcmp_P(path.c_str(), PSTR("/setextrarecipients")) == 0) { handleSetExtraRecipients(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setdelays") - 1 && strcmp_P(path.c_str(), PSTR("/setdelays")) == 0) { handleSetDelays(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setsensitivity") - 1 && strcmp_P(path.c_str(), PSTR("/setsensitivity")) == 0) { handleSetSensitivity(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/settrigger") - 1 && strcmp_P(path.c_str(), PSTR("/settrigger")) == 0) { handleSetTrigger(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/buzzer/on") - 1 && strcmp_P(path.c_str(), PSTR("/buzzer/on")) == 0) { handleBuzzerOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/buzzer/off") - 1 && strcmp_P(path.c_str(), PSTR("/buzzer/off")) == 0) { handleBuzzerOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setbuzzertimes") - 1 && strcmp_P(path.c_str(), PSTR("/setbuzzertimes")) == 0) { handleSetBuzzerTimes(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setdeviceinfo") - 1 && strcmp_P(path.c_str(), PSTR("/setdeviceinfo")) == 0) { handleSetDeviceInfo(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setbuzzerips") - 1 && strcmp_P(path.c_str(), PSTR("/setbuzzerips")) == 0) { handleSetBuzzerIps(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/removebuzzerip") - 1 && strcmp_P(path.c_str(), PSTR("/removebuzzerip")) == 0) { handleRemoveBuzzerIp(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setsiblings") - 1 && strcmp_P(path.c_str(), PSTR("/setsiblings")) == 0) { handleSetSiblings(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/setauth") - 1 && strcmp_P(path.c_str(), PSTR("/setauth")) == 0) { handleSetAuth(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/factoryreset") - 1 && strcmp_P(path.c_str(), PSTR("/factoryreset")) == 0) { handleFactoryReset(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/nightmode/on") - 1 && strcmp_P(path.c_str(), PSTR("/nightmode/on")) == 0) { handleNightOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/nightmode/off") - 1 && strcmp_P(path.c_str(), PSTR("/nightmode/off")) == 0) { handleNightOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/mute") - 1 && strcmp_P(path.c_str(), PSTR("/mute")) == 0) { handleMute(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/testmode/on") - 1 && strcmp_P(path.c_str(), PSTR("/testmode/on")) == 0) { handleTestModeOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/testmode/off") - 1 && strcmp_P(path.c_str(), PSTR("/testmode/off")) == 0) { handleTestModeOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/unmute") - 1 && strcmp_P(path.c_str(), PSTR("/unmute")) == 0) { handleUnmute(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/estop/toggle") - 1 && strcmp_P(path.c_str(), PSTR("/estop/toggle")) == 0) { handleEstopToggle(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/oled/on") - 1 && strcmp_P(path.c_str(), PSTR("/oled/on")) == 0) { handleOledOn(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/oled/off") - 1 && strcmp_P(path.c_str(), PSTR("/oled/off")) == 0) { handleOledOff(); return; }
    if (method == HTTP_POST && path.length() == sizeof("/restart") - 1 && strcmp_P(path.c_str(), PSTR("/restart")) == 0) { handleRestart(); return; }
    httpServer.send_P(404, PSTR("text/plain"), PSTR("Not found"));
  });

  Serial.printf_P(PSTR("[ESG-HEAP] compact routes=42 before=%lu after=%lu maxblock=%lu\n"),
      heapBeforeCompactRoutes, (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
  // Unsigned network OTA blocked; wired service recovery only until signing is provisioned.
  httpServer.on("/pair/peer", HTTP_POST, [](){
    if(!checkAuth())return;
    if(!(gArmed && !*gArmed && !Alarm::isActive() && !Alarm::deliveryPending() && WiFiManager::getMode()!=WiFiManager::MODE_ACCESS_POINT && WiFi.status()==WL_CONNECTED)){httpServer.send(409,"text/plain","Disarm or pause before linking");return;}
    if(httpServer.args()!=2||!httpServer.hasArg("key")||!httpServer.hasArg("publicKey")){httpServer.send(400,"text/plain","Invalid peer fields");return;}
    const String keyText=httpServer.arg("key"),pubText=httpServer.arg("publicKey");
    if(keyText.length()!=64||pubText.length()>1024||pubText.length()%2 ||pubText.length()<128){httpServer.send(400,"text/plain","Invalid key size");return;}
    auto hex=[](char c)->int{return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;};
    uint8_t peerKey[32],spki[512];
    auto decode=[&](const String &s,uint8_t *out)->bool{for(unsigned i=0;i<s.length()/2;++i){int a=hex(s[2*i]),b=hex(s[2*i+1]);if(a<0||b<0)return false;out[i]=uint8_t((a<<4)|b);}return true;};
    if(!decode(keyText,peerKey)||!decode(pubText,spki)){httpServer.send(400,"text/plain","Invalid key encoding");return;}
    int slot=EsgRuntime::appendPeer(peerKey,spki,pubText.length()/2);memset(peerKey,0,sizeof(peerKey));
    if(slot<1){httpServer.send(409,"text/plain","Peer rejected or storage unavailable");return;}
    httpServer.sendHeader("Cache-Control","no-store");httpServer.send(200,"text/plain",String("PEER_SAVED_REBOOT_REQUIRED:")+slot);
  });
  httpServer.on("/update", HTTP_ANY, []() { httpServer.send_P(503, PSTR("text/plain"), PSTR("Legacy OTA disabled")); });
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::registerRoute(httpServer, [](){ return gArmed && !*gArmed && !Alarm::isActive() && !Alarm::deliveryPending() && WiFi.status()==WL_CONNECTED && WiFiManager::getMode()!=WiFiManager::MODE_ACCESS_POINT; }, [](){
    return (httpServer.method()==HTTP_GET || Esg06::mutationAllowed(httpServer,httpServer.client().localIP().toString())) &&
      gSettings && strlen(gSettings->dashboardUsername) && strlen(gSettings->dashboardPassword) &&
      strcmp(gSettings->dashboardPassword,DEFAULT_DASHBOARD_PASSWORD)!=0 && httpServer.authenticate(gSettings->dashboardUsername,gSettings->dashboardPassword);
  });
#endif

#if 1
  if(EsgRuntime::privateKey()->isEC()) httpServer.getServer().setECCert(EsgRuntime::certificate(),BR_KEYTYPE_EC,EsgRuntime::privateKey());
  else httpServer.getServer().setRSACert(EsgRuntime::certificate(),EsgRuntime::privateKey());
  httpServer.getServer().setCache(&esgLanTlsSessions);
  // Setup requests are short. Reserve enough space for normal TLS ClientHello
  // and provisioning records while leaving heap for BearSSL RSA handshake.
  // Keep full default buffers on the normal LAN dashboard/OTA path.
  const bool setupAtBoot = (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  // ESG-TLS-LAN-v1: reuse the existing setup buffer profile on both AP and LAN.
  httpServer.getServer().setBufferSizes(4096 + 325, 1024 + 85);
  Serial.printf("[ESG-TLS] rx=4421 tx=1109 mode=%s heap=%lu maxblock=%lu\n",
      setupAtBoot ? "AP" : "LAN",
      static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
  Serial.printf("[TLS] Sensor RSA key=%s; setup buffers=%s; heap=%lu; maxblock=%lu\n",
                EsgRuntime::privateKey()->isRSA() ? "YES" : "NO", setupAtBoot ? "reduced" : "reduced",
                (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize());
#endif
  httpServer.collectHeaders("Accept-Encoding", "If-None-Match", "Origin", "Referer", "Sec-Fetch-Site", "X-ESG-Intent");
  httpServer.begin();
#if 1
  Serial.println(F("[WEB] HTTPS server started on port 443 (TLS setup fix v1)."));
#else
  Serial.println(F("[WEB] HTTP development server started on port 80."));
#endif
}

void handleClient() {
#if 1
  // Log setup heap health, not credentials. A route log confirms HTTP
  // was reached; idle logging alone does not prove successful TLS.
  static unsigned long lastTlsHeapLog = 0;
  if ((WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT) && millis() - lastTlsHeapLog >= 5000UL) {
    lastTlsHeapLog = millis();
    Serial.printf("[TLS] Sensor setup idle; heap=%lu; maxblock=%lu; frag=%u%%\n",
                  (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMaxFreeBlockSize(),
                  (unsigned int)ESP.getHeapFragmentation());
  }
#endif
  // ESG network recovery: rebind on interface/IP transition, never downgrade TLS.
  {
    static bool esgSeenInterface = false;
    static uint8_t esgPreviousInterface = 0;
    static uint32_t esgPreviousAddress = 0;
    static unsigned long esgLastNetLog = 0;
    if(Esg14::active()) {
      if(!esgSeenInterface || esgPreviousInterface!=0){httpServer.stop();esgSeenInterface=true;esgPreviousInterface=0;esgPreviousAddress=0;}
      return;
    }
    const bool esgAp = (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
    const IPAddress esgIp = esgAp ? WiFi.softAPIP() : WiFi.localIP();
    const uint32_t esgAddress = static_cast<uint32_t>(esgIp);
    const uint8_t esgInterface = esgAp ? (esgAddress ? 1 : 0) :
        ((WiFi.status() == WL_CONNECTED && esgAddress != 0) ? 2 : 0);
    const uint32_t esgActiveAddress = esgInterface ? esgAddress : 0;
    if (!esgSeenInterface || esgInterface != esgPreviousInterface || esgActiveAddress != esgPreviousAddress) {
      esgSeenInterface = true;
      esgPreviousInterface = esgInterface;
      esgPreviousAddress = esgActiveAddress;
      {
        // begin() closes the old listener and reopens on the configured port.
        // Do not call the application route registration routine again.
        httpServer.stop();
        if (esgInterface != 0) httpServer.begin();
      }
      Serial.printf("[ESG-NET] interface=%u ip=%s mask=%s gateway=%s mac=%s heap=%lu maxblock=%lu\n",
          static_cast<unsigned>(esgInterface), esgIp.toString().c_str(),
          WiFi.subnetMask().toString().c_str(), WiFi.gatewayIP().toString().c_str(), WiFi.macAddress().c_str(),
          static_cast<unsigned long>(ESP.getFreeHeap()), static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
    if (millis() - esgLastNetLog >= 60000UL) {
      esgLastNetLog = millis();
      Serial.printf("[ESG-NET] status=%d ip=%s heap=%lu maxblock=%lu\n", static_cast<int>(WiFi.status()),
          esgIp.toString().c_str(), static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
  EsgConnectivity::poll(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
  // A saved SSID is treated conservatively as commissioned. Never reopen AP on a router outage; use existing physical recovery.
  EsgConnectivity::pollSetupScan(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
#if 1
  {
    static unsigned long esgTlsLastProbe = 0;
    static bool esgTlsProbeSeen = false;
    if (WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT && httpServer.getServer().hasClient() && (!esgTlsProbeSeen || millis() - esgTlsLastProbe >= 1000UL)) {
      esgTlsProbeSeen = true;
      esgTlsLastProbe = millis();
      Serial.printf("[ESG-TLS] pending TCP; heap=%lu maxblock=%lu\n",
          static_cast<unsigned long>(ESP.getFreeHeap()),
          static_cast<unsigned long>(ESP.getMaxFreeBlockSize()));
    }
  }
#endif
  const uint32_t esgServeStart = millis();
  httpServer.handleClient();
  const uint32_t esgServeElapsed = millis() - esgServeStart;
  static uint32_t esgLastSlowServeLog = 0;
  if (esgServeElapsed >= 1000UL &&
      (esgLastSlowServeLog == 0 || millis() - esgLastSlowServeLog >= 10000UL)) {
    esgLastSlowServeLog = millis();
    Serial.printf("[ESG-PERF] role=sensor webMs=%lu heap=%lu maxblock=%lu\n",
        (unsigned long)esgServeElapsed, (unsigned long)ESP.getFreeHeap(),
        (unsigned long)ESP.getMaxFreeBlockSize());
  }
#if 1
  esgLanHint(WiFiManager::getMode() == WiFiManager::MODE_ACCESS_POINT);
#endif
#if 1 && __has_include("esg_ota_public_key.h")
  EsgMaintenance::tick(gArmed && !*gArmed && !Alarm::isActive() && !Alarm::deliveryPending() && WiFi.status()==WL_CONNECTED && WiFiManager::getMode()!=WiFiManager::MODE_ACCESS_POINT);
#endif
}
bool maintenanceCommand(const String &line) {
#if 1 && __has_include("esg_ota_public_key.h")
  if (line=="OTAIDENTITY") { Serial.println(FPSTR(EsgMaintenance::imageIdentity)); return true; }
#endif
  (void)line; return false;
}

}
