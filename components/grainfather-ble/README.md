# grainfather-ble – Grainfather-App-Anbindung

Die Komponente lässt die esp-brew-engine per Bluetooth LE als **Grainfather-G30-Controller**
erscheinen. Dadurch kann die offizielle Grainfather-App (Android/iOS, getestet gegen den Code der
Version 6.0.4) den Kessel steuern. Das Protokoll ist in `../../../docs/BLE-PROTOKOLL.md`
beschrieben (im Grainfather-Arbeitsverzeichnis, aus der App rekonstruiert).

## Aufbau

```
App ──Write 0003cdd2──▶ NimBLE ──Queue──▶ gf_ble_task ──▶ G30Controller (gf_g30.cpp, hardwarefrei)
                                               │  tick() 1 s, Status-Notify T/X/Y/W
                                               ▼
                                         BrewHardware (main.cpp: EngineHardware)
                                               ▼
                                 BrewEngine::SetExternalControl(...)
```

| Datei | Inhalt |
|---|---|
| `gf_g30.h/.cpp` | Protokoll- und Ablaufkern (Befehle, Rezept-Upload, Stufen, Timer, Alarme). Plattformunabhängig, auf dem Host testbar. |
| `grainfather-ble.h/.cpp` | NimBLE-GATT-Server (Service `0xCDD0`, Notify `0003cdd1-…0131`, Write `0003cdd2-…0131`), Advertising als „Grain“, bis zu 2 Verbindungen. |
| `test/gf_host.cpp` | JSON-Pipe-Harness für den Cross-Check gegen den Original-App-Code (`simulator/crosscheck`). |
| `test/gf_test.cpp` | Ablauftests: kompletter Brautag, verzögerter Start, Skip-Start, abgebrochener Upload, manueller Modus, Sensorausfall, Fehleingaben. |

## Abbildung auf die BrewEngine

| G30 (App) | BrewEngine |
|---|---|
| Heizung an (`K1`/`H`, Rezeptstufen) | Regelung ohne Brauplan starten (wie „Start“ ohne Schedule) |
| Sollwert (`$`, `U`/`D`, Rezept) | `targetTemperature` (bei °F-Konfiguration umgerechnet) |
| Kochstufe / Sollwert ≥ Kochtemperatur − 2 °C | Kochmodus: Kochheizer und Koch-PID (Neustart der Regel-Tasks beim Wechsel) |
| Leistungsmodus (`f1`, `U`/`D` in 10-%-Schritten) | `manualOverrideOutput` |
| Pumpe (`L`/`P`, Rezept) | Rührwerk-Ausgang dauerhaft an/aus |
| Heizung aus | Stop – aber nur, wenn die App die Regelung selbst gestartet hat |
| Siedepunkt (`E`) | Siedepunkt der Engine, solange die App regelt (Kochen mit fester Kochleistung ab Siedepunkt − 1 K) |
| Alarme (Interaktion, Zugabe, Nachguss, Kochen erreicht, Timer) | Summer (1× bzw. 2× für Kochen/Timer) |
| SET am Gerät | Plan-Taster kurz, solange eine App-Session läuft (Langdruck 2 s = Stop) |

Läuft ein Brauplan aus der Weboberfläche und die App schaltet die Heizung ein, übernimmt die App.

**Lokaler Stop hat Vorrang:** Ein Stop über Weboberfläche, Langdruck am Plan-Taster, Übertemperatur
oder Plausibilitätsprüfung sperrt das Heizen der App. Der G30-Kern bekommt die Rückmeldung
„Heizung aus“ (`forceHeatOff`), die App zeigt das an. Erst wenn die App die Heizung bewusst wieder
einschaltet (nach „Heizung aus“), regelt die Engine wieder. Früher konnte die App nach einem Stop
durch die nächste Statusänderung die Heizung von selbst wieder einschalten.
Die Sicherheitsfunktionen der Engine (Sensor-Timeout, Übertemperatur 110 °C, PID-Watchdog) greifen
unverändert. Im Display zeigt Zeile 4 „App <Phase>“, und das `Data`-Kommando der Web-API liefert
zusätzlich `ble` mit Verbindungs- und Session-Status.

## Konfiguration

`idf.py menuconfig` → *BrewEngine Config*:

- `GF_BLE_ENABLED` (Standard: an)
- `GF_BLE_NAME` (Standard: `Grain`). Die Android-App filtert exakt auf diesen Namen.

BT-Einstellungen stehen in `sdkconfig.defaults` (NimBLE, nur Peripheral, ohne Pairing – wie das Original).
Damit WLAN, BLE und Power-Management ins IRAM passen, sind `CONFIG_ESP_WIFI_IRAM_OPT` und
`CONFIG_ESP_WIFI_RX_IRAM_OPT` abgeschaltet.

## Annahmen (nicht aus dem App-Code ableitbar)

Diese Punkte sind im Code mit `ANNAHME` markiert:

- Folgerasten starten ihren Timer automatisch, sobald die Temperatur erreicht ist.
- `skip_start` überspringt die Interaktion „Wasser einfüllen“.
- Im Leistungsmodus ändern `U`/`D` die Leistung in 10-%-Schritten.

## Tests

```sh
cd components/grainfather-ble/test
c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. gf_test.cpp ../gf_g30.cpp -o /tmp/gf_test && /tmp/gf_test
c++ -std=c++20 -I.. gf_host.cpp ../gf_g30.cpp -o /tmp/gf_host
GF_SIM_CMD=/tmp/gf_host node <grainfather>/simulator/crosscheck/crosscheck.mjs
```
