/*
 * Grainfather G30 Controller-Emulation (plattformunabhängiger Kern).
 *
 * Implementiert das BLE-Protokoll des Grainfather-G30-Controllers, wie es die
 * Grainfather-App 6.x spricht (rekonstruiert, siehe docs/BLE-PROTOKOLL.md):
 *   - App -> Controller: ASCII-Befehle (auf 19 Byte mit ' ' aufgefüllt)
 *   - Controller -> App: 17-Zeichen-Zeilen (T/X/Y/W-Status, One-Offs I/E/A/B/C)
 *
 * Der Kern kennt keine Hardware. Er bekommt die Ist-Temperatur in tick() und
 * stellt die gewünschten Stellgrößen (Sollwert, Heizung, Pumpe, Leistungsmodus)
 * über outputs() bereit. Ein Bridge-Objekt setzt diese auf die echte Hardware um.
 * Alle Temperaturen in °C.
 *
 * Nicht threadsicher: alle Aufrufe müssen aus demselben Task kommen.
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <algorithm>
#include <vector>

namespace gf
{

constexpr size_t kLineLen = 17;    // Länge jeder Controller-Zeile
constexpr size_t kCommandLen = 19; // Länge eines App-Befehls (gepaddet)
constexpr char kPadChar = 'Z';
// Verzögerter Heizstart höchstens 24 h im Voraus (früher bis 9999 min = 7 Tage, auch ohne verbundene App)
constexpr int kMaxDelayMinutes = 24 * 60;
constexpr float kMaxRecipeTempC = 105.0f; // höchste Temperatur aus App-Rezept/-Befehlen (Siedepunkt max. 105)

struct Activity
{
    bool timerActive = false;
    int timeLeftMinutes = 0;
    int timerTotalStartTime = 0;
    int timeLeftSeconds = 0;
    float targetTemperature = 0;
    float currentTemperature = 0;
    bool heat = false;
    bool pump = false;
    bool autoMode = false;
    bool stageRamp = false;
    bool interactionMode = false;
    int interactionCode = 0;
    int stageNumber = 0;
    bool delayedHeatMode = false;
    int heatPowerOutputPercentage = 0;
    bool timerPaused = false;
    bool stepMashMode = false;
    bool recipeInterrupted = false;
    bool manualPowerMode = false;
    bool spargeWaterAlertDisplayed = false;

    std::array<std::string, 4> lines() const;
};

struct Plan
{
    std::string name;
    int boilTime = 60;
    std::vector<float> mashTemps;
    std::vector<int> mashTimes;
    float mashWaterL = 0;
    float spargeWaterL = 0;
    int hopStandTime = 0;
    std::vector<int> boilAdditionTimes;
    bool boilPowerMode = false;
    bool strikeTempMode = false;
    float strikeTemperature = 0;
    int waterTreatment = 0;
    bool spargeCounter = false;
    bool spargeAlert = false;
    bool delayedSession = false;
    int delayMins = 0;
    int delaySecs = 0;
    bool skipStart = false;
};

// Parst die Zeilen eines Rezept-Uploads (Port von manual-controller.parseRecipeCommands der App)
std::optional<Plan> parseRecipe(const std::vector<std::string> &lines);
// Wertebereiche eines Rezepts prüfen (Temperaturen 0..kMaxRecipeTempC, Zeiten 0..999 min)
bool recipePlausible(const Plan &p);

// Gewünschte Stellgrößen für die Hardware
struct Outputs
{
    bool heat = false;              // Heizung freigegeben
    float setPointC = 0;            // Solltemperatur
    bool boil = false;              // Kochphase (Kochregelung/-heizungen verwenden)
    bool pump = false;              // Pumpe/Rührwerk
    bool manualPowerMode = false;   // feste Leistung statt Regelung
    uint8_t manualPowerPercent = 100;
    bool sessionActive = false;     // Rezept-Session (Auto-Modus) läuft
    float boilTempC = 100.0f;       // Siedepunkt (App-Befehl 'E')
    bool delayedStart = false;      // verzögerter Heizstart geplant (heizt später von selbst)
};

enum class Alarm
{
    Interaction, // neue Interaktion wartet auf SET
    BoilReached,
    BoilAddition,
    SpargeWater,
    TimerEnded,
};

class G30Controller
{
public:
    using LineSink = std::function<void(const std::string &line)>;
    using AlarmSink = std::function<void(Alarm)>;

    explicit G30Controller(LineSink oneOffSink = nullptr, AlarmSink alarmSink = nullptr);

    // Verarbeitet einen Befehl der App (rohe Bytes oder bereits als String)
    void write(const std::string &raw);

    // Zeitfortschritt (Sekunden) und aktuelle Ist-Temperatur; NaN = kein gültiger Messwert
    void tick(float dtSeconds, float currentTempC);

    // SET-Taste am Gerät (z. B. Hardware-Taster). Meldet 'I' an die App.
    void pressSetOnUnit();

    Activity activity() const;
    std::array<std::string, 4> statusLines() const { return activity().lines(); }
    Outputs outputs() const;

    // Leistungsanzeige für die W-Zeile (z. B. PID-Ausgang der Hardware)
    void setReportedHeatPercent(int pct) { reportedHeatPct = pct; }

    // Einstellungen
    float rampMarginC = 0.5f;    // Rampe gilt als erreicht bei Ist >= Soll - Marge
    float boilReachedMarginC = 1.0f;
    float boilTempC() const { return boilTemp; }
    bool autoMode() const { return autoModeOn; }
    const std::optional<Plan> &plan() const { return currentPlan; }
    std::string phaseName() const;

    void endSession();

    // Lokaler Stop am Gerät (Web, Taster, Schutzabschaltung): Heizung aus, wie "K0" der App.
    // Die Session bleibt erhalten; die App sieht den Zustand in der Statuszeile.
    void forceHeatOff();
    // lokaler Stopp: Session, Timer und verzögerten Start beenden (kein automatisches Wiederheizen)
    void localStop();

private:
    struct Timer
    {
        int status = 0;
        float remaining = 0; // Sekunden
        int total = 0;       // Minuten
        bool paused = false;
    };

    LineSink oneOffSink;
    AlarmSink alarmSink;

    // Rezept-Empfang
    bool receivingRecipe = false;
    std::vector<std::string> recipeLines;
    int recipeMashSteps = 0;
    float recipeIdleS = 0; // Abbruch eines unvollständigen Uploads nach Timeout
    float recipeTotalS = 0; // Gesamtdauer des Uploads (höchstens 20 s)
    // Nach einem abgebrochenen Upload werden die restlichen Rezeptzeilen verworfen, bis die App 2 s
    // schweigt (höchstens 25 s). Sonst würden sie als Befehle ausgeführt (Name "Bock" -> "B" =
    // verzögerter Heizstart, "Hefe" -> "H" = Heizung ein). Nur K0/Q1 wirken in dieser Zeit.
    bool discardingRecipe = false;
    float discardIdleS = 0;
    float discardTotalS = 0;
    void abortUpload();
    // Nach "Heizung aus" (K0/H) im Auto-Modus heizt die Session nicht von selbst wieder (Stufenwechsel,
    // Rampenstart, Ablauf eines verzögerten Starts), bis ein ausdrücklicher Befehl kommt
    // (K1, H ein, N, c, SET, neues Rezept). Früher schaltete der nächste Stufenwechsel die Heizung ein.
    bool heatLocked = false;
    void cancelDelayedStart();
    void commandInner(const std::string &cmd);
    void tickInner(float dt, float tempC);

    float boilTemp = 100.0f;
    float currentTemp = std::numeric_limits<float>::quiet_NaN();
    int reportedHeatPct = -1;

    std::optional<Plan> currentPlan;
    bool autoModeOn = false;
    int stage = 0;
    bool stageRamp = false;
    bool interactionMode = false;
    int interactionCode = 0;
    bool heat = false;
    bool pump = false;
    bool manualPowerMode = false;
    uint8_t manualPowerPct = 100;
    bool delayedHeatMode = false;
    bool recipeInterrupted = false;
    bool spargeAlertDisplayed = false;
    float setPoint = 0;
    Timer timer;
    std::vector<int> pendingAdds;
    bool spargeAlerted = false;
    bool boilReachedSent = false;
    bool manualTimerAlarmed = false;

    // Optionen d/e/h (werden nur gespeichert)
    bool spargeCounterMode = false;
    bool boilControlMode = false;
    bool spargeAlertMode = false;

    int nMash() const { return currentPlan ? (int)std::min(currentPlan->mashTemps.size(), currentPlan->mashTimes.size()) : 0; }
    // Bereichsgeprüfte Zugriffe (1-basiert wie die Stufennummer); außerhalb: 0
    int mashTimeAt(int stageNo) const { return (stageNo >= 1 && stageNo <= nMash()) ? currentPlan->mashTimes[stageNo - 1] : 0; }
    float mashTempAt(int stageNo) const { return (stageNo >= 1 && stageNo <= nMash()) ? currentPlan->mashTemps[stageNo - 1] : 0.0f; }
    int recipeExpectedLines() const;
    void reset();
    void command(const std::string &cmd);
    bool loadRecipe(const std::vector<std::string> &lines);
    void setInteraction(int code);
    void setTimerMinutes(int m);
    void setTimerJump(int totalMin, float remainingSec);
    void cancelTimer();
    void nextStage();
    void startRamp();
    void checkRamp();
    void startSparge();
    void endTimedStage();
    void interactionComplete();
    void pressSet();
    void armBoilAdds();
    void checkBoilAdds();
    void consumePassedAdds(int newM, int oldM);
    void checkSpargeAlert();
    void skipToStage(int stage, bool canEdit, int mins, int secs, bool skipRamp);
    void skipToInteraction(int code);
    void emitOneOff(const std::string &line);
    void alarm(Alarm a);
};

// Hilfsfunktionen (auch für Tests)
std::string padLine(const std::string &body);
std::string oneOffLine(char kind, const std::string &value = "");
std::string formatTemp(float v); // eine Nachkommastelle

} // namespace gf
