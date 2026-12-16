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
#define SENSOR_PING_MS      70  // time between pings, including recovery time

#define SENSOR_FROZEN_THRESHOLD_SEC 30 // the same reading for this long is suspicious
#define TAMPER_SUSTAINED_SEC        12 // unusable readings for this long are reported

// ---- Detection -------------------------------------------------------------
#define INTRUSION_CONFIRM_READINGS 2 // "Normal" sensitivity

// ---- Calibration -----------------------------------------------------------
#define CALIBRATION_SAMPLE_COUNT    20
#define CALIBRATION_MIN_VALID_RATIO 0.7f

// ---- Buzzers ---------------------------------------------------------------
#define MAX_BUZZER_UNITS 5
#define DEFAULT_SHORT_TERM_BUZZER_SEC   5
#define DEFAULT_LONG_TERM_BUZZER_SEC    10
#define DEFAULT_SUSTAINED_THRESHOLD_SEC 10
#define TEST_BUZZER_DURATION_MS         5000
#define BUZZER_CHECK_PERIOD_MS          60000UL // each linked Buzzer, when possible
#define BUZZER_CHECK_MIN_GAP_MS         20000UL // between two checks

// ---- Wi-Fi setup -----------------------------------------------------------
#define WIFI_AP_SSID     "ESG-Sensor"
#define WIFI_AP_PASSWORD "12345678" // public; claiming is protected separately

#define ALIVE_SAVE_INTERVAL_MS 21600000UL // 6 hours, to limit flash wear
