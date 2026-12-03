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
| `grainfather-ble.h/.cpp` | NimBLE-GATT-Server (Service `0xCDD0`, Notify `0003cdd1-…0131`, Write `0003cdd2-…0131`), Advertising als „Grain“, höchstens 1 Verbindung (ein zweites Handy könnte sonst die Session übernehmen oder beenden). |
| `test/gf_host.cpp` | JSON-Pipe-Harness für den Cross-Check gegen den Original-App-Code (`simulator/crosscheck`). |
| `test/gf_test.cpp` | Ablauftests: kompletter Brautag, verzögerter Start, Skip-Start, abgebrochener Upload, manueller Modus, Sensorausfall, Fehleingaben, lokaler Stopp (Session/verzögerter Start), Interaktionssprung, Rezeptgrenzen, `K0` während eines Uploads, verworfene Zeilen nach abgebrochenem Upload, Rezeptnamen nie als Befehl, `K0`/`C` brechen verzögerten Start ab, `K0` hält über Stufenwechsel, `c1`/`N0` schalten aus, Zahlenüberläufe. |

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

**Heizen durch die App** ist standardmäßig aus (`appHeatAllowed` in den Systemeinstellungen). Das
G30-Protokoll kennt keine Anmeldung: Ist es eingeschaltet, kann jedes Gerät in Bluetooth-Reichweite
heizen (die PIN der Web-API gilt hier nicht). Läuft ein Brauplan aus der Weboberfläche, wird ein
Heizwunsch der App abgewiesen; ebenso bei Konfigurationsfehler, unquittierter Störung, einem
fortsetzbaren Web-Lauf und fehlenden Startvoraussetzungen (Steuerfühler, Heizer, Pumpe – dieselbe
Prüfung wie beim Start im Web). Eine Abweisung beendet die App-Session im G30-Kern; sonst heizte die
App nach Wegfall des Grundes beim nächsten Stufenwechsel von selbst.

**Lokaler Stopp hat Vorrang:** Ein Stop über Weboberfläche, Langdruck am Plan-Taster oder eine
Schutzabschaltung beendet die App-Session im G30-Kern vollständig (`localStop`): Rastfolge, Timer und
ein geplanter verzögerter Heizstart enden. Früher wurde nur die Heizung ausgeschaltet; der Rasttimer
lief weiter und schaltete beim nächsten Stufenwechsel (oder nach der Verzögerung) die Heizung von
selbst wieder ein. Weiterheizen geht nur mit einem neuen, ausdrücklichen App-Befehl. Der Langdruck
startet während einer App-Session nie einen Web-Plan, sondern beendet die Session.

**Verbindungsabbruch:** Wie beim echten G30 läuft die Session weiter, auch ein geplanter verzögerter
Heizstart; das Gerät meldet das mit Hinweis und Summer. Die Weboberfläche zeigt eine aktive App-Session
mit Stop-Knopf, auch ohne laufende Regelung. Begrenzt wird ein App-Lauf durch die Schutzgrenzen der
Engine: `maxRunHours` je Phase (Maischen/Kochen; ein Aus/Ein der App unter 30 min setzt die Grenze
nicht zurück), `maxBoilMinutes`
(Trockenkochschutz, zählt über kurzes Aus/Ein hinweg weiter), Übertemperatur, Plausibilität. Stoppen
geht jederzeit am Gerät (Web, Langdruck).

**Grenzen:** Temperaturen aus Rezepten und Befehlen höchstens 105 °C (die Engine begrenzt zusätzlich
auf 110 °C); ein Rezept mit unplausiblen Werten (Temperatur außerhalb 0–105 °C, Zeiten außerhalb
0–999 min, Verzögerung über 24 h, Rastzeile ohne `temp:zeit`) wird verworfen. Ein Upload dauert
höchstens 20 s; `K0` und `Q1` werden auch während eines Uploads ausgeführt (auch an der Stelle der
Namenszeile). Befehle werden nur mit gültigem Aufbau ausgeführt (bekannter Befehlsbuchstabe, danach
nur Zahlenfelder): eine Rezeptzeile wie „Bock Dunkel“ oder „Hefeweizen“ ist nie ein Befehl, auch
wenn ein Upload lange stockt. Nach einem abgebrochenen Upload (Zeitüberschreitung, `K0`/`Q1`, lokaler
Stopp) werden zusätzlich alle Eingaben verworfen, bis die App 2 s schweigt (höchstens 25 s); nur
abschaltende Befehle (`K0`, `Q1`, `F`, `Z`, `C`, `L0`, `H`/`P` bei laufender Heizung/Pumpe) und ein
neuer Upload (`R…`) wirken in dieser Zeit. `K0`, `H` (aus) und `C` brechen auch einen geplanten
verzögerten Heizstart ab; ein verzögerter Start liegt höchstens 24 h in der Zukunft. Nach `K0`/`H`
(aus) in einer Rezept-Session heizt der nächste Stufenwechsel nicht von selbst wieder; erst `K1`,
`H`, `N`, `c`, SET oder ein neues Rezept geben die Heizung frei. Ein Sprung zu einer Interaktion
(`c`) beendet den laufenden Timer; „Wasser einfüllen“ (`c1`) und Stufe 0 (`N0`) schalten Heizung
und Pumpe aus.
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
- `skip_start` überspringt die Interaktion „Wasser einfüllen“ (dann heizt das Gerät direkt nach dem
  Upload; nicht am Original geprüft).
- `recipeInterrupted` wird nach einem Neustart nicht gesetzt: die App sieht keine unterbrochene
  Session, das Gerät heizt nach dem Neustart nicht von selbst.
- Im Leistungsmodus ändern `U`/`D` die Leistung in 10-%-Schritten.

## Tests

```sh
cd components/grainfather-ble/test
c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. gf_test.cpp ../gf_g30.cpp -o /tmp/gf_test && /tmp/gf_test
c++ -std=c++20 -I.. gf_host.cpp ../gf_g30.cpp -o /tmp/gf_host
GF_SIM_CMD=/tmp/gf_host node <grainfather>/simulator/crosscheck/crosscheck.mjs
```
