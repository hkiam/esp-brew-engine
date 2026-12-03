// Host-Test der hardwarefreien Sicherheitsbausteine (safety.h, boil-control.h, brew-log.h).
//   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -I.. safety_test.cpp -o safety_test && ./safety_test
#include "safety.h"
#include "boil-control.h"
#include "brew-log.h"

#include <cmath>
#include <cstdio>

static int failures = 0, checks = 0;
#define CHECK(c)                                                         \
    do                                                                   \
    {                                                                    \
        checks++;                                                        \
        if (!(c))                                                        \
        {                                                                \
            failures++;                                                  \
            std::printf("  FEHLER %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                                \
    } while (0)

using namespace safety;

static void pins()
{
    std::puts("Pins: Standardbelegung ist gültig");
    {
        std::vector<PinUse> uses = {
            {"Heater 1", 32, PinKind::Power}, {"Heater 2", 33, PinKind::Power}, {"Stir", 25, PinKind::Power},
            {"Buzzer", 18, PinKind::Signal}, {"Stir button", 13, PinKind::Input}, {"Schedule button", 14, PinKind::Input},
            {"Next schedule button", 26, PinKind::Input}, {"1-Wire", 17, PinKind::Bus}, {"Display SCL", 22, PinKind::Bus},
            {"Display SDA", 21, PinKind::Bus}};
        auto r = checkPins(uses);
        CHECK(r.errors.empty());
        CHECK(r.warnings.empty());
    }
    std::puts("Pins: Heizer auf dem Summer-Pin");
    {
        std::vector<PinUse> uses = {{"Heater 1", 18, PinKind::Power}, {"Buzzer", 18, PinKind::Signal}, {"Stir", 0, PinKind::Power}};
        auto r = checkPins(uses);
        CHECK(r.errors.size() == 1);
        CHECK(roleAffected(uses, "Heater 1"));
        CHECK(roleAffected(uses, "Buzzer"));
        CHECK(!roleAffected(uses, "Stir")); // 0 = nicht belegt, keine Doppelbelegung
    }
    std::puts("Pins: Flash, UART0, reine Eingänge sind gesperrt");
    {
        CHECK(pinVerdict(6, PinKind::Power) == PinVerdict::Bad);
        CHECK(pinVerdict(11, PinKind::Signal) == PinVerdict::Bad);
        CHECK(pinVerdict(1, PinKind::Power) == PinVerdict::Bad);
        CHECK(pinVerdict(3, PinKind::Input) == PinVerdict::Bad);
        CHECK(pinVerdict(34, PinKind::Power) == PinVerdict::Bad);
        CHECK(pinVerdict(36, PinKind::Input) == PinVerdict::Bad);
        CHECK(pinVerdict(20, PinKind::Power) == PinVerdict::Bad); // existiert nicht
        CHECK(pinVerdict(40, PinKind::Power) == PinVerdict::Bad);
    }
    std::puts("Pins: Strapping-Pins nur Warnung (bestehende Aufbauten laufen weiter)");
    {
        CHECK(pinVerdict(5, PinKind::Power) == PinVerdict::Warn);
        CHECK(pinVerdict(15, PinKind::Power) == PinVerdict::Warn);
        CHECK(pinVerdict(2, PinKind::Signal) == PinVerdict::Warn);
        CHECK(pinVerdict(12, PinKind::Bus) == PinVerdict::Warn);
        CHECK(pinVerdict(4, PinKind::Bus) == PinVerdict::Ok);
        CHECK(pinVerdict(0, PinKind::Power) == PinVerdict::Ok); // nicht belegt
        auto r = checkPins({{"Heater 1", 5, PinKind::Power}});
        CHECK(r.errors.empty() && r.warnings.size() == 1);
    }
    std::puts("Pins: zwei Taster auf demselben Eingang");
    {
        auto r = checkPins({{"Stir button", 13, PinKind::Input}, {"Schedule button", 13, PinKind::Input}});
        CHECK(r.errors.size() == 1);
    }
}

static void sensorFilter()
{
    std::puts("Fühler: 85 °C Einschaltwert beim Kaltstart wird verworfen");
    {
        SensorFilter f;
        CHECK(!f.accept(85.0f));
        CHECK(f.accept(20.0f));
        CHECK(!f.accept(85.0f)); // Sprung von 20 auf 85
    }
    std::puts("Fühler: echte 85 °C beim Aufheizen werden angenommen");
    {
        SensorFilter f;
        CHECK(f.accept(84.0f));
        CHECK(f.accept(84.5f));
        CHECK(f.accept(85.0f));
        CHECK(f.accept(85.0f));
    }
    std::puts("Fühler: 0,0 °C (Null-Scratchpad) mitten im Maischen wird verworfen");
    {
        SensorFilter f;
        CHECK(f.accept(65.0f));
        CHECK(!f.accept(0.0f));
        CHECK(f.accept(65.1f));
    }
    std::puts("Fühler: echtes Eiswasser (0 °C) nach 1 °C wird angenommen");
    {
        SensorFilter f;
        CHECK(f.accept(1.0f));
        CHECK(f.accept(0.0f));
    }
    std::puts("Fühler: -127, NaN, außerhalb des Messbereichs");
    {
        SensorFilter f;
        CHECK(!f.accept(-127.0f));
        CHECK(!f.accept(NAN));
        CHECK(!f.accept(126.0f));
        CHECK(!f.accept(-56.0f));
    }
    std::puts("Fühler: großer Sprung nur nach Bestätigung");
    {
        SensorFilter f;
        CHECK(f.accept(20.0f));
        CHECK(!f.accept(60.0f)); // z. B. Fühler aus der Hand in den heißen Kessel
        CHECK(f.accept(60.3f));  // bestätigt
        CHECK(f.accept(60.5f));
        CHECK(!f.accept(10.0f));
        CHECK(!f.accept(30.0f)); // zweiter Ausreißer, anderer Wert: keine Bestätigung
        CHECK(f.accept(60.4f));
    }
}

static void compensation()
{
    std::puts("Kompensation: Grenzen und Anwendung in °C");
    CHECK(clampOffset(50.0f) == kMaxOffsetK);
    CHECK(clampOffset(-50.0f) == -kMaxOffsetK);
    CHECK(clampOffset(NAN) == 0.0f);
    CHECK(clampFactor(0.0f) == 1.0f); // alter Standard "keine Kompensation"
    CHECK(clampFactor(10.0f) == kMaxFactor);
    CHECK(clampFactor(0.1f) == kMinFactor);
    CHECK(std::fabs(compensate(65.0f, 0.5f, 1.0f) - 65.5f) < 1e-4f);
    CHECK(std::fabs(compensate(65.0f, 0.0f, 0.0f) - 65.0f) < 1e-4f);
    CHECK(offsetValid(9.9f) && !offsetValid(10.1f));
    CHECK(factorValid(0.0f) && factorValid(1.1f) && !factorValid(1.3f));
}

static void spread()
{
    std::puts("Abweichung der Steuerfühler: > 10 K länger als 2 min");
    SpreadMonitor m;
    int64_t s = 1000000;
    CHECK(!m.check(0, 12.0f));
    CHECK(!m.check(100 * s, 12.0f));
    CHECK(m.check(121 * s, 12.0f));
    m.reset();
    CHECK(!m.check(0, 12.0f));
    CHECK(!m.check(100 * s, 5.0f)); // kurzzeitig (Einfüllen) -> zurückgesetzt
    CHECK(!m.check(200 * s, 12.0f));
    CHECK(!m.check(300 * s, 12.0f));
    CHECK(m.check(330 * s, 12.0f));
    CHECK(!m.check(400 * s, NAN));
}

static void overTemperature()
{
    std::puts("Übertemperatur: Siedepunkt + 8 K, höchstens 110 °C");
    CHECK(overTemperatureLimitC(100.0f) == 108.0f);
    CHECK(overTemperatureLimitC(95.0f) == 103.0f);
    CHECK(overTemperatureLimitC(105.0f) == 110.0f);
    CHECK(overTemperatureLimitC(NAN) == 108.0f);
}

static void minSwitch()
{
    std::puts("Relais: Mindestschaltzeit 5 s auch bei Sollwertwechseln");
    const int64_t s = 1000000, minUs = 5 * s;
    CHECK(switchAllowed(false, true, 0, -1, minUs));          // nie geschaltet: sofort
    CHECK(!switchAllowed(true, true, 100 * s, 0, minUs));     // kein Wechsel
    CHECK(!switchAllowed(true, false, 3 * s, 0, minUs));      // erst 3 s an: bleibt an
    CHECK(switchAllowed(true, false, 5 * s, 0, minUs));       // 5 s an: aus erlaubt
    CHECK(!switchAllowed(false, true, 11 * s, 10 * s, minUs)); // 1 s nach Aus: nicht wieder ein
    CHECK(switchAllowed(false, true, 15 * s, 10 * s, minUs));
    CHECK(switchAllowed(false, true, 11 * s, 10 * s, 0));      // SSR (kurzes Fenster): keine Mindestzeit
}

static void boil()
{
    std::puts("Kochen: volle Leistung bis Siedepunkt - 1 K, dann verriegelt");
    BoilControl b;
    CHECK(BoilControl::isBoilTarget(100.0, 100.0));
    CHECK(!BoilControl::isBoilTarget(78.0, 100.0));
    CHECK(b.output(90.0, 100.0, 70) == 100);
    CHECK(b.output(98.9, 100.0, 70) == 100);
    CHECK(b.output(99.0, 100.0, 70) == 70);
    CHECK(b.output(98.0, 100.0, 70) == 70); // Hopfengabe: kurzer Einbruch
    CHECK(b.output(97.1, 100.0, 70) == 70);
    CHECK(b.output(96.9, 100.0, 70) == 100); // echte Abkühlung
    CHECK(b.output(98.5, 100.0, 70) == 100);
    CHECK(b.output(99.2, 100.0, 70) == 70);

    std::puts("Kochen: Kochzeit zählt ab Siedepunkt - 5 K, Reset außerhalb");
    BoilControl c;
    for (int i = 0; i < 600; i++)
        c.track(1.0, true, 90.0, 100.0);
    CHECK(c.secondsAtBoil() == 0);
    for (int i = 0; i < 600; i++)
        c.track(1.0, true, 99.5, 100.0);
    CHECK(c.secondsAtBoil() == 600);
    c.track(1.0, false, 99.5, 100.0);
    CHECK(c.secondsAtBoil() == 0);
}

static void logs()
{
    std::puts("Temperaturverlauf: Ringpuffer, aufsteigend, Stücke");
    {
        TempLog log(5);
        for (uint32_t t = 1; t <= 7; t++)
            log.add(t * 10, 60.0f + t * 0.15f);
        CHECK(log.size() == 5);
        CHECK(log.at(0).time == 30);
        CHECK(log.last()->time == 70);
        CHECK(log.at(0).tenths == 605); // 60,45 -> 0,1-Auflösung
        std::vector<uint32_t> got;
        bool complete = log.forEachAfter(-1, 3, [&](const TempLog::Point &p) { got.push_back(p.time); });
        CHECK(!complete && got.size() == 3 && got[0] == 30 && got[2] == 50);
        got.clear();
        complete = log.forEachAfter(50, 3, [&](const TempLog::Point &p) { got.push_back(p.time); });
        CHECK(complete && got.size() == 2 && got[0] == 60);
        got.clear();
        complete = log.forEachAfter(70, 3, [&](const TempLog::Point &p) { got.push_back(p.time); });
        CHECK(complete && got.empty());
        log.shift(1000);
        CHECK(log.at(0).time == 1030);
        log.add(2000, NAN); // ungültige Werte werden ignoriert
        CHECK(log.size() == 5);
        log.clear();
        CHECK(log.empty() && log.last() == nullptr);
    }
    std::puts("Hinweise: Nummern, Quittung, Wiederholung nur mit Summer");
    {
        NotifyLog n(3);
        CHECK(n.oldestOpen() == nullptr);
        uint32_t a = n.push("notification", "Hopfen 1", "", 100);
        uint32_t b = n.push("notification", "Stumm", "", 110, false);
        CHECK(a == 1 && b == 2);
        CHECK(n.oldestOpen(true)->seq == 1);
        n.ack(1);
        CHECK(n.acked() == 1);
        CHECK(n.oldestOpen() && n.oldestOpen()->seq == 2);
        CHECK(n.oldestOpen(true) == nullptr); // Stumm wiederholt nicht
        n.push("fault", "OVERTEMP", "", 120);
        n.push("finished", "Plan", "", 130); // verdrängt Nr. 1
        CHECK(n.all().size() == 3 && n.all().front().seq == 2);
        n.ack(99); // größer als vorhanden -> bis zur letzten
        CHECK(n.acked() == 4 && n.oldestOpen() == nullptr);
    }
    std::puts("Hinweise: Wiederholung für den neuesten offenen (ein alter blockiert nicht)");
    {
        NotifyLog n(10);
        n.push("notification", "Hopfen alt", "", 100);
        CHECK(n.newestOpen(true, 0)->seq == 1);
        CHECK(n.newestOpen(true, 2000) == nullptr); // älter als die Grenze
        n.push("confirm", "Rastende", "", 2500);
        n.push("notification", "Stumm", "", 2600, false);
        CHECK(n.newestOpen(true, 2000)->seq == 2);   // Stumm zählt nicht, alter Hinweis blockiert nicht
        CHECK(n.newestOpen(false, 2000)->seq == 3);
        n.ackOne(2);
        CHECK(n.newestOpen(true, 2000) == nullptr);
        CHECK(n.oldestOpen(true)->seq == 1);         // ackOne quittiert nur den einen
    }
    std::puts("Ereignisse: begrenzte Länge");
    {
        EventLog e(2);
        e.add(1, "start", "a");
        e.add(2, "step", std::string(500, 'x'));
        e.add(3, "stop", "c");
        CHECK(e.all().size() == 2 && e.all().front().type == "step" && e.all().front().text.size() == 120);
    }
}

int main()
{
    pins();
    sensorFilter();
    compensation();
    spread();
    overTemperature();
    minSwitch();
    boil();
    logs();
    std::printf("%d/%d Prüfungen bestanden\n", checks - failures, checks);
    return failures ? 1 : 0;
}
