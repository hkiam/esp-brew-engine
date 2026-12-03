/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 */
#ifndef MAIN_BrewEngine_H_
#define MAIN_BrewEngine_H_

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"
#include <esp_http_server.h>
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_lcd_io_i2c.h"
#include "esp_lcd_panel_io.h"

#include <iostream>
#include <string>
#include <sstream>
#include <functional> //function pass
#include <chrono>
#include <iomanip>
#include <ranges>
#include <map>
#include <vector>
#include <atomic>
#include <mutex>
#include <optional>
#include <memory>
#include <deque>
#include <cmath>
#include <algorithm>
#include <cctype>

#include "onewire_bus.h"
#include "ds18b20.h"

#include "mqtt_client.h"

#include "pidController.hpp"
#include "plausibility.h"
#include "safety.h"
#include "boil-control.h"
#include "brew-log.h"

#include "heater.h"

#include "mash-schedule.h"
#include "execution-step.h"
#include "temperature-sensor.h"
#include "notification.h"

#include "settings-manager.h"

#include "nlohmann_json.hpp"

#define ONEWIRE_MAX_DS18B20 10

enum TemperatureScale
{
    Celsius = 0,
    Fahrenheit = 1
};

enum BoostStatus
{
    Off = 0,
    Boost = 1,
    Rest = 2
};

using namespace std;
using namespace std::chrono;
using std::cout;
using std::endl;
using json = nlohmann::json;

// Steuerung durch eine externe Quelle (z. B. Grainfather-App über BLE). Temperaturen in °C.
struct ExternalControl
{
    bool heat = false;                       // Heizung freigegeben
    float targetC = 0;                       // Solltemperatur
    bool boil = false;                       // Kochregelung/-heizungen verwenden
    std::optional<uint8_t> powerPercent;     // feste Leistung statt PID
    bool pump = false;                       // Pumpe/Rührwerk
    bool session = false;                    // externe Rezept-Session aktiv
    float boilTempC = 100;                   // Siedepunkt laut App (Befehl 'E')
    bool delayedStart = false;               // App hat einen verzögerten Heizstart geplant

    bool operator==(const ExternalControl &o) const = default;
};

class BrewEngine
{
private:
    // Argument der Steuer-Tasks: jede start()-Runde bekommt eine eigene Generation, damit
    // Tasks einer gestoppten Runde sicher enden (früher: Stop+Start <1 s -> doppelte Tasks).
    struct LoopArg
    {
        BrewEngine *engine;
        uint32_t generation;
    };
    bool loopAlive(uint32_t generation) const { return this->run && this->controlRun && this->controlGeneration == generation; }
    void startControlTasks(bool withSchedule);
    string hardwareStartCheck(string *code);
    string sensorChangeWhileRunning(const json &list);
    string scheduleStartCheck(MashSchedule *schedule, int startStep, string *code);
    // latchExternal: App darf nicht selbst wieder einschalten; keepRunState: Lauf bleibt fortsetzbar
    void stopUnlocked(bool latchExternal = true, bool keepRunState = false);
    // Schutzabschaltung: stoppt, setzt Störung (muss quittiert werden), Rührwerk aus, Alarm
    // keepRun: der Lauf bleibt nach Behebung/Quittung fortsetzbar (Fehler, die nicht gegen ein
    // Weiterbrauen sprechen: Task-Ausnahme, Haltegrenze, Fühler-/Heizerfehler)
    void safetyStop(const string &code, const string &message, const char *status = "Fault", bool keepRun = false);
    void idleHeatingFault(float tempC);
    // ungefangene Ausnahme in einem Task: Heizung aus, Schutzabschaltung (statt Neustart)
    void taskException(const char *task, const char *what, uint32_t generation, bool checkGeneration); // Heizen ohne Programm: Ausgänge hochohmig, Polarität neu bestätigen
    void allHeatersOff();
    bool temperatureValid();
    void shiftRunningTimes(std::chrono::seconds delta);
    static bool validOutputPin(int pin);
    void initOutputPin(gpio_num_t pin);
    void setHighImpedance(gpio_num_t pin);
    std::vector<safety::PinUse> pinUses();
    void checkPinConfiguration();

    static void readLoop(void *arg);
    static void pidLoop(void *arg);
    static void outputLoop(void *arg);
    static void controlLoop(void *arg);
    static void stirLoop(void *arg);
    static void displayLoop(void *arg);
    static void buttonLoop(void *arg);
    static void reboot(void *arg);
    static void factoryReset(void *arg);
    static void buzzer(void *arg);

    void readTempSensorSettings();
    void detectOnewireTemperatureSensors();
    void initOneWire();
    void initMqtt();
    void initHeaters();
    void initDisplay();
    void initButtons();
    esp_err_t displayWriteByte(uint8_t value, bool data);
    esp_err_t displayWriteLine(uint8_t row, const char *text);
    void readSystemSettings();
    void readSettings();
    void saveMashSchedules();
    void convertTemperatureScale(TemperatureScale to); // Pläne/Sollwerte beim Wechsel °C/°F umrechnen
    void setMashSchedule(const json &jSchedule, bool persist);
    void savePIDSettings();
    string saveSystemSettingsJson(json config); // Kopie: fehlende Felder werden per operator[] als null gelesen; liefert Fehlertext
    void addDefaultMash();
    // startStep: ab dieser Rast (0-basiert); firstHoldSeconds >= 0: verbleibende Haltezeit der ersten Rast (Fortsetzen)
    bool start(string *error = nullptr, string *code = nullptr, int startStep = 0);
    bool loadSchedule(int startStep, int firstHoldSeconds = -1, bool mashedIn = false);
    void recalculateScheduleAfterOverTime();
    void stop();
    void logRemote(const string &message);
    void addDefaultHeaters();
    void readHeaterSettings();
    void saveHeaterSettings(const json &jHeaters);

    void saveTempSensorSettings(const json &jTempSensors);
    void startStir(const json &stirConfig);
    void stopStir();
    string bootIntoRecovery();

    string processCommand(const string &payLoad, const string &pin = "", const string &client = "");

    httpd_handle_t startWebserver(void);
    void stopWebserver(httpd_handle_t server);
    static esp_err_t indexGetHandler(httpd_req_t *req);
    static esp_err_t logoGetHandler(httpd_req_t *req);
    static esp_err_t manifestGetHandler(httpd_req_t *req);
    static esp_err_t otherGetHandler(httpd_req_t *req);
    static esp_err_t apiPostHandler(httpd_req_t *req);
    static esp_err_t apiOptionsHandler(httpd_req_t *req);

    // small helpers
    static string to_iso_8601(std::chrono::time_point<std::chrono::system_clock> t);

    SettingsManager *settingsManager;
    httpd_handle_t server;

    TemperatureScale temperatureScale = Celsius;
    float temperature = 0;                                         // average temp, we use float beceasue ds18b20_get_temperature returns float, no point in going more percise
    float targetTemperature = 0;                                   // requested temp
    std::optional<float> overrideTargetTemperature = std::nullopt; // manualy overwritten temp
    std::map<uint64_t, float> currentTemperatures;                 // map with last temp for each sensor
    TempLog tempLog{2400};                                         // Verlauf (0,1 K, ~19 KB fest), bleibt über Läufe erhalten
    EventLog eventLog{150};                                        // Ereignisse des Suds (CSV-Export)
    NotifyLog notifyLog{20};                                       // ausgelöste Hinweise/Alarme mit Quittung
    int64_t lastLogPointUs = 0;
    float lastLogPointTemp = NAN;
    void logEvent(const string &type, const string &text);         // Ereignisprotokoll + MQTT
    uint32_t raiseEvent(const string &kind, const string &name, const string &message, bool buzzer, uint8_t beeps = 1);
    int64_t lastRepeatBeepUs = 0;
    void repeatAlarm(int64_t nowUs);

    // pid
    uint8_t pidOutput = 0;
    std::optional<int8_t> manualOverrideOutput = std::nullopt;

    double mashkP = 10;
    double mashkI = 1;
    double mashkD = 10;

    double boilkP = 10;
    double boilkI = 2;
    double boilkD = 2;

    uint16_t pidLoopTime = 60; // time in seconds for a full loop,
    std::atomic<bool> resetPitTime{false}; // bool to reset pit , we do this when out target changes
    float tempMargin = 0.5;    // we don't want to nitpick about 0.5°C, water heating is not that percise

    uint8_t boostModeUntil = 85; // 0 = Boost aus (alter Prozentwert, nur noch als Schalter)
    uint8_t boostOffsetK = 8;    // Boost endet so viele Kelvin unter dem Ziel

    // Sicherheitsgrenzen
    uint16_t maxBoilMinutes = 150;    // ununterbrochenes Kochen
    uint8_t maxRunHours = 6;          // Läufe ohne Plan (manuell, App)
    uint16_t maxOvertimeMinutes = 180; // Aufheiz-Überzeit einer Rast
    uint16_t kettleVolumeL = 0;       // 0 = unbekannt
    float expectedRateKPerMin();      // erwartete Aufheizrate bei 100 % in K/min (NaN = unbekannt)
    int64_t runStartUs = 0;

    // Kochen: Schritte mit Ziel >= Siedepunkt werden auf den Siedepunkt begrenzt und gelten ab
    // Siedepunkt - 1 K als erreicht; danach heizt eine feste Kochleistung statt des PID
    // (der PID köchelt am Siedepunkt nur, weil die Temperatur dort nicht weiter steigt).
    float boilTemperatureC = 100;   // einstellbar (Höhenlage)
    float detectedBoilC = NAN;      // erkannter tatsächlicher Siedepunkt (Stagnation), NAN = keiner
    BoilControl boilControl;        // Kochzeit/Verriegelung; übersteht kurze Neustarts der Regelung (App K0/K1)
    int64_t boilTrackedUs = INT64_MIN / 2; // letzte Kochzeit-Fortschreibung
    uint8_t boilPowerPercent = 100; // feste Leistung beim Kochen
    float activeBoilTempC();        // App-Siedepunkt, wenn die App regelt, sonst Einstellung
    float boilPointDisplay();       // Siedepunkt in der Anzeigeeinheit
    float kelvinDisplay(float k) { return this->temperatureScale == Fahrenheit ? k * 1.8f : k; }

    // Ablauf
    bool paused = false;            // Plan angehalten (Temperatur wird weiter gehalten)
    // Uhrenabgleich des Ablaufs (für saveRunState: Uhrsprung, den der Ablauf noch nicht verschoben hat)
    bool ctlClockValid = false;
    std::chrono::system_clock::time_point ctlLastSystem;
    std::chrono::steady_clock::time_point ctlLastSteady;
    string faultMessage;            // letzte Schutzabschaltung
    string faultCode;               // OVERTEMP, NO_RISE, ...
    bool faultAcked = true;         // Start erst nach Quittung (AckFault, Taster)
    string configFault;             // Konfigurationsfehler, blockiert das Heizen
    std::vector<string> pinWarnings;
    bool polarityConfirmed = false; // invertOutputs wurde einmal bewusst gespeichert
    bool outputsEnabled = false;    // Ausgänge aktiv (sonst hochohmig)
    bool plausibilityChecks = true;

    // Bestätigung (Einmaischen, Läutern ...): Plan steht, Temperatur wird gehalten
    struct AwaitConfirm
    {
        uint32_t seq;
        string name;
        string message;
        string kind; // start, end
        time_t since;
    };
    std::optional<AwaitConfirm> awaitingConfirm;
    bool runScheduleSaved = false;
    bool stepSkipped = false; // skipStep -> controlTick setzt den Boost-Zustand zurück // Plan des Laufs liegt unter "runSched" im NVS
    std::atomic<bool> buzzerBusy{false};
    bool mashInConfirmed = false; // Einmaischen der aktuellen Rast bestätigt (für das Fortsetzen)
    bool confirm(std::optional<uint32_t> seq);

    // Fortsetzen nach Neustart
    std::unique_ptr<MashSchedule> runningSchedule; // Kopie des laufenden Plans (Bearbeiten während des Laufs ist sicher)
    json resumeInfo;                               // null = nichts fortzusetzen
    int64_t lastRunSaveUs = 0;
    bool runSavePending = false;
    int64_t extDisconnectNotifyUs = INT64_MIN / 2; // letzter Hinweis "App getrennt" // erzwungenes Speichern wegen Uhrsprung verschoben
    void saveRunState(bool force = false, bool stopping = false); // stopping: beim Anhalten (controlRun schon false)
    void clearRunState();
    void readRunState();
    bool resumeRun(string *error, string *code);
    string resetReason;

    // Zugriffsschutz
    string apiPin;
    bool acceptDefaultApPassword = false;
    struct PinGuard
    {
        string client;
        int failures;
        int lockouts;
        int64_t lockedUntilUs;
        int64_t lastOkUs; // letzte richtige PIN (bekannter Client, von der globalen Sperre ausgenommen)
    };
    std::deque<PinGuard> pinGuards; // PIN-Fehlversuche je Client (unter apiMutex)
    // globale Bremse gegen Durchprobieren mit wechselnden Absenderadressen (unter apiMutex)
    int64_t pinFailWindowStartUs = 0;
    int pinFailCount = 0;
    int64_t pinGlobalLockedUntilUs = 0;
    std::deque<std::pair<string, string>> requestCache; // requestId -> Antwort
    std::mutex apiMutex;                                 // PIN-Zähler, requestCache

    // App
    bool appHeatAllowed = false;
    bool heatRequiresPump = false;
    bool heatWaitPump = false;
    std::atomic<bool> stirOutputOn{false};
    void applyStepPump(const string &pump);

    // MQTT: Senden außerhalb des stateMutex
    std::mutex mqttMutex;
    std::deque<std::pair<string, string>> mqttQueue; // topic, payload
    void flushMqtt();
    struct ControlState
    {
        bool resetPIDNextStep = false;
        float boostUntil = NAN;
        bool boostDone = false;
        float restMaxTemp = -1000;
        int64_t restMaxUs = 0;
        int64_t restStartUs = 0;
        int lastMashStep = -2;
        int64_t overTimeStartUs = 0;
        float overTimeStartTemp = 0;
        bool overTimeAlarmed = false;
        std::deque<std::pair<int64_t, float>> overTimeSamples;
    };
    void controlTick(ControlState &st, system_clock::time_point now);
    bool skipStep();
    void fireNotification(Notification *notification);
    string validateSchedule(MashSchedule *schedule);

    // Sicherheit
    safety::SpreadMonitor spreadMonitor;
    float maxControlTempC = NAN;               // höchster Steuerfühler (°C, kompensiert)
    std::atomic<int64_t> lastValidTemperatureUs{0}; // Zeitpunkt der letzten gültigen Messung
    std::atomic<int64_t> pidHeartbeatUs{0};    // outputLoop schaltet ab, wenn der PID-Task hängt
    bool sensorFault = false;

    // Synchronisation: stateMutex schützt Programm-/Schedule-/Log-Zustand,
    // sensorMutex den 1-Wire-Bus und die Sensorliste. Reihenfolge immer state -> sensor.
    std::recursive_mutex stateMutex;
    std::recursive_mutex sensorMutex;
    std::atomic<uint32_t> controlGeneration{0};

    // minimal freier Stack je Task (Review #27, Kommando GetStackInfo)
    std::mutex stackMutex;
    std::map<string, uint32_t> stackFreeMin;
    void noteStack(const char *name);

    // externe Steuerung (BLE)
    bool extActive = false;
    bool extStirOwned = false;
    ExternalControl extApplied;
    bool extOwnsRun = false;                   // laufende Regelung wurde von der App gestartet
    bool extBlocked = false;                   // nach lokalem Stop: Heizen der App ignorieren bis "Heizung aus"
    std::atomic<bool> extStopRequest{false};  // G30-Kern soll Heizung aus melden
    std::atomic<bool> extAbortRequest{false}; // lokaler Stopp: G30-Session beenden (Timer, verzögerter Start)
    bool extLastPhaseBoil = false;             // letzte Phase eines App-Laufs (Laufzeitgrenze je Phase)
    int64_t extHeatOffUs = INT64_MIN / 2;      // App hat zuletzt die Heizung ausgeschaltet
    bool extHeatRefusedLogged = false;        // abgewiesenen Heizwunsch nur einmal protokollieren

    // execution
    std::atomic<bool> run{false};
    std::atomic<bool> controlRun{false}; // true when a program is running
    bool boilRun = false;      // true when a boil schedule  is running
    bool outputsInitialized = false;
    std::atomic<BoostStatus> boostStatus{Off}; // Status of boost

    bool inOverTime = false; // when a step time isn't reached we go in overtime, we need this to know that we need recalcualtion

    string statusText = "Idle";
    std::map<string, MashSchedule *> mashSchedules;
    string selectedMashScheduleName;
    uint16_t currentMashStep;

    std::map<uint16_t, ExecutionStep *> executionSteps; // calculated real steps
    uint16_t currentExecutionStep = 0;
    uint16_t stepInterval = 60;  // calcualte a substep every x seconds
    uint16_t runningVersion = 0; // we increase our version after recalc, so client can keep uptodate with planning

    // IO
    uint8_t gpioHigh = 1;
    uint8_t gpioLow = 0;
    bool invertOutputs;

    std::vector<Heater *> heaters; // we support up to 10 heaters

    gpio_num_t oneWire_PIN;
    gpio_num_t displayScl_PIN;
    gpio_num_t displaySda_PIN;
    uint8_t displayAddress;
    gpio_num_t stir_PIN;
    gpio_num_t stirButton_PIN;
    gpio_num_t scheduleButton_PIN;
    gpio_num_t nextScheduleButton_PIN;
    gpio_num_t buzzer_PIN;

    uint8_t buzzerTime; // in seconds

    i2c_master_bus_handle_t displayBus = NULL;
    esp_lcd_panel_io_handle_t displayIo = NULL;

    std::deque<Notification *> notifications;

    string mqttUri;

    // MQTT
    bool mqttEnabled = false; // when broker is set and connection sucseeds we set this to true
    esp_mqtt_client_handle_t mqttClient;
    string mqttTopic = "";
    string mqttTopicLog = "";

    // stirring/pumping
    TaskHandle_t stirLoopHandle = NULL;
    string stirStatusText = "Idle";
    std::atomic<bool> stirRun{false};
    std::atomic<uint32_t> stirGeneration{0};
    uint16_t stirTimeSpan = 10; // stir timespan in minutes
    uint16_t stirIntervalStart = 0;
    uint16_t stirIntervalStop = 5;
    system_clock::time_point stirStartCycle;

    // one wire
    onewire_bus_handle_t obh = NULL;
    std::map<uint64_t, TemperatureSensor *> sensors; // map with sensor id and handle

public:
    BrewEngine(SettingsManager *settingsManager); // constructor
    void InitOutputs(); // GPIOs so früh wie möglich in sicheren Zustand (vor WLAN-Aufbau)
    void Init();

    // Schnittstelle für externe Steuerung (Grainfather-BLE). Threadsicher.
    void SetExternalControl(const ExternalControl &control);
    bool ConsumeExternalStopRequest();
    bool ConsumeExternalAbortRequest(); // lokaler Stopp: App-Session im G30-Kern beenden
    void ExternalConnectionChanged(int connections); // App verbunden/getrennt (Protokoll) // true einmalig nach einem lokalen Stop während App-Heizen
    float GetTemperatureC(); // NaN, wenn kein gültiger Messwert vorliegt
    int GetOutputPercent();
    void Beep(uint8_t count = 1);
    std::function<void()> PressSetCallback;          // Schedule-Taster während externer Session = SET
    std::function<string()> ExternalStatusText;      // Zeile 4 im Display
    std::function<json()> ExternalStatusJson;        // Zusatzinfo im "Data"-Kommando

    string Hostname;

    // callbacks
    std::function<json()> GetWifiSettingsJson;
    std::function<void(json)> SaveWifiSettingsJson;
    std::function<json()> ScanWifiJson;
    std::function<bool()> IsApPasswordPublic;
};

#endif /* MAIN_BrewEngine_H_ */
