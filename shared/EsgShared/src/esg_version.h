#pragma once
// One release number for both units. Raise it for every signed release.
#define FIRMWARE_VERSION "1.4.0"

// Emergency Stop lasts the same time on the Sensor and the Buzzer.
#define ESG_ESTOP_DURATION_MS (10UL * 60UL * 1000UL)

// India Standard Time (UTC+5:30).
#define ESG_GMT_OFFSET_SEC 19800
