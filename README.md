# Echo Smart Guard firmware

Firmware 1.6.0 for two ESP8266 units (NodeMCU 1.0, 4 MB flash):
- `ESG_Sensor_Unit`: measures distance, decides about alarms, tells the Buzzers and Telegram.
- `ESG_Buzzer_Unit`: makes the sound.
- `shared/EsgShared`: code both units use. Change it here only.

## Build
**PlatformIO:** `pio run -d ESG_Sensor_Unit -e nodemcuv2` (same for the Buzzer).
Check memory use with `python tools/check_size.py <firmware.elf> <xtensa-lx106-elf-size>`.

**Arduino IDE:** run this once, so that the IDE finds the shared code:
```
powershell -ExecutionPolicy Bypass -File tools\setup_arduino_ide.ps1
```
Then open a unit and choose: NodeMCU 1.0, CPU 160 MHz, Flash 4MB (FS:2MB OTA:~1019KB), MMU 32KB cache + 32KB IRAM.

**Logic tests on a PC:** `sh tests/run.sh` (needs a C++17 compiler).

## Update from older firmware
Settings of the last released version are taken over. Older ones are not: the unit keeps them untouched and asks for a new setup.
The first update from 1.3.x works over Wi-Fi with a signed image, or with a cable.

Units with 1.5.x understand the alarm link of 1.3.0 to 1.4.0 as well, so a Sensor and its Buzzers can be updated in any order.

## Sensor to Buzzer messages
One encrypted UDP packet each way on port 5683: CoAP with OSCORE (RFC 8613). `shared/EsgShared/src/esg_oscore.h` explains it; `tests/run.sh` checks it against the RFC's own examples, old packets, restarts and changed bytes.
A lost packet is repeated after 60 ms, then less often. The Sensor also asks each Buzzer every 2.5 seconds whether it is there; after 3 checks without an answer, about 7 seconds, it reports the Buzzer as offline. The router must let devices on the Wi-Fi talk to each other, as before.
A new Sensor tries the packet first. A Buzzer that does not know it gets the same command over HTTPS. The event ID makes a Buzzer sound only once.

## Mode sync between units
Linked units keep the same mode without the phone, the internet or the router (`shared/EsgShared/src/mode_sync.h`).
- Every mode change gets a stamp: a revision that only goes up (the time of the change when the clock is known) and an origin number from the unit ID for ties.
- The Sensor adds its stamp to the encrypted check it sends each Buzzer every 2.5 seconds (`ms=`), and the Buzzer answers with its own. The newer stamp wins on both sides, so a unit that was off takes the newest mode at its first check. A Buzzer passes it on to its other Sensors.
- Only units that share a pair key take part. No extra packet is sent. Flash is written only when the stamp changes; it survives restarts and power cuts, and Erase removes it.
- The app repeats a missed change with `&rev=`; a unit that already has something newer answers 409 and keeps it. Units with older firmware ignore `ms=` and get the usual reply.
- A Sensor that cannot arm (not calibrated) keeps the stamp but stays in its mode; the app lists it as not applied.

## Old alarm link: how to retire it
The HTTPS link is kept by `ESG_LEGACY_PEER_HTTPS` in `esg_version.h`. Set it to 0 and the version to 1.6.0 only when all of this is true:
1. On real units with 1.5.x: alarm, long alarm, panic, STOP, test, a restart of each unit, router off, and 72 hours armed without a missed check.
2. Mixed pairs were tested both ways: a 1.4.0 Sensor with a 1.5.x Buzzer, and a 1.5.x Sensor with a 1.4.0 Buzzer.
3. Every unit in use has 1.5.0 or newer. Device diagnostics in the app then shows "Alarm link: new". Units report it as `buzzerLinks` (Sensor) and `peers[].link` (Buzzer).

The app does not offer 1.6.0 to a unit while a unit of the other kind has older firmware than 1.5.0.

## Recovery on the device
| Action | Result |
|---|---|
| On for 3 to 12 seconds, off; 3 times; then leave on | Pairing is open for 5 minutes: add the unit to the app or give it a new Wi-Fi. Nothing is erased |
| The same 6 times | Erases everything |
| Buzzer button, short press | Silence |
| Buzzer button, 5 seconds | Same as 3 power cycles |
| Buzzer button, 15 seconds | Erases everything |

After 4 crashes in a row a unit starts in safe mode. It then only accepts a signed update and does not protect.

## Adding a unit to the app
There is no permanent owner. A new unit only needs the Wi-Fi password. Another account adds a unit with the 6-digit Home PIN; it gets the same login and key, so nobody loses access. `home_access.h` explains the PIN check (SPAKE2, RFC 9382) and `pairing_routes.h` the requests.

- An armed Sensor refuses PIN checks, so they never delay detection. A Buzzer refuses them while its siren runs. One check is two requests with one curve calculation each; the serial monitor shows `[ACCESS] PIN step … ms, heap …`.
- 5 wrong PINs stop new accounts for 15 minutes, then longer. Phones with access are not affected.
- Opening pairing (above) is only for a forgotten PIN. The next setup then shuts out every phone that had access. Calibration, Wi-Fi, links and settings stay.
- Units from before 1.6.0 keep their login. A phone that has access gives them the Home PIN after the update.

## Label codes (optional, for units you sell)
Open the serial monitor at 115200 baud on a new unit, send `SETUPCODE`, and print the 12 characters on its label.
From then on, setup asks for this code, so a fake device cannot take the place of the real one. Units without a label work without it.

## Release
1. Raise `FIRMWARE_VERSION` in `shared/EsgShared/src/esg_version.h` and build both units.
2. `python tools/make_release.py --help` shows how to sign the image and write the manifest. The private key stays outside this folder.
3. Create a GitHub release `sensor-v<version>` or `buzzer-v<version>` with the signed image, then publish the manifest.

The signature key must match `esg_ota_<unit>_public.der` in the app. A unit never installs an older version.

## Limits to know
- The ESP8266 has room for one firmware. A bad release cannot switch back by itself, so test on a spare unit first.
- Without the router, only the first Sensor linked to a Buzzer can sound it.
- A unit has one radio. The Buzzer looks for the router beside the private link, one channel every 2.5 seconds. The change back to the router takes the Sensor a few seconds; an alarm raised then is sent as soon as it is connected again.
- Telegram uses one connection that stays open. Only its handshake blocks, and movement ends it. A single step of it (checking a certificate, making the key) cannot be interrupted. `longestPauseMs` in `/status` shows the longest pause that really happened while armed.
- The Telegram connection needs about 6 KB of memory. A phone goes first when there is too little for both.
- Times use UTC+5:30. Change `ESG_GMT_OFFSET_SEC` in `esg_version.h` for another zone.
- Telegram accepts one program that reads messages for each bot, so one Sensor answers `/status`.
