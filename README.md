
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

- Heating only with a valid temperature reading; overtemperature cut-off at 110 °C; PID watchdog.
- Plausibility checks: no temperature rise at full power for 10 min (sensor outside the kettle,
  kettle empty) or rising temperature without heating (relay/SSR stuck) stop the program with an alarm.
- The schedule is put on hold while there is no valid temperature reading.
- Boil: set the boiling point (lower at altitude, about −1 °C per 300 m) and the boil power in the
  PID settings. Steps with a target at or above the boiling point use the fixed boil power once the
  temperature is within 1 K of the boiling point.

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
- **Safety lock:** reboot, factory reset, recovery, sensor detection and saving temperature/system
  settings are refused by the firmware while a program is running (and disabled in the UI).
- **Schedules:** overview cards with temperature profile, editor with step and notification lists,
  reordering, duplicate, unsaved-changes warning; the running schedule cannot be deleted.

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
- Defaulted to GPIO 14: starts/stops the last selected schedule.
- Defaulted to GPIO 26: advances to the next schedule in the dropdown list.
- Internal pull-ups are enabled; wire each momentary button between its GPIO and GND.
- Set button pin to 0 to disable it.
- Duplicate button pin assignments disable the schedule button.
- Schedule start is ignored safely when no schedule has been selected.
- Pins are configurable through Kconfig and the web System Settings page. Changes require a restart.


## Planned Features (possible)
- Backup and Restore config data.
- Resume maish from custom timepoint.
- Dns server so when in AP mode the resolving the hostname works.
