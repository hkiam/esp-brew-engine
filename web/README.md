# essentials

## Project setup

```
# yarn
yarn
```

### Compiles and hot-reloads for development

```
# yarn
yarn dev
```

### Compiles and minifies for production

```
# yarn
yarn build
```

# Troubleshooting

On build errors first delete tsconfig.tsbuildinfo, seems there are some bugs in vite.


## Development

### Simulated controller (no hardware needed)

```
MOCK=1 yarn dev                       # simulated engine with a simple kettle model
MOCK=1 MOCK_SPEED=20 yarn dev         # time lapse (factor 20)
MOCK=1 MOCK_FAULT=sensor yarn dev     # no valid temperature reading (Start -> NO_SENSOR)
MOCK=1 MOCK_FAULT=overtemp yarn dev   # safety shutdown OVERTEMP 2 min (simulated) after the first start
MOCK=1 MOCK_FAULT=config yarn dev     # output polarity not confirmed (Start -> CONFIG_FAULT)
MOCK=1 MOCK_RESUME=1 yarn dev         # resumable run after a brownout (ResumeRun / DiscardRun)
MOCK=1 MOCK_PIN=1234 yarn dev         # API PIN configured (header X-Brew-Pin)
MOCK=1 MOCK_DEFAULT_AP=1 yarn dev     # access point with the public default password
MOCK=1 MOCK_LOG_POINTS=1200 yarn dev  # prefill the temperature log (tests the 400-point chunking)
```

Options can be combined, e.g. `MOCK=1 MOCK_SPEED=30 MOCK_PIN=1234 MOCK_RESUME=1 yarn dev`.

The simulation (`mock/mockApi.ts`) implements the contract in `docs/API.md`: all commands with error
`code`s, `requestId` replay cache (last 16), PIN with lockout (5 wrong PINs -> 60 s real time,
`PIN_REQUIRED` answered with HTTP 401, `PIN_LOCKED` with 403), events and acknowledgements
(`notifySeq`, `AckNotification`), confirmations (`waitForConfirm`, `strikeTemp`, `confirmAtEnd`),
safety faults with `AckFault`, chunked temperature log (`logComplete`) and `GetBrewLog`.

The schedule runs like the firmware: execution steps with ramps, overtime at the end of a ramp when
`extendStepTimeIfNeeded` is set (a first rest with `stepTime` 0 gets a 1-minute ramp, so its hold time
starts only when the temperature is reached), and all later times and notifications shift on overtime,
pause, extend, skip and while waiting for a confirmation (`runningVersion` increases). Confirming a
strike temperature simulates adding the malt (the mash drops 2 K below the rest temperature). The
pump field of a rest switches the simulated stirrer; with `heatRequiresPump` the heater stays off while
it is off (`heatWaitPump`). Example schedules: a step mash with strike temperature, confirmation at the
end and `nextSchedule`, a 70-minute boil with hop additions relative to the end of the boil, and a short
test schedule.

Limits of the simulation: temperatures are always °C (`temperatureScale` is stored but not applied),
the PID is a simple proportional controller, the kettle model is coarse, and the state is lost when the
dev server restarts (e.g. after a change of `.env` or the mock itself). It is only active in the dev
server, never in the build.

### Real controller

```
BREW_TARGET=http://192.168.4.1 yarn dev    # access point mode
BREW_TARGET=http://brewengine yarn dev     # default when BREW_TARGET is not set
```

The dev server proxies `/api` to the controller and strips `Origin`, `Cookie` and `Referer`, so the
requests are same-origin for the firmware and stay below its header limit. No firmware CORS setting
(`API_CORS_ORIGIN`) is needed for this.

### Phone layout

`http://localhost:3000/devices.html?p=control,mashschedules,more` shows several pages side by side in
390 px wide frames (dev server only).

### Build for the firmware

```
yarn build && cd .. && sh updateweb.sh     # writes components/brew-engine/index.html.gz
node_modules/.bin/vue-tsc --noEmit         # type check
```
