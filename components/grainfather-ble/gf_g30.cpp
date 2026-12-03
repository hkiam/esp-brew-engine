/*
 * Grainfather G30 Controller-Emulation – siehe gf_g30.h
 */
#include "gf_g30.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace gf
{

namespace
{

std::vector<std::string> fields(const std::string &s)
{
    std::vector<std::string> out;
    std::string cur;
    for (char c : s)
    {
        if (c == ',')
        {
            out.push_back(cur);
            cur.clear();
        }
        else
        {
            cur.push_back(c);
        }
    }
    out.push_back(cur);
    return out;
}

// parseInt-Semantik: führende Ganzzahl, sonst Default
int toInt(const std::string &s, int def = 0)
{
    const char *p = s.c_str();
    while (*p == ' ')
        p++;
    char *end = nullptr;
    long v = std::strtol(p, &end, 10);
    return end == p ? def : (int)std::clamp<long>(v, INT_MIN, INT_MAX);
}

float toNum(const std::string &s, float def = 0)
{
    const char *p = s.c_str();
    while (*p == ' ')
        p++;
    char *end = nullptr;
    float v = std::strtof(p, &end);
    return (end == p || !std::isfinite(v)) ? def : v;
}

std::string field(const std::vector<std::string> &f, size_t i)
{
    return i < f.size() ? f[i] : std::string();
}

const char *b(bool v) { return v ? "1" : "0"; }

} // namespace

std::string formatTemp(float v)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%.1f", std::isfinite(v) ? v : 0.0f);
    return buf;
}

std::string padLine(const std::string &body)
{
    std::string s = body.substr(0, kLineLen);
    s.resize(kLineLen, kPadChar);
    return s;
}

std::string oneOffLine(char kind, const std::string &value)
{
    switch (kind)
    {
    case 'I':
        return padLine("I" + (value.empty() ? std::string("0") : value) + ",");
    case 'C':
        return padLine("C" + value + ",");
    default:
        return padLine(std::string(1, kind) + ",");
    }
}

std::array<std::string, 4> Activity::lines() const
{
    char buf[48];
    std::array<std::string, 4> l;
    std::snprintf(buf, sizeof(buf), "T%s,%d,%d,%d,", b(timerActive), timeLeftMinutes, timerTotalStartTime, timeLeftSeconds);
    l[0] = padLine(buf);
    l[1] = padLine("X" + formatTemp(targetTemperature) + "," + formatTemp(currentTemperature) + ",");
    std::snprintf(buf, sizeof(buf), "Y%s,%s,%s,%s,%s,%d,%d,%s,", b(heat), b(pump), b(autoMode), b(stageRamp),
                  b(interactionMode), interactionCode, stageNumber, b(delayedHeatMode));
    l[2] = padLine(buf);
    std::snprintf(buf, sizeof(buf), "W%d,%s,%s,%s,%s,%s,", heatPowerOutputPercentage, b(timerPaused), b(stepMashMode),
                  b(recipeInterrupted), b(manualPowerMode), b(spargeWaterAlertDisplayed));
    l[3] = padLine(buf);
    return l;
}

// Rezept nur mit sinnvollen Werten übernehmen. Früher wurden Temperaturen nicht begrenzt (z. B. "1e9"
// -> Kochen statt Maischen) und eine verlorene Zeile verschob alle folgenden Felder unbemerkt.
bool recipePlausible(const Plan &p)
{
    auto tempOk = [](float t)
    { return std::isfinite(t) && t >= 0.0f && t <= kMaxRecipeTempC; };
    auto minutesOk = [](int m)
    { return m >= 0 && m <= 999; };
    if (!minutesOk(p.boilTime) || !minutesOk(p.hopStandTime) || p.delayMins < 0 || p.delayMins > kMaxDelayMinutes || p.delaySecs < 0 || p.delaySecs > 59)
        return false;
    if (p.strikeTempMode && !tempOk(p.strikeTemperature))
        return false;
    for (float t : p.mashTemps)
        if (!tempOk(t))
            return false;
    for (int m : p.mashTimes)
        if (!minutesOk(m))
            return false;
    for (int a : p.boilAdditionTimes)
        if (!minutesOk(a))
            return false;
    return std::isfinite(p.mashWaterL) && std::isfinite(p.spargeWaterL);
}

std::optional<Plan> parseRecipe(const std::vector<std::string> &lines)
{
    if (lines.empty() || lines[0].empty() || lines[0][0] != 'R')
        return std::nullopt;
    auto line = [&](size_t i)
    { return i < lines.size() ? lines[i] : std::string(); };

    Plan p;
    auto a = fields(lines[0].substr(1));
    p.boilTime = toInt(field(a, 0), 60);
    int nMash = std::clamp(toInt(field(a, 1)), 0, 99);
    p.mashWaterL = toNum(field(a, 2));
    p.spargeWaterL = toNum(field(a, 3));

    auto d = fields(line(1));
    p.waterTreatment = toInt(field(d, 0));
    p.spargeCounter = toInt(field(d, 1)) != 0;
    p.spargeAlert = toInt(field(d, 2)) != 0;
    p.delayedSession = toInt(field(d, 3)) != 0;
    p.skipStart = toInt(field(d, 4)) != 0;

    p.name = line(2);

    auto h = fields(line(3));
    p.hopStandTime = toInt(field(h, 0));
    int nAdds = std::clamp(toInt(field(h, 1)), 0, 10);
    p.boilPowerMode = toInt(field(h, 2)) != 0;
    p.strikeTempMode = toInt(field(h, 3)) != 0;

    size_t idx = 4;
    for (int i = 0; i < nAdds; i++, idx++)
        p.boilAdditionTimes.push_back(toInt(field(fields(line(idx)), 0)));
    if (p.strikeTempMode)
        p.strikeTemperature = toNum(field(fields(line(idx++)), 0), NAN);
    for (int i = 0; i < nMash; i++, idx++)
    {
        std::string s = line(idx);
        auto colon = s.find(':');
        if (colon == std::string::npos)
            return std::nullopt; // Rastzeile ohne "temp:zeit": Zeilen verrutscht (verlorene Zeile?)
        std::string t = s.substr(0, colon);
        std::string m = s.substr(colon + 1);
        p.mashTemps.push_back(toNum(t, NAN));
        p.mashTimes.push_back(toInt(field(fields(m), 0)));
    }
    if (p.delayedSession && idx < lines.size())
    {
        auto f = fields(lines[idx]);
        p.delayMins = toInt(field(f, 0));
        p.delaySecs = toInt(field(f, 1));
    }
    if (!recipePlausible(p))
        return std::nullopt;
    return p;
}

G30Controller::G30Controller(LineSink oneOffSink, AlarmSink alarmSink)
    : oneOffSink(std::move(oneOffSink)), alarmSink(std::move(alarmSink))
{
    reset();
}

void G30Controller::reset()
{
    currentPlan.reset();
    autoModeOn = false;
    heatLocked = false;
    stage = 0;
    stageRamp = false;
    interactionMode = false;
    interactionCode = 0;
    heat = false;
    pump = false;
    manualPowerMode = false;
    delayedHeatMode = false;
    recipeInterrupted = false;
    spargeAlertDisplayed = false;
    setPoint = 0;
    timer = Timer();
    pendingAdds.clear();
    spargeAlerted = false;
    boilReachedSent = false;
    manualTimerAlarmed = false;
}

void G30Controller::endSession() { reset(); }

void G30Controller::forceHeatOff()
{
    heat = false;
    stageRamp = false;
}

void G30Controller::localStop()
{
    // Stop am Gerät (Web, Taster, Schutzabschaltung): die Session endet vollständig. Früher wurde nur
    // die Heizung ausgeschaltet; Timer, Rastfolge und ein verzögerter Heizstart liefen weiter und
    // schalteten die Heizung beim nächsten Stufenwechsel bzw. nach der Verzögerung selbst wieder ein.
    // Weiterheizen geht danach nur mit einem neuen, ausdrücklichen Befehl der App.
    if (receivingRecipe)
        abortUpload(); // Rest des Uploads nicht als Befehle ausführen
    reset();
}

void G30Controller::abortUpload()
{
    receivingRecipe = false;
    recipeLines.clear();
    discardingRecipe = true;
    discardIdleS = 0;
    discardTotalS = 0;
}

// "Heizung aus" (K0) und "Session beenden" (Q1), nur mit Füllzeichen/Komma danach
static bool isSafetyCommand(const std::string &cmd)
{
    std::string s = cmd;
    while (!s.empty() && (s.back() == kPadChar || s.back() == ','))
        s.pop_back();
    return s == "K0" || s == "Q1";
}

// Rest eines Befehls ohne Füllzeichen und abschließende Kommas
static std::string commandArgs(const std::string &cmd)
{
    std::string s = cmd.size() > 1 ? cmd.substr(1) : std::string();
    while (!s.empty() && (s.back() == kPadChar || s.back() == ','))
        s.pop_back();
    return s;
}

// Aufbau prüfen: bekannter Befehlsbuchstabe, danach nur Zahlenfelder (oder nichts). Damit ist eine
// Rezeptzeile mit Buchstaben (Name "Hefeweizen", "Bock Dunkel") nie ein gültiger Befehl - unabhängig
// davon, wie lange ein abgebrochener Upload stockt. Früher lief "Hefe..." als H (Heizung ein).
static bool wellFormedCommand(const std::string &cmd)
{
    static const std::string known = "HPTIFCGMAV!ZXgUDBKLQSWNca$EJfdehR";
    if (cmd.empty() || known.find(cmd[0]) == std::string::npos)
        return false;
    return commandArgs(cmd).find_first_not_of("0123456789.,-") == std::string::npos;
}

// Befehle, die nur abschalten (wirken auch, während Reste eines abgebrochenen Uploads verworfen werden)
static bool isShutoffCommand(const std::string &cmd, bool heat, bool pump)
{
    if (isSafetyCommand(cmd))
        return true;
    std::string args = commandArgs(cmd);
    switch (cmd.empty() ? 0 : cmd[0])
    {
    case 'F':
    case 'Z':
    case 'C':
        return args.empty();
    case 'L':
        return args == "0";
    case 'H':
        return args.empty() && heat;
    case 'P':
        return args.empty() && pump;
    default:
        return false;
    }
}

std::string G30Controller::phaseName() const
{
    if (!autoModeOn)
        return "manual";
    int n = nMash();
    if (stage <= 0)
        return "prep";
    if (stage <= n)
        return "mash";
    if (stage == n + 1)
        return "sparge";
    if (stage == n + 2)
        return "boil";
    if (stage == n + 3)
        return "hopstand";
    return "chill";
}

Activity G30Controller::activity() const
{
    Activity a;
    int t = std::max(0, (int)std::ceil(timer.remaining));
    if (t > 0)
    {
        int s = t % 60;
        a.timeLeftMinutes = s == 0 ? t / 60 : t / 60 + 1;
        a.timeLeftSeconds = s == 0 ? 60 : s;
    }
    a.timerActive = timer.status == 1;
    a.timerTotalStartTime = timer.total;
    a.targetTemperature = setPoint;
    a.currentTemperature = std::isfinite(currentTemp) ? std::round(currentTemp * 10.0f) / 10.0f : 0.0f;
    a.heat = heat;
    a.pump = pump;
    a.autoMode = autoModeOn;
    a.stageRamp = stageRamp;
    a.interactionMode = interactionMode;
    a.interactionCode = interactionCode;
    a.stageNumber = stage;
    a.delayedHeatMode = delayedHeatMode;
    if (!heat || delayedHeatMode)
        a.heatPowerOutputPercentage = 0;
    else if (manualPowerMode)
        a.heatPowerOutputPercentage = manualPowerPct;
    else
        a.heatPowerOutputPercentage = reportedHeatPct >= 0 ? std::min(100, reportedHeatPct) : 0;
    a.timerPaused = timer.paused;
    a.stepMashMode = autoModeOn && nMash() > 1;
    a.recipeInterrupted = recipeInterrupted;
    a.manualPowerMode = manualPowerMode;
    a.spargeWaterAlertDisplayed = spargeAlertDisplayed;
    return a;
}

Outputs G30Controller::outputs() const
{
    Outputs o;
    o.heat = heat && !delayedHeatMode;
    o.setPointC = setPoint;
    o.boil = setPoint >= boilTemp - 2.01f; // Kochen und Läutern (Soll = Kochtemp - 2)
    o.pump = pump;
    o.manualPowerMode = manualPowerMode;
    o.manualPowerPercent = manualPowerPct;
    o.sessionActive = autoModeOn;
    o.boilTempC = boilTemp;
    o.delayedStart = delayedHeatMode;
    return o;
}

void G30Controller::emitOneOff(const std::string &line)
{
    if (oneOffSink)
        oneOffSink(line);
}

void G30Controller::alarm(Alarm a)
{
    if (alarmSink)
        alarmSink(a);
}

void G30Controller::setInteraction(int code)
{
    interactionCode = code;
    interactionMode = true;
    if (code > 0)
        alarm(Alarm::Interaction);
}

// ------------------------------------------------------------------ Timer
void G30Controller::setTimerMinutes(int m)
{
    int t = std::clamp(m, 1, 9999);
    timer = {1, 60.0f * t, t, false};
    armBoilAdds();
}

void G30Controller::setTimerJump(int totalMin, float remainingSec)
{
    float prev = timer.status == 1 ? timer.remaining : 0;
    timer = {1, remainingSec, totalMin, false};
    int n = nMash();
    if (prev > remainingSec && currentPlan && (stage == n + 2 || stage == n + 3))
        for (auto &a : pendingAdds)
            if (a > 0 && 60.0f * a > remainingSec && 60.0f * a <= prev)
                a = 0;
    armBoilAdds();
}

void G30Controller::cancelDelayedStart()
{
    // Früher überstimmte ein geplanter Heizstart ein späteres "Heizung aus": nach Ablauf der
    // Verzögerung heizte der Kessel trotzdem.
    if (delayedHeatMode)
    {
        delayedHeatMode = false;
        cancelTimer();
    }
}

void G30Controller::cancelTimer()
{
    timer = Timer();
    manualTimerAlarmed = false;
}

// ------------------------------------------------------------------ Ablauf
bool G30Controller::loadRecipe(const std::vector<std::string> &lines)
{
    auto p = parseRecipe(lines);
    if (!p)
        return false;
    reset();
    currentPlan = p;
    autoModeOn = true;
    setPoint = p->strikeTempMode ? p->strikeTemperature : (p->mashTemps.empty() ? 0 : p->mashTemps[0]);
    pendingAdds = p->boilAdditionTimes;
    if (p->delayedSession && p->delayMins > 0)
    {
        delayedHeatMode = true;
        setTimerMinutes(p->delayMins);
    }
    else
    {
        setInteraction(1);
        if (p->skipStart)
            interactionComplete(); // ANNAHME: skip_start überspringt "Wasser einfüllen"
    }
    return true;
}

void G30Controller::nextStage()
{
    int n = nMash();
    stage++;
    if (stage > 0 && stage <= n)
    {
        bool strike = stage == 1 && currentPlan->strikeTempMode;
        setPoint = strike ? currentPlan->strikeTemperature : mashTempAt(stage);
        startRamp();
    }
    else if (stage == n + 1)
    {
        setInteraction(3);
    }
    else if (stage == n + 2)
    {
        setPoint = boilTemp;
        boilReachedSent = false;
        startRamp();
    }
    else if (stage == n + 3)
    {
        heat = false;
        cancelTimer();
        setInteraction(6);
    }
    else if (stage == n + 4)
    {
        heat = false;
        setInteraction(7);
    }
}

void G30Controller::startRamp()
{
    stageRamp = true;
    heat = true;
    checkRamp();
}

void G30Controller::checkRamp()
{
    if (!stageRamp || !autoModeOn || !currentPlan || !std::isfinite(currentTemp))
        return;
    int n = nMash();
    bool boilStage = stage == n + 2;
    float threshold = boilStage ? std::min(setPoint, boilTemp) - boilReachedMarginC : setPoint - rampMarginC;
    if (currentTemp < threshold)
        return;
    stageRamp = false;
    if (stage == 1)
    {
        if (currentPlan->strikeTempMode && !currentPlan->mashTemps.empty())
            setPoint = currentPlan->mashTemps[0];
        setInteraction(2); // Malz einmaischen
    }
    else if (stage > 1 && stage <= n)
    {
        setTimerMinutes(mashTimeAt(stage)); // ANNAHME: Folgerasten starten automatisch
    }
    else if (boilStage)
    {
        if (!boilReachedSent)
        {
            boilReachedSent = true;
            emitOneOff(oneOffLine('E'));
            alarm(Alarm::BoilReached);
        }
        setInteraction(5);
    }
}

void G30Controller::startSparge()
{
    setInteraction(4);
    pump = false;
    setPoint = boilTemp - 2;
}

void G30Controller::endTimedStage()
{
    if (stage == nMash() + 2 && currentPlan && currentPlan->hopStandTime != 0)
    {
        heat = false;
        timer = {1, 0, 0, false}; // wartet auf SET
        alarm(Alarm::TimerEnded);
    }
    else
    {
        cancelTimer();
        nextStage();
    }
}

void G30Controller::interactionComplete()
{
    int code = interactionCode;
    interactionMode = false;
    interactionCode = 0;
    switch (code)
    {
    case 1:
    case 4:
        nextStage();
        break;
    case 2:
        pump = true;
        setTimerMinutes(mashTimeAt(std::max(1, stage)));
        break;
    case 5:
        setTimerMinutes(currentPlan ? currentPlan->boilTime : 0);
        break;
    case 6:
        heat = false;
        pendingAdds.clear();
        if (currentPlan && currentPlan->hopStandTime != 0)
            setTimerMinutes(currentPlan->hopStandTime);
        else
            endSession();
        break;
    case 7:
        heat = false;
        endSession();
        break;
    default:
        break;
    }
}

void G30Controller::pressSet()
{
    if (delayedHeatMode)
    {
        delayedHeatMode = false;
        cancelTimer();
        if (autoModeOn)
        {
            interactionCode = interactionCode ? interactionCode : 1;
            interactionMode = true;
            interactionComplete();
        }
        else
        {
            heat = true;
        }
    }
    else if (interactionMode)
    {
        if (interactionCode == 3)
            startSparge();
        else
            interactionComplete();
    }
    else if (timer.paused)
    {
        timer.paused = false;
    }
    else if (timer.status == 1 && timer.remaining <= 0)
    {
        cancelTimer();
        if (autoModeOn && stage >= nMash() + 2)
            nextStage();
    }
}

void G30Controller::pressSetOnUnit()
{
    int code = interactionCode;
    heatLocked = false; // SET am Gerät ist ein ausdrücklicher Befehl
    pressSet();
    emitOneOff(oneOffLine('I', std::to_string(code)));
}

// ------------------------------------------------------------------ Alarme
void G30Controller::armBoilAdds()
{
    int n = nMash();
    if (currentPlan && (stage == n + 2 || stage == n + 3))
        checkBoilAdds();
}

void G30Controller::checkBoilAdds()
{
    int n = nMash();
    if (!autoModeOn || !currentPlan || (stage != n + 2 && stage != n + 3))
        return;
    int m = (int)std::ceil(std::max(0.0f, timer.remaining) / 60.0f);
    if (m <= 0)
        return;
    for (auto &a : pendingAdds)
        if (a == m)
        {
            a = 0;
            emitOneOff(oneOffLine('A'));
            alarm(Alarm::BoilAddition);
        }
}

void G30Controller::consumePassedAdds(int newM, int oldM)
{
    int n = nMash();
    if (!currentPlan || (stage != n + 2 && stage != n + 3))
        return;
    for (auto &a : pendingAdds)
        if (a > newM && a < oldM)
            a = 0;
    if (newM <= 0)
        for (auto &a : pendingAdds)
            if (a > 0 && a < oldM)
                a = 0;
}

void G30Controller::checkSpargeAlert()
{
    if (!autoModeOn || !currentPlan || spargeAlerted || !currentPlan->spargeAlert)
        return;
    int n = nMash();
    if (n <= 1 || stage != n - 1 || timer.status != 1 || timer.remaining <= 0)
        return;
    if (std::ceil(timer.remaining / 60.0f) > 20)
        return;
    spargeAlerted = true;
    spargeAlertDisplayed = true;
    emitOneOff(oneOffLine('B'));
    alarm(Alarm::SpargeWater);
}

// ------------------------------------------------------------------ Zeit
void G30Controller::tick(float dt, float tempC)
{
    tickInner(dt, tempC);
    if (heatLocked)
        heat = false; // Timerablauf/Rampenende heizt nach K0 nicht von selbst wieder
}

void G30Controller::tickInner(float dt, float tempC)
{
    currentTemp = tempC;
    if (receivingRecipe)
        recipeTotalS += std::max(0.0f, dt);
    if (receivingRecipe && ((recipeIdleS += std::max(0.0f, dt)) > 3.0f || recipeTotalS > 20.0f))
    {
        abortUpload(); // App hat den Upload abgebrochen; nachkommende Zeilen verwerfen
    }
    else if (discardingRecipe)
    {
        discardIdleS += std::max(0.0f, dt);
        discardTotalS += std::max(0.0f, dt);
        if (discardIdleS > 2.0f || discardTotalS > 25.0f)
            discardingRecipe = false;
    }
    checkRamp();
    if (dt <= 0 || timer.status != 1 || timer.paused || timer.remaining <= 0)
        return;
    // Ohne gültigen Messwert heizt die Hardware nicht (Fühlerausfall): eine Rast darf dann nicht
    // ablaufen, sonst wäre sie nach dem Wiederkehren des Fühlers zu kurz. Die Brew Engine hält
    // ihren eigenen Plan genauso an.
    if (!std::isfinite(tempC) && (heat || autoModeOn))
        return;
    int oldM = (int)std::ceil(timer.remaining / 60.0f);
    timer.remaining = std::max(0.0f, timer.remaining - dt);
    int newM = (int)std::ceil(timer.remaining / 60.0f);
    if (newM != oldM)
    {
        consumePassedAdds(newM, oldM);
        checkBoilAdds();
        checkSpargeAlert();
    }
    if (timer.remaining <= 0)
    {
        timer.remaining = 0;
        if (delayedHeatMode)
        {
            delayedHeatMode = false;
            cancelTimer();
            if (autoModeOn)
            {
                interactionCode = 1;
                interactionMode = true;
                interactionComplete();
            }
            else
            {
                heat = true;
            }
        }
        else if (autoModeOn)
        {
            endTimedStage();
        }
        else if (!manualTimerAlarmed)
        {
            manualTimerAlarmed = true; // manueller Timer: bleibt bei 0 stehen bis SET
            alarm(Alarm::TimerEnded);
        }
    }
}

// ------------------------------------------------------------------ Befehle
int G30Controller::recipeExpectedLines() const
{
    if (recipeLines.size() < 4)
        return -1;
    auto d = fields(recipeLines[1]);
    bool delayed = toInt(field(d, 3)) != 0;
    auto h = fields(recipeLines[3]);
    int nAdds = std::clamp(toInt(field(h, 1)), 0, 10);
    bool strike = toInt(field(h, 3)) != 0;
    return 4 + nAdds + (strike ? 1 : 0) + recipeMashSteps + (delayed ? 1 : 0);
}

void G30Controller::write(const std::string &raw)
{
    // Padding entfernen (rechts Leerzeichen/NUL)
    std::string cmd = raw;
    while (!cmd.empty() && (cmd.back() == ' ' || cmd.back() == '\0' || cmd.back() == '\r' || cmd.back() == '\n'))
        cmd.pop_back();

    if (discardingRecipe)
    {
        discardIdleS = 0;
        if (!cmd.empty() && cmd[0] == 'R' && wellFormedCommand(cmd) && fields(cmd.substr(1)).size() >= 4)
        {
            discardingRecipe = false; // neuer Upload (App wiederholt ihn)
            command(cmd);
        }
        else if (isShutoffCommand(cmd, heat, pump))
            command(cmd);
        return;
    }
    if (receivingRecipe)
    {
        // "Heizung aus" (K0) und "Session beenden" (Q1) dürfen nicht als Rezeptzeile verschluckt
        // werden, auch nicht an der Stelle der Namenszeile (ein Rezeptname "K0"/"Q1" bricht den
        // Upload dann ab - sicher). Danach werden die restlichen Zeilen verworfen.
        if (isSafetyCommand(cmd))
        {
            abortUpload();
            command(cmd);
            return;
        }
        recipeIdleS = 0;
        recipeLines.push_back(cmd);
        int exp = recipeExpectedLines();
        if (exp >= 0 && (int)recipeLines.size() >= exp)
        {
            receivingRecipe = false;
            loadRecipe(recipeLines);
            recipeLines.clear();
        }
        return;
    }
    if (wellFormedCommand(cmd))
        command(cmd);
}

void G30Controller::command(const std::string &cmd)
{
    commandInner(cmd);
    if (heatLocked)
        heat = false;
}

void G30Controller::commandInner(const std::string &cmd)
{
    char c = cmd[0];
    // ausdrückliche Befehle heben die Heizsperre nach K0/H auf
    if (c == 'N' || c == 'c' || c == 'T' || c == 'I' || c == 'R' || (c == 'K' && toInt(cmd.substr(1)) == 1) || (c == 'H' && !heat))
        heatLocked = false;
    std::string rest = cmd.substr(1);
    auto f = fields(rest);

    switch (c)
    {
    case 'R':
        receivingRecipe = true;
        recipeIdleS = 0;
        recipeTotalS = 0; // Höchstdauer des ganzen Uploads (sonst hielte jede Zeile ihn offen)
        recipeLines = {cmd};
        recipeMashSteps = std::clamp(toInt(field(fields(rest), 1)), 0, 99);
        break;
    case 'T':
    case 'I':
        pressSet();
        break;
    case 'F':
        endSession();
        break;
    case 'G':
        if (timer.status == 1 && timer.remaining > 0)
            timer.paused = !timer.paused;
        break;
    case 'C':
        cancelDelayedStart(); // früher blieb der verzögerte Start scharf und ein späterer Timer heizte
        cancelTimer();
        break;
    case 'S':
    {
        int m = std::clamp(toInt(field(f, 0)), 1, 9999);
        setTimerJump(m, 60.0f * m);
        manualTimerAlarmed = false;
        break;
    }
    case 'W':
    {
        int m = std::clamp(toInt(field(f, 0)), 1, 9999);
        int s = std::clamp(toInt(field(f, 1)), 0, 59); // früher unbegrenzt: Ganzzahlüberlauf
        setTimerJump(m, (float)std::max(1, 60 * (m - 1) + s));
        manualTimerAlarmed = false;
        break;
    }
    case 'H':
        heat = !heat;
        if (!heat)
        {
            cancelDelayedStart();
            stageRamp = false;
            heatLocked = autoModeOn;
        }
        break;
    case 'K':
        heat = toInt(rest) == 1;
        if (!heat)
        {
            cancelDelayedStart(); // "Heizung aus" gilt auch für einen geplanten Heizstart
            stageRamp = false;
            heatLocked = autoModeOn; // Rezept-Session: nächster Stufenwechsel heizt nicht von selbst
        }
        break;
    case 'P':
        pump = !pump;
        break;
    case 'L':
        pump = toInt(rest) == 1;
        break;
    case 'f':
        manualPowerMode = toInt(rest) == 1;
        break;
    case 'E':
        boilTemp = std::clamp(toNum(field(f, 0), 100.0f), 80.0f, 105.0f);
        break;
    case 'M':
        emitOneOff(oneOffLine('C', formatTemp(boilTemp)));
        break;
    case 'J':
    {
        int v = toInt(field(f, 0));
        if (v > 0 && v <= 999 && currentPlan)
            currentPlan->boilTime = v;
        break;
    }
    case '$':
        setPoint = std::clamp(toNum(field(f, 0), setPoint), 0.0f, kMaxRecipeTempC);
        break;
    case 'U':
    case 'D':
    {
        int dir = c == 'U' ? 1 : -1;
        if (manualPowerMode) // ANNAHME: im Leistungsmodus ändern +/- die Leistung
            manualPowerPct = (uint8_t)std::clamp((int)manualPowerPct + 10 * dir, 0, 100);
        else
            setPoint = std::clamp(setPoint + dir, 0.0f, kMaxRecipeTempC);
        break;
    }
    case 'A':
        break; // Kochzugabe-Alarm quittiert
    case 'V':
        if (currentPlan)
            currentPlan->spargeAlert = false;
        spargeAlertDisplayed = false;
        break;
    case '!':
        recipeInterrupted = false;
        break;
    case 'a':
    {
        int i = toInt(field(f, 0)) - 1;
        if (currentPlan && i >= 0 && i < nMash())
        {
            currentPlan->mashTimes[i] = std::clamp(toInt(field(f, 1), currentPlan->mashTimes[i]), 0, 999);
            currentPlan->mashTemps[i] = std::clamp(toNum(field(f, 2), currentPlan->mashTemps[i]), 0.0f, kMaxRecipeTempC);
            if (stage == i + 1 && !stageRamp)
                setPoint = currentPlan->mashTemps[i];
        }
        break;
    }
    case 'N':
        skipToStage(toInt(field(f, 0)), toInt(field(f, 1)) == 1, toInt(field(f, 2)), toInt(field(f, 3)),
                    toInt(field(f, 4)) == 1);
        break;
    case 'c':
        skipToInteraction(toInt(field(f, 0)));
        break;
    case 'Q':
        if (toInt(rest) == 1)
            endSession();
        break;
    case 'B':
    {
        // Verzögerter Heizstart (manuell): B{min},{sek},
        int m = std::clamp(toInt(field(f, 0), 1), 0, kMaxDelayMinutes); // früher unbegrenzt: Überlauf -> sofort heizen
        int s = std::clamp(toInt(field(f, 1)), 0, 59);
        float secs = s > 0 ? (float)std::max(1, 60 * std::max(0, m - 1) + s) : 60.0f * std::max(1, m);
        delayedHeatMode = true;
        heat = false;
        setTimerJump(std::max(1, m), secs);
        break;
    }
    case 'Z':
        endSession();
        boilTemp = 100.0f;
        break;
    case 'd':
        spargeCounterMode = toInt(rest) == 1;
        break;
    case 'e':
        boilControlMode = toInt(rest) == 1;
        break;
    case 'h':
        spargeAlertMode = toInt(rest) == 1;
        break;
    default:
        break; // X, g und Unbekanntes: keine Antwort (App wertet keine aus)
    }
}

void G30Controller::skipToStage(int st, bool canEdit, int mins, int secs, bool skipRamp)
{
    if (!currentPlan)
        return;
    int n = nMash();
    if (st < 0 || st > n + 3)
        return; // unbekannte Stufe: früher blieb der Auto-Modus mit altem Heizzustand stehen
    mins = std::clamp(mins, 0, 999);
    secs = std::clamp(secs, 0, 59);
    cancelTimer();
    autoModeOn = true;
    stage = st;
    interactionCode = 0;
    interactionMode = false;
    delayedHeatMode = stageRamp = pump = false;
    currentPlan->strikeTempMode = false;
    int s = stage;
    if (canEdit)
    {
        if (s > 0 && s <= n)
            currentPlan->mashTimes[s - 1] = mins;
        else if (s == n + 2)
            currentPlan->boilTime = mins;
        else if (s == n + 3)
            currentPlan->hopStandTime = mins;
    }
    if (s == 0)
    {
        heat = false; // vor dem Einmaischen (Wasser einfüllen): Kessel evtl. leer
        setPoint = mashTempAt(1);
    }
    else if (s > 0 && s <= n)
    {
        setPoint = mashTempAt(s);
        if (s != 1)
            pump = true;
        if (skipRamp)
        {
            pump = heat = true;
            setTimerMinutes(mashTimeAt(s));
            if (secs > 0)
                timer.remaining = (float)std::max(1, 60 * (mashTimeAt(s) - 1) + secs);
        }
        else
        {
            startRamp();
        }
    }
    else if (s == n + 1)
    {
        heat = true;
        startSparge();
    }
    else if (s == n + 2)
    {
        setPoint = boilTemp;
        heat = true;
        boilReachedSent = false;
        if (skipRamp)
            setTimerMinutes(currentPlan->boilTime);
        else
            startRamp();
    }
    else if (s == n + 3)
    {
        heat = false;
        if (skipRamp)
            setTimerMinutes(currentPlan->hopStandTime ? currentPlan->hopStandTime : currentPlan->boilTime);
        else if (currentPlan->hopStandTime != 0)
            setInteraction(6);
    }
}

void G30Controller::skipToInteraction(int code)
{
    if (!currentPlan)
        return;
    int n = nMash();
    float first = currentPlan->mashTemps.empty() ? 0 : currentPlan->mashTemps[0];
    if (code < 1 || code > 7)
        return;
    // Ein laufender Timer gehört zur alten Stufe: früher lief er weiter und startete nach seinem
    // Ablauf die nächste Stufe (z. B. Kochen), obwohl die Interaktion noch offen war.
    cancelTimer();
    stageRamp = false;
    delayedHeatMode = false;
    switch (code)
    {
    case 1:
        // Wasser einfüllen: Kessel kann leer sein (Ablassen/Neubefüllen) -> Heizung und Pumpe aus
        stage = 0;
        setPoint = first;
        heat = pump = false;
        break;
    case 2:
        stage = 1;
        setPoint = first;
        heat = true;
        break;
    case 3:
        stage = n + 1;
        setPoint = mashTempAt(n);
        heat = pump = true;
        break;
    case 4:
        stage = n + 1;
        heat = true;
        startSparge();
        return;
    case 5:
        stage = n + 2;
        setPoint = boilTemp;
        heat = true;
        break;
    case 6:
    case 7:
        stage = n + (code == 6 ? 3 : 4);
        heat = false;
        break;
    default:
        break;
    }
    setInteraction(code);
}

} // namespace gf
