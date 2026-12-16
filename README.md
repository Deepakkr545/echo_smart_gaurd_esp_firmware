# Echo Smart Guard firmware

Firmware 1.4.0 for two ESP8266 units (NodeMCU 1.0, 4 MB flash):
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

## Recovery on the device
| Action | Result |
|---|---|
| On for 3 to 12 seconds, off; 3 times; then leave on | The owner can enter a new Wi-Fi for 5 minutes. Nothing is erased |
| The same 6 times | Erases everything |
| Buzzer button, short press | Silence |
| Buzzer button, 5 seconds | Same as 3 power cycles |
| Buzzer button, 15 seconds | Erases everything |

After 4 crashes in a row a unit starts in safe mode. It then only accepts a signed update and does not protect.

## Label codes (optional, for units you sell)
Open the serial monitor at 115200 baud on a new unit, send `SETUPCODE`, and print the 12 characters on its label.
From then on, setup asks for this code.

## Release
1. Raise `FIRMWARE_VERSION` in `shared/EsgShared/src/esg_version.h` and build both units.
2. `python tools/make_release.py --help` shows how to sign the image and write the manifest. The private key stays outside this folder.
3. Create a GitHub release `sensor-v<version>` or `buzzer-v<version>` with the signed image, then publish the manifest.

The signature key must match `esg_ota_<unit>_public.der` in the app. A unit never installs an older version.

## Limits to know
- The ESP8266 has room for one firmware. A bad release cannot switch back by itself, so test on a spare unit first.
- Without the router, only the first Sensor linked to a Buzzer can sound it.
- Times use UTC+5:30. Change `ESG_GMT_OFFSET_SEC` in `esg_version.h` for another zone.
- Telegram accepts one program that reads messages for each bot, so one Sensor answers `/status`.
