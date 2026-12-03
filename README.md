
# ESP Brew Engine

## Description

ESP Brew Engine is a brew controller for ESP32, it can be used to control maish and cooking.

It is open source and build in c++ using esp-idf RTOS.

## Features

- Multiple Configurable Maish Schedules.
- Configurable PID control.
- Up to 10 Configurable Heaters.
- Up to 10 One-wire Sensors.
- Automatic Stirring / Pumping Intervals.
- Temperature logging to MQTT.
- OTA Firmware update.
- Ability to enable/disable/detect sensors at runtime.
- Ability to specify Absolute and Relative Compensation.
- Support for Celsius and Fahrenheit.
- Support for Buzzer.
- Support for Notifications.
- Speech Notificaitons via webinterface.
- Import BeerXML.
- Dark/Light Theme.
- 2 PID settings, one for mash and one for boil.
- (Optional) Hardware I2C 20x4 display.
- (Optional) Hardware control buttons.

## Grainfather app

The controller can be used with the official Grainfather app (Bluetooth LE): it emulates a
Grainfather G30 controller (heat, set point, pump, power mode, recipe sessions with mash steps,
sparge, boil additions and timers). Enable/disable via `menuconfig` → *BrewEngine Config* →
`GF_BLE_ENABLED`. Details: [components/grainfather-ble/README.md](components/grainfather-ble/README.md).

A local stop always wins: stopping in the web UI, holding the schedule button for 2 s (emergency
stop, also during an app session), overtemperature or a failed plausibility check switch the heating
off and block heating requests from the app until the app itself switches heating off.

## Safety and boil

- **Output polarity must be confirmed:** after a firmware update or factory reset, open the system
  settings, check "Invert outputs" for your wiring and save once. Until then heater, stirrer and buzzer
  pins stay high-impedance and start is refused (a wrong polarity would heat at full power from boot).
- Pin check at boot and on save: duplicate pins, flash pins (6-11), UART0 (1, 3) and input-only pins
  (34-39) as output are refused; affected outputs stay off. Strapping pins (2, 5, 12, 15) only warn.
- Heating only with a valid temperature reading. Per-sensor filter (DS18B20 85 °C/0 °C/−127 error values,
  unconfirmed jumps > 15 K), a failed read of any control sensor gives no average; control sensors that
  differ by more than 10 K for 2 min stop the program (`SENSOR_SPREAD`). Compensation is limited
  (±10 K, factor 0.8-1.2) and applied in °C.
- Overtemperature: boiling point + 8 K (max. 110 °C) on the hottest control sensor.
- Time limits: max. boil time (boil-dry protection), max. run time without a schedule, max. overtime
  (at least twice the expected heat-up time from the kettle volume).
- Plausibility checks: no rise at full power (also with fixed power/app power), rising temperature
  without heating (relay/SSR stuck), frozen reading at high power.
- Task watchdog with panic (10 s); after any restart the run can be resumed, the controller never heats
  on its own after a reboot.
- After a safety shutdown the fault must be acknowledged before the next start; alarms repeat on the
  buzzer every 30 s until acknowledged (max. 20 min). Relays switch at most every 5 s.
- Optional pump interlock (heat only while the stirrer/pump output is on).
- Optional API PIN (`X-Brew-Pin`; Stop always works without PIN) and a warning when the access point
  still uses the public default password.
- Boil: set the boiling point (lower at altitude, about −1 °C per 300 m) and the boil power in the
  PID settings. Full power up to boiling point − 1 K, then the fixed boil power, latched until the
  temperature drops below boiling point − 3 K (no full-power burst after hop additions).

Details: [docs/API.md](docs/API.md), [docs/REVIEW-2026-12.md](docs/REVIEW-2026-12.md).

## Web interface

The web interface works on desktop and phone (responsive layout: side navigation on wide screens,
bottom navigation on phones) and is served by the controller itself, it needs no internet access.

- **Control:** large temperature gauge with set point and heater power, current rest with countdown,
  program end and next notification, Pause / +5 min / Skip rest, Stop (with confirmation that states
  the consequences), step timeline, temperature chart with the planned profile and notifications.
  Start from a schedule or manually with a fixed target; start is blocked (with the reason) while
  offline, without a valid sensor reading or without a selected schedule.
- **Intervening:** target and power override are drafted first and only sent with *Apply*.
- **Alarms:** safety shutdowns (overtemperature, plausibility, sensor fault while running) open a
  persistent alarm dialog on every page; due notifications are shown as dialog with sound, speech and
  vibration. The status chip in the title bar shows temperature and state on every page; a banner
  appears when the controller cannot be reached (HTTP errors count as connection loss).
- **Safety lock:** reboot, factory reset, recovery, sensor detection, saving system/heater settings
  and clearing the log are refused by the firmware while a program is running (and disabled in the UI).
- **Schedules:** overview cards with temperature profile, editor with step and notification lists,
  reordering, duplicate, unsaved-changes warning; the running schedule cannot be deleted.
- **Brew day:** notification queue with acknowledgement (shared by all devices), alarm sound and
  screen wake lock, kettle view for a phone next to the kettle (`/kettle`), stale data indicator,
  start from any rest, resume dialog after a restart, confirmation steps (mash-in, end of rest),
  notifications relative to a rest start/end (e.g. hop additions "15 min before boil end"),
  pump on/off per rest, follow-up schedule, brew log with CSV export.
- **Recipe import** with strike temperature and hop additions relative to the boil end.

### Screenshots

![Control](images/control.png "Control (desktop, running mash)")
![Phone](images/control_phone.png "Phone: control, schedules, more")
![Schedules](images/mash_schedules.png "Schedules")
![Alarm](images/alarm.png "Safety shutdown")

Web development (simulated controller, proxy to a real device): see [web/README.md](web/README.md).

## Supported Devices

It should work with most esp32 controllers, but the easiest way is to use an esp board which already has 4 relays on it.

![Alt text](images/example_board.png "Relais Board X4")


## How to use (binary with loader)

Its recomended to flash with loader, that way you can always go into recovery mode and flash new firmwares over wifi.

https://github.com/jeroen79/esp-brew-engine/wiki/How-to-use-(binary-with-loader)


## How to use (source with loader)

Its recomended to flash with loader, that way you can always go into recovery mode and flash new firmwares.

https://github.com/jeroen79/esp-brew-engine/wiki/How-to-use-(source-with-loader)

## How to use (source without loader)

https://github.com/jeroen79/esp-brew-engine/wiki/How-to-use-(source-without-loader)


## Factory Reset

https://github.com/jeroen79/esp-brew-engine/wiki/Factory-Reset


## Wifi

To configure wifi either do idf.py menuconfig, and configure wifi SSID and password, or let esp-brew-engine start an access point wich you can connect to and configure wifi in the webinterface.

Be sure to at least change te password!, but it is also recommended to swith to station mode instead of ap!

Default Wifi settings are:
SSID: EspBrewEngine
Password: EspBrewEngine123

## Connecting with Browser

Just open your browser and enter http://BrewEngine, or if still in access point mode http://192.168.4.1

Hostname can also be changed via menuconfig.

*Dns does not work when in access point mode, esp-idf doesn't have a dns server atm. 


## Debug

```bash
idf.py monitor 
```

To quit Ctrl-T Ctrl-X.


## Connect sensors

https://github.com/jeroen79/esp-brew-engine/wiki/One-Wire-Sensors


## Attaching a 2004 LCD I2C display 
Displays set target and current temperature once per second, including °C/°F.
Uses the standard PCF8574 backpack pin mapping.
- I2C address defaults to 0x27. Address is configurable in Kconfig and System Settings as decimal 39.
- SCL/SDA set to 0 still disables the display.
- Default SCL is GPIO22, SDA is GPIO21.
- It is recommended to use a +5V level shifter for SCL/SDA to the display. 

## Attaching buttons 
Added three configurable, debounced, active-low button inputs:
- Defaulted to GPIO 13: toggles stirring.
- Defaulted to GPIO 14 (schedule button):
  - long press (2 s): starts the selected schedule, or stops the running program;
  - short press: confirms a pending confirmation step, otherwise acknowledges notifications and a
    safety fault; while the Grainfather app is connected it acts as the SET button of the G30.
- Defaulted to GPIO 26: advances to the next schedule in the dropdown list.
- Internal pull-ups are enabled; wire each momentary button between its GPIO and GND.
- Set button pin to 0 to disable it.
- Duplicate button pin assignments disable the schedule button.
- Schedule start is ignored safely when no schedule has been selected.
- Pins are configurable through Kconfig and the web System Settings page. Changes require a restart.


## Planned Features (possible)
- Backup and Restore config data.
- Dns server so when in AP mode the resolving the hostname works.
