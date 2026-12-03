// Ablauftests für den G30-Kern (Host). Ergänzen den Cross-Check gegen den Original-App-Code
// um komplette Brautage und Randfälle.
// Bauen/Ausführen:
//   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. gf_test.cpp ../gf_g30.cpp -o gf_test && ./gf_test
#include "gf_g30.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace
{
int failures = 0;
int checks = 0;

#define CHECK(cond)                                                          \
    do                                                                       \
    {                                                                        \
        checks++;                                                            \
        if (!(cond))                                                         \
        {                                                                    \
            failures++;                                                      \
            std::printf("  FEHLER %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

// Kessel mit einfachem Wärmemodell (wie gf_host / Python-Simulator), Zeit in 1-s-Schritten
struct Rig
{
    std::vector<std::string> oneOffs;
    std::vector<gf::Alarm> alarms;
    gf::G30Controller ctl{[this](const std::string &l) { oneOffs.push_back(l); },
                          [this](gf::Alarm a) { alarms.push_back(a); }};
    float temp = 18.0f;

    void send(const std::string &cmd)
    {
        std::string padded = cmd;
        padded.resize(std::max(padded.size(), gf::kCommandLen), ' ');
        ctl.write(padded);
    }

    void recipe(const std::vector<std::string> &lines)
    {
        for (auto &l : lines)
            send(l);
    }

    void run(int seconds)
    {
        for (int i = 0; i < seconds; i++)
        {
            auto o = ctl.outputs();
            float target = std::min(o.setPointC, ctl.boilTempC());
            if (o.heat && temp < target)
                temp = std::min(target, temp + 1.5f / 60.0f);
            else if (temp > (o.heat ? target : 18.0f))
                temp = std::max(o.heat ? target : 18.0f, temp - 0.15f / 60.0f);
            ctl.tick(1.0f, temp);
        }
    }

    // läuft, bis die Bedingung erfüllt ist (max. Sekunden)
    template <typename F>
    bool runUntil(F cond, int maxSeconds)
    {
        for (int i = 0; i < maxSeconds; i++)
        {
            if (cond())
                return true;
            run(1);
        }
        return cond();
    }

    bool hasOneOff(char c) const
    {
        return std::any_of(oneOffs.begin(), oneOffs.end(), [c](const std::string &l) { return !l.empty() && l[0] == c; });
    }
    bool hasAlarm(gf::Alarm a) const { return std::find(alarms.begin(), alarms.end(), a) != alarms.end(); }
};

// 2 Rasten (65 °C/60 min, 72 °C/10 min), 60 min Kochen, eine Zugabe bei 15 min, kein Hopfenstopf
const std::vector<std::string> kRecipe = {
    "R60,2,18.5,12,", "0,0,0,0,0,", "TESTBIER", "0,1,0,0,", "15,", "65:60,", "72:10,",
};

void fullBrewDay()
{
    std::puts("Kompletter Brautag");
    Rig r;
    r.recipe(kRecipe);
    auto a = r.ctl.activity();
    CHECK(r.ctl.autoMode());
    CHECK(a.stageNumber == 0);
    CHECK(a.interactionMode && a.interactionCode == 1); // Wasser einfüllen
    CHECK(!r.ctl.outputs().heat);
    CHECK(r.ctl.outputs().sessionActive);

    r.send("T"); // SET
    a = r.ctl.activity();
    CHECK(a.stageNumber == 1);
    CHECK(r.ctl.outputs().heat);
    CHECK(r.ctl.outputs().setPointC == 65.0f);
    CHECK(!r.ctl.outputs().boil);

    CHECK(r.runUntil([&] { return r.ctl.activity().interactionCode == 2; }, 3 * 3600)); // Malz einmaischen
    CHECK(r.hasAlarm(gf::Alarm::Interaction));
    r.send("T");
    CHECK(r.ctl.outputs().pump);
    CHECK(r.ctl.activity().timerActive);

    r.run(60 * 60 + 2); // erste Rast
    a = r.ctl.activity();
    CHECK(a.stageNumber == 2);
    CHECK(r.ctl.outputs().setPointC == 72.0f);

    // zweite Rast startet nach Erreichen der Temperatur automatisch
    CHECK(r.runUntil([&] { return r.ctl.activity().timerActive; }, 3600));
    r.run(10 * 60 + 2);
    a = r.ctl.activity();
    CHECK(a.stageNumber == 3); // Läutern
    CHECK(a.interactionCode == 3);

    r.send("T"); // Malzrohr heben -> Nachguss
    CHECK(r.ctl.activity().interactionCode == 4);
    CHECK(!r.ctl.outputs().pump);
    r.send("T"); // Nachguss fertig -> Kochen
    a = r.ctl.activity();
    CHECK(a.stageNumber == 4);
    CHECK(r.ctl.outputs().boil);

    CHECK(r.runUntil([&] { return r.ctl.activity().interactionCode == 5; }, 3 * 3600));
    CHECK(r.hasOneOff('E'));
    CHECK(r.hasAlarm(gf::Alarm::BoilReached));
    r.send("T"); // Kochtimer starten
    CHECK(r.ctl.activity().timerActive);
    r.run(46 * 60); // 60 -> 14 min Rest: Zugabe bei 15 min fällig
    CHECK(r.hasOneOff('A'));
    CHECK(r.hasAlarm(gf::Alarm::BoilAddition));
    r.run(15 * 60);
    a = r.ctl.activity();
    CHECK(a.stageNumber == 5); // Hopfenstopf/Kühlen
    CHECK(a.interactionCode == 6);
    CHECK(!r.ctl.outputs().heat);

    r.send("T");
    CHECK(!r.ctl.autoMode()); // ohne Hopfenstopf direkt Ende
    CHECK(!r.ctl.outputs().sessionActive);
    CHECK(!r.ctl.outputs().heat);
}

void delayedStart()
{
    std::puts("Verzögerter Start");
    Rig r;
    r.recipe({"R60,1,18.5,12,", "0,0,0,1,0,", "DELAY", "0,0,0,0,", "65:60,", "2,0,"});
    auto a = r.ctl.activity();
    CHECK(r.ctl.autoMode());
    CHECK(a.delayedHeatMode);
    CHECK(a.timerActive);
    CHECK(!r.ctl.outputs().heat); // während der Wartezeit niemals heizen
    r.run(60);
    CHECK(!r.ctl.outputs().heat);
    r.run(62);
    a = r.ctl.activity();
    CHECK(!a.delayedHeatMode);
    CHECK(a.stageNumber == 1);
    CHECK(r.ctl.outputs().heat);
    CHECK(r.ctl.outputs().setPointC == 65.0f);
}

void skipStart()
{
    std::puts("Skip-Start");
    Rig r;
    r.recipe({"R60,1,18.5,12,", "0,0,0,0,1,", "SKIP", "0,0,0,0,", "65:60,"});
    auto a = r.ctl.activity();
    CHECK(a.stageNumber == 1);
    CHECK(!a.interactionMode);
    CHECK(r.ctl.outputs().heat);
}

void recipeTimeout()
{
    std::puts("Abgebrochener Rezept-Upload");
    Rig r;
    r.send("R60,2,18.5,12,");
    r.send("0,0,0,0,0,");
    r.run(4); // App bricht ab
    CHECK(!r.ctl.autoMode());
    r.send("L1"); // muss wieder als Befehl gelten, nicht als Rezeptzeile
    CHECK(r.ctl.outputs().pump);
    r.recipe(kRecipe); // neuer Upload funktioniert
    CHECK(r.ctl.autoMode());
    CHECK(r.ctl.activity().interactionCode == 1);
}

void manualMode()
{
    std::puts("Manueller Modus");
    Rig r;
    r.send("$55");
    r.send("K1");
    CHECK(r.ctl.outputs().heat);
    CHECK(r.ctl.outputs().setPointC == 55.0f);
    CHECK(!r.ctl.outputs().sessionActive);

    r.send("S1"); // 1-min-Timer
    r.run(61);
    CHECK(r.hasAlarm(gf::Alarm::TimerEnded));
    size_t n = r.alarms.size();
    r.run(30);
    CHECK(r.alarms.size() == n); // Alarm nur einmal

    r.send("f1"); // Leistungsmodus
    CHECK(r.ctl.outputs().manualPowerMode);
    r.send("D");
    r.send("D");
    CHECK(r.ctl.outputs().manualPowerPercent == 80);
    CHECK(r.ctl.outputs().setPointC == 55.0f);

    r.send("$500"); // Begrenzung
    CHECK(r.ctl.outputs().setPointC == 120.0f);
    r.send("E70");
    CHECK(r.ctl.boilTempC() == 80.0f);
    r.send("K0");
    CHECK(!r.ctl.outputs().heat);
}

void sensorFault()
{
    std::puts("Ungültige Temperatur");
    Rig r;
    r.recipe(kRecipe);
    r.send("T");
    // NaN darf keine Rampe abschließen und nicht abstürzen
    for (int i = 0; i < 120; i++)
        r.ctl.tick(1.0f, std::numeric_limits<float>::quiet_NaN());
    CHECK(r.ctl.activity().stageNumber == 1);
    CHECK(r.ctl.activity().interactionCode == 0);
    for (auto &l : r.ctl.statusLines())
        CHECK(l.size() == gf::kLineLen);
}

void timerHoldsWithoutSensor()
{
    std::puts("Rasttimer steht ohne gültigen Messwert");
    Rig r;
    r.recipe(kRecipe);
    r.send("T");
    CHECK(r.runUntil([&] { return r.ctl.activity().interactionCode == 2; }, 3 * 3600));
    r.send("T"); // Malz eingemaischt, erste Rast läuft
    CHECK(r.ctl.activity().timerActive);
    r.run(120);
    int before = r.ctl.activity().timeLeftSeconds + 60 * r.ctl.activity().timeLeftMinutes;
    for (int i = 0; i < 600; i++)
        r.ctl.tick(1.0f, std::numeric_limits<float>::quiet_NaN());
    int after = r.ctl.activity().timeLeftSeconds + 60 * r.ctl.activity().timeLeftMinutes;
    CHECK(before == after);
    r.run(60);
    int later = r.ctl.activity().timeLeftSeconds + 60 * r.ctl.activity().timeLeftMinutes;
    CHECK(later < after); // mit gültigem Wert läuft er weiter
}

void garbage()
{
    std::puts("Fehlerhafte Eingaben");
    Rig r;
    for (const char *cmd : {"", "a", "a999,1,1", "N99,1,0,0,0", "c42", "W", "S-5", "B", "J-1", "$abc", "R", "R,,,", "x"})
    {
        r.send(cmd);
        r.run(5);
    }
    for (auto &l : r.ctl.statusLines())
        CHECK(l.size() == gf::kLineLen);
}
void localStop()
{
    std::puts("Lokaler Stop (Web/Taster/Schutz)");
    Rig r;
    r.recipe(kRecipe);
    r.send("T");
    CHECK(r.ctl.outputs().heat);
    r.ctl.forceHeatOff();
    CHECK(!r.ctl.outputs().heat);
    CHECK(r.ctl.outputs().sessionActive); // Session bleibt, App sieht Heizung aus
    r.run(600);
    CHECK(!r.ctl.outputs().heat); // keine Rampe schaltet von selbst wieder ein
    r.send("K1");                 // erst die App schaltet bewusst wieder ein
    CHECK(r.ctl.outputs().heat);
}

void outOfRange()
{
    std::puts("Stufen außerhalb des Rezepts");
    Rig r;
    r.recipe({"R60,1,18.5,12,", "0,0,0,0,0,", "OOR", "0,0,0,0,", "65:60,"});
    // Sprung hinter die letzte Rast und danach "Malz einmaischen" bestätigen: früher Arrayzugriff außerhalb
    for (const char *cmd : {"N5,0,0,0,0", "c2", "T", "N0,1,5,0,1", "c3", "T", "a5,10,70"})
    {
        r.send(cmd);
        r.run(2);
    }
    for (auto &l : r.ctl.statusLines())
        CHECK(l.size() == gf::kLineLen);
}
} // namespace

int main()
{
    fullBrewDay();
    delayedStart();
    skipStart();
    recipeTimeout();
    manualMode();
    sensorFault();
    timerHoldsWithoutSensor();
    garbage();
    localStop();
    outOfRange();
    std::printf("%d/%d Prüfungen bestanden\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}
