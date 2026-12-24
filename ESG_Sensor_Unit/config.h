#pragma once
#include "esg_version.h"

// Sensor Unit settings that are fixed when the firmware is built.

#define FIRMWARE_NAME "Echo Smart Guard"
#define ESG_BUILD_ID  "ESG-RUNTIME-SENSOR"
#define DEFAULT_DEVICE_NAME "ESG Sensor"
#define SERIAL_BAUD_RATE 115200

// ---- Wiring ----------------------------------------------------------------
#define PIN_SENSOR_TRIG D5 // GPIO14
#define PIN_SENSOR_ECHO D7 // GPIO13, through the resistor divider

// ---- Ultrasonic sensor (JSN-SR04T) -----------------------------------------
#define SENSOR_MIN_RANGE_CM 20  // closer echoes are unreliable
#define SENSOR_MAX_RANGE_CM 450
#define SENSOR_US_PER_CM    58
#define SENSOR_TIMEOUT_US   ((unsigned long)(SENSOR_MAX_RANGE_CM * SENSOR_US_PER_CM) + 5000UL)
#define SENSOR_PING_MS      60  // average time between pings, including recovery time
#define SENSOR_PING_JITTER_MS 5 // each gap varies by up to this, so late echoes of earlier pings jump about
// After a first echo from inside the zone two pings follow sooner. Their gaps
// differ, so a late echo of an earlier ping seems to jump and does not count.
// At least 48 ms, so sound that bounced around a room for 16 m has faded.
#define SENSOR_QUICK_PING_A_MS 48
#define SENSOR_QUICK_PING_B_MS 51
// HW-ASSUMPTION, see echo_policy.h: the module raises its echo line even when
// no echo returns. Confirm with the bench check in README. A module that does
// not is reported as "no response" in an open area, never as healthy.

#define SENSOR_FROZEN_THRESHOLD_SEC 30 // the same reading for this long is suspicious
#define TAMPER_SUSTAINED_SEC        12 // a hardware fault (no response, stuck line) for this long is reported
#define ECHO_ENV_FAULT_SEC          60 // a covered or wet probe, or a lost wall echo, for this long is reported

// ---- Detection -------------------------------------------------------------
// Pings inside the zone before an alarm, by sensitivity.
// A quick ping counts only for the second number: pings in a row that measure
// nearly the same distance.
#define CONFIRM_PINGS_HIGH   2
#define AGREE_PINGS_HIGH     2
#define CONFIRM_PINGS_NORMAL 4
#define AGREE_PINGS_NORMAL   3
#define CONFIRM_PINGS_PET    17 // about one second

// ---- Calibration -----------------------------------------------------------
#define CALIBRATION_PING_COUNT  100 // single pings, about 6 s
// Open area: a person reflects far less sound than a wall, so the JSN-SR04T
// finds people reliably only to about 3 m.
#define OPEN_DEFAULT_TRIGGER_CM 200
#define OPEN_MAX_TRIGGER_CM     300

// ---- Buzzers ---------------------------------------------------------------
#define MAX_BUZZER_UNITS 5
#define DEFAULT_SHORT_TERM_BUZZER_SEC   5
#define DEFAULT_LONG_TERM_BUZZER_SEC    10
#define DEFAULT_SUSTAINED_THRESHOLD_SEC 10
#define TEST_BUZZER_DURATION_MS         5000
#define BUZZER_CHECK_OFTEN_MS           2500UL  // a Buzzer that answers packets
#define BUZZER_LOST_MS                  7000UL  // without an answer, after 3 checks: offline
#define BUZZER_LOST_MESSAGE_MS          60000UL // offline this long: tell the owner by Telegram
#define BUZZER_CHECK_PERIOD_MS          60000UL // a Buzzer that needs HTTPS or a change of network
#define BUZZER_CHECK_MIN_GAP_MS         20000UL // between two such checks

// ---- Wi-Fi setup -----------------------------------------------------------
#define WIFI_AP_SSID     "ESG-Sensor"
#define WIFI_AP_PASSWORD "12345678" // public; claiming is protected separately

#define PHONE_HEAP_BYTES 15000UL // free memory that a secure connection from a phone should find

#define ALIVE_SAVE_INTERVAL_MS 21600000UL // 6 hours, to limit flash wear
