# ESP Brew Engine – Web API

All communication goes through one endpoint:

```
POST /api
Content-Type: application/json          (required)
X-Brew-Pin: <pin>                        (required for changing commands when a PIN is configured)

{ "command": "<Name>", "data": { ... }, "requestId": "<optional, max 40 chars>" }
```

Response:

```json
{ "success": true, "data": { ... }, "message": "optional text", "code": "OPTIONAL_ERROR_CODE" }
```

- `message` is an English text for logs and old clients. New clients translate `code`.
- The API only accepts same-origin requests (see README, security).

## Error codes (`code`)

| Code | Meaning |
|---|---|
| `INVALID` | Invalid or missing data (see `message`) |
| `OUT_OF_RANGE` | A value is outside the allowed range |
| `RUNNING` | Not possible while a program is running |
| `ALREADY_RUNNING` | Start while a program is running |
| `NOT_RUNNING` | Needs a running program / schedule |
| `STEP_CHANGED` | `expectedStep` does not match the current rest (it changed meanwhile) |
| `NOT_WAITING` | `Confirm` without a pending confirmation |
| `FAULT_UNACKED` | Start refused: the last safety shutdown was not acknowledged (`AckFault`) |
| `CONFIG_FAULT` | Start refused: configuration fault (`configFault` in `Data`) |
| `NO_SENSOR` | Start refused: no valid temperature reading |
| `NO_TARGET` | Manual start without target temperature |
| `PUMP_CONFLICT` | Start of a schedule with a rest that switches the pump off while `heatRequiresPump` is set |
| `NOT_FOUND` | Schedule not found |
| `RESUME_PENDING` | A run can be resumed or must be discarded first |
| `PIN_REQUIRED` | PIN missing or wrong |
| `PIN_LOCKED` | Too many wrong PINs, try again later (`message` contains the seconds) |
| `NVS_ERROR` | Settings could not be written to flash |
| `NO_HEATER` | Start refused: no usable heater (pin and power), or heating requires the pump but no pump pin is active |
| `LIMIT` | Too many/too large schedules (max 30; saved ones max 48 KB, including imported ones max 64 KB), schedule with more than 600 ramp points, boil steps or an extension beyond `maxBoilMinutes` (the message names the limit) |
| `TOO_DEEP` | Request JSON nested deeper than 16 levels |
| `LOW_MEMORY` | Not enough free memory for a large response/schedule right now (`GetRunningSchedule`, `GetMashSchedules`, `GetBrewLog`, `SaveMashSchedule`, `SetMashSchedule`); retry |
| `APP_CONTROL` | Rejected because the Grainfather app controls the kettle |
| `OTHER` | Internal error (e.g. control tasks could not be started) |

Unknown commands are answered with `INVALID`.

## Idempotent retries (`requestId`)

Changing commands may carry a `requestId` (unique per user action, e.g. a random string). The engine
remembers the last 16 ids with their response. A repeated request with the same id (e.g. a retry after
a timeout over weak Wi-Fi) returns the stored response and is **not executed again**. Clients should
use this for `Start`, `Stop`, `SkipStep`, `ExtendStep`, `Pause`, `Resume`, `Confirm`, `AckNotification`,
`AckFault`, `ResumeRun`, `DiscardRun`, `SetTemp`, `SetOverrideOutput`. The stored response is keyed by command and id.

## PIN

If a PIN is configured (`apiPin` in system settings), every command except the read-only ones below
needs the header `X-Brew-Pin`. Read-only: `Data`, `GetRunningSchedule`, `GetMashSchedules`,
`GetPIDSettings`, `GetTempSettings`, `GetHeaterSettings`, `GetSystemSettings`, `GetWifiSettings`,
`GetStackInfo`, `GetBrewLog`. `Stop` is always allowed without PIN (safety).
Wrong PINs are counted per client address: after 5 wrong PINs the client is locked for 1 min, each
further lockout doubles the time (up to 32 min); a missing PIN does not count. More than 20 wrong
PINs within 10 min (from any addresses) lock PIN entry for 10 min for clients that did not enter
the correct PIN in the last 12 h (`PIN_LOCKED`). Changing the PIN clears all lockouts.

Request body: at most 16 KB (`400 Request too large`), received within about 4-6 s (4 s total, each read waits at most 2 s); nesting depth at most 16
(`TOO_DEEP`).

## Data (polled every 2 s)

`data` (temperatures in the configured unit, times as Unix seconds of the controller clock):

| Field | Type | Meaning |
|---|---|---|
| `temp` | number | Control temperature (0.1) |
| `temps` | `[{sensor, temp}]` | Shown sensors |
| `tempUnit` | `"C"`/`"F"` | Unit of all temperatures |
| `targetTemp` | number | Effective target |
| `manualOverrideTargetTemp` | number/null | Manual target override |
| `output` | number | Controller output % (PID or boil power; a manual override is reported in `manualOverrideOutput`) |
| `manualOverrideOutput` | number/null | Fixed power override |
| `status` | string | `Idle`, `Running`, `Finished`, `Fault`, `Overtemperature`, `Resumable` |
| `running`, `paused`, `inOverTime` | bool | |
| `appSession`, `appDelayedStart` | bool | A Grainfather app session is active (also without running control, e.g. a delayed heat start scheduled by the app); `Stop` ends it |
| `boostStatus` | 0/1/2 | Off, Boost, Rest |
| `stirStatus` | string | |
| `sensorFault` | bool | No valid reading (heating off, schedule on hold) |
| `fault` | string/null | Last safety shutdown (text) |
| `faultCode` | string/null | `OVERTEMP`, `NO_RISE`, `RISE_WITHOUT_HEAT`, `SENSOR_FROZEN`, `SENSOR_SPREAD`, `MAX_BOIL_TIME`, `MAX_RUN_TIME`, `MAX_OVERTIME`, `HOLD_LIMIT`, `TASK_START`, `TASK_EXCEPTION` (internal error in a control task, heating off), `IDLE_HEATING` (temperature rises for 10 min without levelling off (≥ 3 K) or exceeds the over-temperature limit while no program runs: heater outputs are set high-impedance, `configFault` is set and the output polarity must be confirmed again after a restart), `OTHER`. `NO_RISE` uses the largest rise above the running minimum in its 10-min window (additions do not trigger it); `SENSOR_FROZEN` also triggers after 20 min of an identical reading at ≥ 50 % power |
| `faultAcked` | bool | `false` until `AckFault`; start is refused while a fault is not acknowledged |
| `configFault` | string/null | Configuration problem that blocks heating (output polarity unconfirmed, pin conflict) |
| `heatWaitPump` | bool | Heating is held back because the pump is off (interlock) |
| `serverTime` | number | Controller clock |
| `uptime` | number | Seconds since boot |
| `resetReason` | string | `power_on`, `software`, `panic`, `int_wdt`, `task_wdt`, `wdt`, `brownout`, `deep_sleep`, `external`, `unknown` |
| `boilTemp` | number | Boiling point |
| `schedule` | string/null | Running schedule |
| `currentStep` | object/null | see below |
| `nextNotification` | object/null | `{name, message, time}` next pending notification |
| `notifySeq` | number | Sequence number of the last fired event (0 = none) |
| `notifyAckSeq` | number | All events up to this number are acknowledged |
| `events` | array | Last ≤ 20 fired events, see below |
| `awaitingConfirm` | object/null | `{seq, name, message, kind, since}` – the schedule is held until `Confirm`; `kind` is `start` (strike/mash-in reached) or `end` (rest finished) |
| `resume` | object/null | Run that can be resumed after a restart, see below |
| `expectedRateKPerMin` | number/null | Expected heating rate at 100 % (needs kettle volume), in unit/min |
| `pinRequired` | bool | A PIN is configured |
| `defaultApPassword` | bool | Access point runs with the public default password and the risk was not accepted |
| `appHeatAllowed` | bool | Grainfather app may heat |
| `ble` | object | Grainfather app status |
| `runningVersion` | number | Increases when the running plan changes (reload `GetRunningSchedule`) |
| `lastLogDateTime` | number | Time of the newest log point |
| `tempLog` | `[{time, temp}]` | Log points newer than `data.lastDate`, **ascending**, at most 120, temp with 0.1 resolution |
| `logComplete` | bool | `false`: more points are available, request again with `lastDate` = last received time |

`currentStep`: `{index, count, name, hold, phase, target, endTime, programEndTime}`;
`phase` is `ramp`, `hold` or `confirm` (waiting for a confirmation).

`events[]`: `{seq, kind, name, message, time, acked}`; `kind` is `notification`, `confirm`
(a step waits for confirmation), `finished` (program end) or `fault`.

`resume`: `{schedule, stepIndex, stepName, remainingSeconds, savedAt, manualTarget, paused, overrideTarget}`
(`schedule` null and `manualTarget` set for a manual run; `remainingSeconds` null when the run was
still heating up). The engine saves the run every 60 s and at every step change. After a restart
(power loss, watchdog) it reports `Resumable`, beeps and does **not** heat by itself. `ResumeRun`
continues at the saved rest: during a hold with the remaining hold time (re-heating first with
overtime if the kettle cooled down, no second mash-in confirmation), otherwise from the start of the
rest. Pending notifications keep their remaining time; when the run was saved during a heat-up,
notifications relative to a rest (`stepStart`/`stepEnd`) follow the restarted rest instead and
notifications relative to the program start do not fire before the restarted heat-up ends. Remaining
times saved during overtime count from the planned end of the step. Pause and a manual target
(`overrideTarget`) are restored. After a
confirmed mash-in the resumed run heats to the rest temperature without asking again. A deliberate `Stop` of a running program deletes the saved run (`Stop` while idle keeps it; use
`DiscardRun`). Safety shutdowns that do not argue against continuing keep the run resumable after
acknowledging (`TASK_EXCEPTION`, `HOLD_LIMIT`, `NO_RISE`, `SENSOR_SPREAD`, `MAX_OVERTIME`); `OVERTEMP`,
`RISE_WITHOUT_HEAT`, `SENSOR_FROZEN`, `MAX_BOIL_TIME` and `MAX_RUN_TIME` delete it. The boil time
counted for `maxBoilMinutes` continues after resuming (it is only forgotten after 30 min without boiling
or a restart). `ResumeRun` applies the
same checks as `Start` (sensor, heater, schedule, boil limit). While a run can be resumed the
Grainfather app cannot start heating. If the controller restarts again
while re-heating to a resumed rest, the saved run still carries the remaining hold time. Runs started by the Grainfather app are not saved. The temperature scale cannot
be changed while a run can be resumed (`ResumeRun` refuses a run saved in another scale).

Request `data`: `{ "lastDate": <number|null> }`.

## Commands

### Program

| Command | data | Notes |
|---|---|---|
| `Start` | `{selectedMashSchedule?: string, startStep?: number}` | Without schedule: manual run with the target set by `SetTemp` before the start (`NO_TARGET` otherwise; a target of a previous run is not reused). A power override set while idle is cleared at the start. `startStep`: start at this rest (0-based), earlier rests and their notifications are skipped. The schedule is validated again (current temperature scale). Refused with `FAULT_UNACKED`, `CONFIG_FAULT`, `NO_SENSOR` (also when a control sensor was not found at boot), `NO_HEATER`, `RESUME_PENDING`, `ALREADY_RUNNING`, `INVALID`, `LIMIT` (boil steps + 15 min exceed `maxBoilMinutes`), `PUMP_CONFLICT` (a rest from `startStep` on has pump `off` while heating requires the pump; after a resume such a rest keeps the pump running). |
| `Stop` | – | Always allowed |
| `Pause` / `Resume` | – | While paused the temperature is held by the PID (a running boost ends and is decided again after the pause) |
| `ExtendStep` | `{minutes: 1-240, expectedStep?: number}` | `minutes` is required. While waiting for the mash-in confirmation the rest ends later (the time is added before the hold time starts, not to the heat-up to the strike temperature; it is not kept if the controller restarts before the hold time starts). Refused with `LIMIT` if a boil would exceed `maxBoilMinutes`. |
| `SkipStep` | `{expectedStep?: number}` | Notifications inside the skipped part fire immediately |
| `Confirm` | `{seq?: number}` | Confirms `awaitingConfirm` (malt added, lautering done, …) |
| `AckNotification` | `{seq: number}` | Acknowledges all events up to `seq`, stops the repeating buzzer |
| `AckFault` | – | Acknowledges the last safety shutdown |
| `ResumeRun` | – | Continues the saved run (`resume`) |
| `DiscardRun` | – | Discards the saved run |
| `SetTemp` | `{targetTemp: number/null}` | `> 0` and `≤ 110 °C / 230 °F`; `null` clears the override. Takes effect immediately, also while paused, held or waiting for a confirmation; in a schedule it applies to the current rest |
| `SetOverrideOutput` | `{output: 0-100/null}` | `APP_CONTROL` while the Grainfather app owns the run; cleared at start and stop |
| `StartStir` | `{max, intervalStart, intervalStop}` | minutes |
| `StopStir` | – | |
| `GetRunningSchedule` | – | `{version, steps: [...], notifications: [...]}` |
| `GetBrewLog` | `{lastDate?: number}` | `{events: [{time, type, text}], tempLog, logComplete}` for the CSV export (same chunking as `Data`) |
| `ClearLog` | – | Refused while running |

### Schedules

`GetMashSchedules`, `SaveMashSchedule`, `SetMashSchedule` (import, not persisted), `DeleteMashSchedule {name}`.

Schedule: `{name, boil, temporary, nextSchedule?, steps: [...], notifications: [...]}`

Step: `{index, name, temperature, stepTime, time, extendStepTimeIfNeeded, allowBoost, waitForConfirm, strikeTemp, confirmAtEnd, pump}`

- `stepTime`: heat-up time (minutes), `time`: rest/hold time (minutes).
- `extendStepTimeIfNeeded`: the hold time starts only when the temperature is reached.
- `waitForConfirm`: when the target (or `strikeTemp`) is reached, hold it and wait for `Confirm`
  (e.g. "malt added"); the hold time starts after the confirmation once the rest temperature is reached.
- `strikeTemp`: 0 = none; with `waitForConfirm` the kettle first heats to this temperature.
- `confirmAtEnd`: after the hold time keep holding the temperature until `Confirm` (e.g. lautering).
- `pump`: `keep` (default), `on`, `off` – pump/stirrer at the start of the rest.

Notification: `{name, message, timeFromStart, buzzer, ref, stepIndex}`

- `ref` `start` (default): `timeFromStart` minutes after the program start.
- `ref` `stepStart`: minutes after the hold time of rest `stepIndex` began.
- `ref` `stepEnd`: minutes **before** the hold time of rest `stepIndex` ends (hop additions "x min before end of boil").
- `stepIndex` is the 0-based **position** of the rest in the schedule (steps sorted by `index`).
- `start` notifications follow the schedule timeline as designed in the editor: an automatically
  inserted 1-min heat-up (stepTime 0 with `extendStepTimeIfNeeded`) only shifts notifications after it.
- All notifications shift with overtime, pause, sensor hold and confirmation waits. `ExtendStep` does
  not shift `stepStart` notifications of the current rest once its hold time has begun.
- At program end all notifications that have not fired yet fire before the `finished` event.

### Settings

`GetPIDSettings` / `SavePIDSettings`: `kP, kI, kD, boilkP, boilkI, boilkD, pidLoopTime, stepInterval,
boostModeUntil, boostOffsetK, boilTemperature, boilPower, maxBoilMinutes, maxRunHours, maxOvertimeMinutes, kettleVolumeL`

- `boostOffsetK` (1-30, default 8): boost ends this many kelvin below the target (replaces the percentage `boostModeUntil`, which is still accepted).
- `maxBoilMinutes` (30-600, default 150): safety limit for continuous boiling; also counted while a fixed power (override or app power) keeps the kettle near the boiling point.
- `maxRunHours` (1-24, default 6): safety limit for runs without schedule (manual, app; per mash/boil phase of the app, an app off/on shorter than 30 min does not reset it) and, at least 4 h, for a schedule held by pause or a pending confirmation (`HOLD_LIMIT`; reminder every 30 min; the run can be resumed afterwards).
- `boilTemperature`, `maxBoilMinutes`, `maxRunHours`, `maxOvertimeMinutes` cannot be changed while a program is running (`RUNNING`); the other values can.
- Boil point set too high: if the temperature stalls (< 0,2 K in 5 min at full power) within 5 K below it, that temperature counts as the boil point for this boil (notification). Waiting for the confirmation at the end of a boil step (also while paused) holds 5 K below the boil point unless a manual target is set. The boil time counted for `maxBoilMinutes` survives interruptions shorter than 30 min (holding, app off/on).
- `maxOvertimeMinutes` (10-600, default 180): heating overtime limit of a rest; it does not count while the schedule is paused, held or waiting for a confirmation (a dead heater or a sensor outside the kettle is caught earlier by the plausibility check).
- `kettleVolumeL` (0-500, 0 = unknown): for the expected heating rate (overtime limit).

`GetSystemSettings` / `SaveSystemSettings`: as before plus (`GetSystemSettings` shows the stored pins,
which apply after a restart)

- `appHeatAllowed` (bool, default false): Grainfather app may switch heating and pump.
- `heatRequiresPump` (bool, default false): heat only while the pump/stirrer output is on.
- `apiPin` (string, 4-8 digits, `""` = no PIN, `"********"` = unchanged); `GetSystemSettings` returns `apiPinSet`.
- `acceptDefaultApPassword` (bool).
- `invertOutputs` is only applied together with `confirmOutputPolarity: true` (explicit confirmation); otherwise it is ignored.
- `temperatureScale` (0/1): changing it converts all stored schedules and the target, clears the manual target and the temperature log (only while idle and without a resumable run).
- `outputPolarityConfirmed` (read only): `invertOutputs` was saved at least once. Until then the
  outputs stay high-impedance and start is refused (`CONFIG_FAULT`).
- Pin conflicts and unsuitable pins (flash 6-11, UART0 1/3, input-only 34-39 as output) are refused
  (`INVALID`, `message` lists them). Strapping pins (2, 5, 12, 15) are allowed but listed in
  `pinWarnings` (read only). At boot, conflicting outputs stay high-impedance and `configFault` is set.
- `heatRequiresPump` needs a stir/pump pin.
- `configFault` (read only): same as in `Data`.

`GetTempSettings` / `SaveTempSettings`: sensors as before plus `rawTemp` (last uncompensated reading,
°C). `compensateAbsolute` (K, ±10) and `compensateRelative` (0.8-1.2) apply in °C:
`corrected = (raw + compensateAbsolute) * compensateRelative`; values outside are refused with
`OUT_OF_RANGE`. `SaveTempSettings` is allowed while running to deselect a failed control sensor, replace it by another one (deselect the failed one in the same request; only one control sensor afterwards), or change name/colour/visibility; changing a compensation, adding a second control sensor or removing the last connected one is refused with `RUNNING`.
Newly detected sensors are control sensors only if no control sensor exists yet (several control
sensors in a RIMS/HERMS can differ by > 10 K while heating and stop the run with `SENSOR_SPREAD`).

Control sensors: if any control sensor fails to read, no new average is formed; after 10 s without a
valid average heating stops and the schedule holds (`sensorFault`). A control sensor that was lost
keeps the temperature invalid until it is back or deselected. Control sensors that differ by more than
10 K for 2 min trigger `SENSOR_SPREAD`. Overtemperature is checked on the hottest control sensor
against boiling point + 8 K (max. 110 °C).

`DetectTempSensors`, `GetHeaterSettings`, `SaveHeaterSettings`, `GetWifiSettings`, `SaveWifiSettings`,
`ScanWifi`, `GetStackInfo`, `Reboot`, `FactoryReset`, `BootIntoRecovery` as before.
`SaveHeaterSettings` also checks heater pins against all other pins. `GetStackInfo` additionally
returns `uptime` and `resetReason`.

Refused while a program runs (`RUNNING`): `Reboot`, `FactoryReset`, `BootIntoRecovery`,
`DetectTempSensors`, `SaveSystemSettings`, `SaveHeaterSettings`, `ClearLog`.

## Buttons

- Schedule button, long press (2 s): stop while running, otherwise start the selected schedule.
  During a Grainfather app session the long press also stops.
- Schedule button, short press: confirm a pending `awaitingConfirm`, otherwise acknowledge all events
  and a safety shutdown. During a Grainfather app session it acts as SET on the G30.

## Grainfather app

With `appHeatAllowed` off (default) heat and pump requests from the app are ignored and the app is told
that heating is off. With it on, the app cannot take over a running web program, and it is refused
while a configuration fault or an unacknowledged safety shutdown exists. If the app starts heating
while an interrupted run is pending, that saved run is discarded.
