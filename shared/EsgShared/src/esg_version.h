#pragma once
// One release number for both units. Raise it for every signed release.
#define FIRMWARE_VERSION "1.6.0"

// Sensors and Buzzers up to 1.4.0 exchange alarm messages over HTTPS. While this
// is 1, new units still understand them, so units can be updated in any order.
// Set it to 0 for 1.6.0, after the checks under "Old alarm link" in README.md.
#ifndef ESG_LEGACY_PEER_HTTPS
#define ESG_LEGACY_PEER_HTTPS 1
#endif

// Emergency Stop lasts the same time on the Sensor and the Buzzer.
#define ESG_ESTOP_DURATION_MS (10UL * 60UL * 1000UL)

// India Standard Time (UTC+5:30).
#define ESG_GMT_OFFSET_SEC 19800
