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
MOCK=1 MOCK_FAULT=sensor yarn dev     # sensor fault
MOCK=1 MOCK_FAULT=overtemp yarn dev   # safety shutdown (overtemperature)
```

The simulation (`mock/mockApi.ts`) answers all API commands, ships two example schedules and refuses
the same commands as the firmware while a program is running. It is only active in the dev server,
never in the build.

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
