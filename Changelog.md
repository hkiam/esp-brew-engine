# Unreleased
- Grainfather app support: the controller can be used with the official Grainfather app over Bluetooth LE (G30 protocol emulation, see components/grainfather-ble/README.md).
- Safety: heating is disabled without a valid (recent) temperature reading, overtemperature cut-off at 110 °C, watchdog for the PID task, sensor reconnect.
- Bugfix: device restarted on invalid API requests, at the end of a program and on corrupt settings.
- Bugfix: settings were written through an uninitialized NVS handle and never committed.
- Bugfix: without a connected 1-Wire sensor the sensor search looped forever; boot hung (no web server, no BLE, task watchdog) and "Detect sensors" blocked.
- Bugfix: stop/start in quick succession started duplicate control tasks.
- Bugfix: schedule jumped when the clock was synchronized via SNTP after start.
- Bugfix: heaters with 0 W ran at 100 %, stale outputs could stay on, boost transitions were delayed.
- Wifi reconnects after connection loss, outputs are initialized before wifi.
- Validation of PID, heater, pin and wifi settings.
- PID: calculated every second instead of once per window (much faster reaction, esp. with small volumes), anti-windup, derivative on measurement, kI/kD now use a fixed 60 s time base (same meaning as before at the default pidLoopTime of 60 s), always calculated in °C.
- Ramps end exactly at the step end; fixed boost target time and non-monotonic times.
- Security: no more `Access-Control-Allow-Origin: *`; API requires `Content-Type: application/json`, same origin and a known host (DNS rebinding protection, see menuconfig). Wifi password is no longer sent to the browser. Scripts calling the API must send `Content-Type: application/json`.
- New API command `GetStackInfo` (task stack and heap usage).
- Safety (2nd review): a local stop (web, long press of the schedule button, overtemperature, plausibility check) blocks heating requests of the Grainfather app until the app switches heating off; the heater outputs no longer depend on a blocked lock (forced off after 3 s); plausibility checks: no temperature rise at full power (sensor outside kettle / kettle empty) and rising temperature without heating (relay stuck) stop the program with an alarm.
- Schedule is put on hold while there is no valid temperature reading (was running on blindly).
- Boil: configurable boiling point and boil power (PID settings). Steps with a target at or above the boiling point are capped, count as reached at boiling point − 1 K and then use the fixed boil power instead of the PID. The default "Boil 70 Min" schedule no longer hangs in overtime.
- Schedules: pause/resume, extend rest (+5 min), skip rest; manual target override lasts for the whole rest; overtime compares against the effective target, ends on stagnation (alarm) and alarms after 30 min; cooling steps wait for the temperature to drop; robust end of boost rest; alarm at program end; temperatures with decimals; validation of schedules (max 30 steps, ranges).
- Data command returns the current rest (name, end time), next notification, server time, pause and fault state. Start while a program is running returns an error.
- Web UI: new control view (large values, current rest with countdown, alarms for safety shutdowns and sensor faults, Grainfather app status, pause/+5 min/skip), confirmations for stop/skip, explicit apply for target/output overrides, connection banner, polling with timeout and back-off, log delta transfer fixed (the full log was sent every 3 s), no Google Fonts request (works offline in AP mode).
- Web UI redesign (desktop and phone): side navigation / bottom navigation, live status chip on every page, temperature gauge, rest card with countdown, step timeline, chart with planned profile and notification markers, manual start with target, start blocked with reason (offline, sensor fault, no schedule), schedule overview with profile cards, schedule editor with dirty tracking, reorder/duplicate, step and notification lists instead of tables, dark and light theme, one global live data store.
- Safety: persistent alarm dialog on every page for safety shutdowns and sensor faults while running.
- Safety: Reboot, FactoryReset, BootIntoRecovery, DetectTempSensors, SaveTempSettings and SaveSystemSettings are refused while a program is running (firmware and UI).
- Web server: stale sockets are purged (`lru_purge_enable`, 7 sockets, 5 s timeouts); before, the API could hang for seconds or completely after a few browser reloads.
- Web server: request header limit raised to 1024 bytes (`CONFIG_HTTPD_MAX_REQ_HDR_LEN`), Chrome got HTTP 431 and the UI showed no data.
- Web server: reloading a sub page (e.g. /mashschedules) serves the UI instead of redirecting to /.
- Web UI: HTTP errors count as connection loss (before, the UI looked connected while no data arrived).
- Web development: simulated controller (`MOCK=1 yarn dev`) and proxy to a real device (`BREW_TARGET=http://192.168.4.1 yarn dev`), no firmware CORS setting needed.
- Settings save errors (NVS) are reported to the UI.
- Requires ESP-IDF >= 5.3 (tested with 5.4.1).
- Full review with status: docs/REVIEW-2026-12.md.
- **Important after updating:** open the system settings, check "Invert outputs" and save once. Until the output polarity is confirmed, heater, stirrer and buzzer stay high-impedance and start is refused.
- **Grainfather app heating is off by default** (`appHeatAllowed`); enable it in the system settings to heat from the app. The app can no longer take over a running web program.
- Safety (3rd review): pin conflict check (duplicates, flash/UART0/input-only pins), overtemperature at boiling point + 8 K (max. 110 °C) on the hottest sensor, max. boil/run/overtime limits, per-sensor filter and sensor spread check, compensation limited and in °C (°F offsets migrated once), frozen-sensor and fixed-power plausibility checks, task watchdog with panic, fault must be acknowledged before the next start, relay minimum on/off time 5 s, optional pump interlock.
- Brew day: notifications are queued with sequence number and acknowledgement, buzzer repeats until acknowledged; all pending notifications fire at program end; boil control latches the boil power (hysteresis 3 K); boost ends `boostOffsetK` below target and the boost rest ends when the temperature stops rising.
- Resume after restart (`ResumeRun`/`DiscardRun`, never heats automatically), start from a given rest, confirmation steps (`waitForConfirm` with strike temperature, `confirmAtEnd`), notifications relative to rest start/end, pump per rest, follow-up schedule, kettle volume.
- Brew log: temperature ring buffer (0.1 K, fixed memory, chunked transfer), event log, `GetBrewLog`/`ClearLog`, CSV export in the UI.
- API: error codes in all responses, optional PIN (`X-Brew-Pin`, lockout after 5 failures), idempotent commands (`requestId`, `expectedStep`), new commands `Confirm`, `AckNotification`, `AckFault`, `ResumeRun`, `DiscardRun`, `GetBrewLog`, `ClearLog`; documented in docs/API.md.
- Schedule button: long press start/stop, short press confirm/acknowledge (SET while the app is connected).
- 1-Wire: parallel conversion of all sensors (cycle ~1 s), disconnected sensors are retried every 3 s. SaveTempSettings is allowed while running (deselect a failed sensor); SaveHeaterSettings and ClearLog are blocked.
- Start without a schedule requires a target set by `SetTemp` before the start; a power override set while idle is cleared at the start; the boil-time limit also counts with a fixed power; overtime does not count while paused, held or waiting for a confirmation; the temperature scale cannot be changed while a run can be resumed. Default `maxOvertimeMinutes` is 180 min.
- Second review of the implementation: pausing during a boost no longer heats at 100 % (the PID holds the temperature while paused); a second power loss while re-heating after a resume keeps the remaining hold time; after mash-in the hold starts only at rest temperature; alarm repetition follows the newest open event; the app cannot switch off the pump of a web program; Stop while idle keeps a resumable run; the run state writes the schedule only once per run (flash wear); relays keep a 5 s minimum on/off time also when the target changes; a schedule with a pump-off rest is refused at start while heating requires the pump (`PUMP_CONFLICT`).
- Third review (five independent reviewers): a local stop now ends a Grainfather app session completely (no automatic re-heating by the app timer or a delayed start); output polarity is only stored with an explicit confirmation; idle monitoring disables the heater outputs when the temperature rises without a program (`IDLE_HEATING`); switching °C/°F converts schedules; no false `NO_RISE` after mash-in or a sensor gap; Stop is never blocked in the UI; boil point detection by stall, hold limit for pause/confirmation, boil-limit checks; resume keeps notification times, pause and target; app recipe limits; per-client PIN lockout; request depth and receive time limits; many smaller fixes (see docs/REVIEW-2026-12.md).
- Fourth review (four independent reviewers): remaining recipe lines after an aborted app upload are discarded instead of executed as commands; `K0` cancels a delayed heat start, "fill water" switches heating off, delays limited to 24 h; a refused app heat request ends the app session; app heating uses the same start checks as the web; idle monitoring no longer trips when filling hot water (10-min window, no levelling off); safety shutdowns that do not argue against continuing keep the run resumable (`TASK_EXCEPTION`, `HOLD_LIMIT` ≥ 4 h, sensor/heater faults); boil time survives short interruptions; stall detection ignores drops; `NO_RISE` uses the largest rise; mash-in target override ends at mash-in; PIN lockout cannot be bypassed by changing addresses; imported schedules count towards the memory limit (`LOW_MEMORY`); shorter receive timeouts; sensor compensation locked while running; Stop for app sessions without running control in the UI. Follow-up check: after `K0` an app recipe session no longer re-heats at the next stage; `C` cancels a delayed start; app commands must be well-formed (recipe names never run as commands); the stop path stays complete under memory pressure; resuming keeps the boil time; `SENSOR_FROZEN` is not resumable.
- Web UI: notification queue, wake lock, kettle view, resume dialog, PIN dialog, two-point calibration, new step/notification fields, import of strike temperature and hop timings, decimal comma, accessibility; ETag caching of the UI.

# Version 1.5.0
- Added I18n Translation system.
- Added Translations (de,nl).
- Small Gui changes.
- Bugfix: brewfather xml import failed due to missing attributes in xml.
- Allow Override temp while running in a schedule.

# Version 1.4.0
- Extra setting to configure stepInterval.
- Optimized substeps calculation.
- Optimized control loop, trigger pid faster after target changes.
- Different PID settings for Boil/Mash.
- Import of BeerXML.
- Dark/Light mode via clientsettings.

# Version 1.3.1
- Bugfix: One cannot delete steps.
- Bugfix: Wifi settings one phone responsiveness is wrong.
- Bugfix: Potetial memory leak due to missing delete's.

# Version 1.3.0
- Heaters are now fully dynamic, up to 10!.
- Configurable wattage per heater.
- Heaters can now be enabled/disabled for boil/mash.
- Schedules have a new flag to set then as boil/mash.
- Support for Buzzer.
- Support for Notifications.
- Speech Notifications via webinterface.
- Added Client/Browser Settings.
- Control Screen stays active while in settings.
- Fullscreen button.

# Upgrade Instructions 1.3.0
- Its recommended to do a full erase or factory reset.

```bash
idf.py flash-erase
``` 

# Version 1.2.0
- Support for Celsius and Fahrenheit.
- PID loopt time is now configurable.
- Factory Reset button in system settings.
- Nicer recovery page.
- Factory Reset button in recovery page.
- Added manifest.json and svg icon.

# Version 1.1.0
- Add ability to scan for wifi networks.
- Make it more clear that wifi is is AP mode or Station.
- Add ability to Change max power.
- Set default power to 15, some boards seem to have issues at 20.
- Added both relative and absolute compensation options for sensors.
- Added options to disable/hide sensors.
- Show if sensor is connected in settings.
- Show sensor last temp in settings.
- Allow sensors to be disabled/hidden.
- Show if sensors are connected in sensor settings.
- Show Temperature in sensor settings.
- Added relative and absolute compensation to sensors.
- Round to 0.1.
- Ability to delete unused sensors.
- Button to rescan for onewire sensors.

# Upgrade Instructions 1.1.0
- Temperature sensor settings have been significantly changed, so it is recommended to do a flash_erase and reflash

```bash
idf.py flash-erase
``` 

- Flash Loader and firmware a normal.


# Version 1.0.0
- Multiple Configurable Maish Schedules
- Configurable PID control
- 1 or 2 heater modes
- Up to 10 One-wire Sensors
- Automatic Stirring / Pumping Intervals
- Temperature logging to MQTT
- OTA Firmware update
