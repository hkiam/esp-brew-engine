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

static void idleHeat()
{
    std::puts("Leerlauf: stetiger Anstieg = Heizung klebt/Polarität falsch, Einfüllen nicht");
    const int64_t s = 1000000;
    {
        IdleHeatMonitor m; // 3 kW in 20 l: ~2 K/min
        bool fault = false;
        float t = 20.0f;
        int i = 0;
        for (; i <= 700 && !fault; i++, t += 2.0f / 60.0f)
            fault = m.check(i * s, t, 108.0f);
        CHECK(fault && i <= 620);
    }
    {
        IdleHeatMonitor m; // 1 kW in 30 l mit Wärmeverlust: ~0,45 K/min, leicht abflachend
        bool fault = false;
        float t = 25.0f;
        for (int i = 0; i <= 900 && !fault; i++, t += (0.45f - (t - 25.0f) * 0.004f) / 60.0f)
            fault = m.check(i * s, t + ((i % 5) - 2) * 0.03f, 108.0f);
        CHECK(fault);
    }
    for (float tau : {30.0f, 45.0f, 60.0f, 90.0f, 150.0f})
    {
        IdleHeatMonitor m; // Sprung 20 -> 65 °C mit trägem Fühler (Tauchhülse, Bodenfühler)
        bool fault = false;
        for (int i = 0; i <= 2400; i++)
        {
            float t = i < 60 ? 20.0f : 65.0f - 45.0f * std::exp(-(i - 60) / tau);
            fault = fault || m.check(i * s, t, 108.0f);
        }
        CHECK(!fault);
    }
    {
        IdleHeatMonitor m; // 15 l mit 70 °C langsam (6 min) in 5 l mit 40 °C, Fühler tau 60 s
        bool fault = false;
        float meas = 40.0f;
        for (int i = 0; i <= 2400; i++)
        {
            float added = std::min(15.0f, i * 15.0f / 360.0f);
            float mix = (5.0f * 40.0f + added * 70.0f) / (5.0f + added);
            meas += (mix - meas) / 60.0f;
            fault = fault || m.check(i * s, meas, 108.0f);
        }
        CHECK(!fault);
    }
    {
        IdleHeatMonitor m; // Läutern: 20 min warme Würze (76 °C) in den Kessel, Fühler tau 60 s
        bool fault = false;
        float meas = 60.0f, vol = 2.0f, temp = 60.0f;
        for (int i = 0; i <= 2400; i++)
        {
            if (i < 1200)
            {
                float add = 25.0f / 1200.0f;
                temp = (temp * vol + 76.0f * add) / (vol + add);
                vol += add;
            }
            meas += (temp - meas) / 60.0f;
            fault = fault || m.check(i * s, meas, 108.0f);
        }
        CHECK(!fault);
    }
    {
        IdleHeatMonitor m; // heißes Wasser einfüllen: Sprung, danach stabil/fallend
        bool fault = false;
        for (int i = 0; i <= 1200; i++)
        {
            float t = i < 120 ? 20.0f : (i < 180 ? 20.0f + (i - 120) * 0.5f : 50.0f - (i - 180) * 0.001f);
            fault = fault || m.check(i * s, t, 108.0f);
        }
        CHECK(!fault);
    }
    {
        IdleHeatMonitor m; // langsames Abkühlen nach dem Kochen
        bool fault = false;
        for (int i = 0; i <= 1200; i++)
            fault = fault || m.check(i * s, 99.0f - i * 0.01f, 108.0f);
        CHECK(!fault);
    }
    {
        IdleHeatMonitor m;
        CHECK(m.check(0, 109.0f, 108.0f)); // Übertemperatur sofort
    }
    {
        IdleHeatMonitor m; // schwacher Heizer: 0,5 K/min mit Messrauschen
        bool fault = false;
        for (int i = 0; i <= 800 && !fault; i++)
            fault = m.check(i * s, 30.0f + i * (0.5f / 60.0f) + ((i % 7) - 3) * 0.02f, 108.0f);
        CHECK(fault);
    }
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

    std::puts("Kochen: Kochzeit zählt ab Siedepunkt - 5 K, übersteht kurze Unterbrechungen, Reset nach 30 min");
    BoilControl c;
    for (int i = 0; i < 600; i++)
        c.track(1.0, true, 90.0, 100.0);
    CHECK(c.secondsAtBoil() == 0);
    for (int i = 0; i < 600; i++)
        c.track(1.0, true, 99.5, 100.0);
    CHECK(c.secondsAtBoil() == 600);
    for (int i = 0; i < 20 * 60; i++) // Warten auf Bestätigung, Halten unter dem Siedepunkt
        c.track(1.0, false, 95.0, 100.0);
    CHECK(c.secondsAtBoil() == 600); // früher 0: danach erneut volle Kochzeit erlaubt
    c.track(1.0, true, 99.5, 100.0);
    CHECK(c.secondsAtBoil() == 601);
    for (int i = 0; i < 31 * 60; i++)
        c.track(1.0, false, 60.0, 100.0);
    CHECK(c.secondsAtBoil() == 0);

    std::puts("Kochen: Siedepunkt zu hoch eingestellt -> Stagnation gilt als Kochen");
    BoilControl d;
    double t = 96.0;
    for (int i = 0; i < 600; i++) // Aufheizen: 0,3 K/min, keine Erkennung
    {
        t = std::min(98.2, t + 0.005);
        d.track(1.0, true, t, 100.0);
        CHECK(d.output(t, 100.0, 70) == 100 || d.boilDetected());
    }
    CHECK(!d.boilDetected() || t >= 98.2);
    for (int i = 0; i < 400; i++) // kocht bei 98,2 °C, Siedepunkt steht auf 100
        d.track(1.0, true, 98.2, 100.0);
    CHECK(d.boilDetected());
    CHECK(d.takeDetectionEvent() && !d.takeDetectionEvent());
    CHECK(std::fabs(d.effectiveBoilC(100.0) - 99.2) < 0.01);
    CHECK(d.output(98.2, 100.0, 70) == 70); // jetzt verriegelte Kochleistung
    CHECK(d.output(95.0, 100.0, 70) == 100); // echte Abkühlung unter eff. Siedepunkt - 3 K
    d.track(1.0, false, 98.2, 100.0);
    CHECK(d.boilDetected()); // kurze Unterbrechung: erkannter Siedepunkt bleibt
    for (int i = 0; i < 31 * 60; i++)
        d.track(1.0, false, 60.0, 100.0);
    CHECK(!d.boilDetected());

    BoilControl g; // Einbruch durch Zugabe mit langsamer Erholung ist keine Stagnation
    double v = 96.0;
    for (int i = 0; i < 60; i++)
        g.track(1.0, true, v, 100.0);
    v = 95.2;
    for (int i = 0; i < 400; i++)
    {
        v += 0.0019; // ~0,11 K/min Erholung
        g.track(1.0, true, v, 100.0);
    }
    CHECK(!g.boilDetected());

    BoilControl e; // stetiges Aufheizen knapp unter dem Siedepunkt: keine Fehl-Erkennung
    double u = 95.0;
    for (int i = 0; i < 1200 && u < 99.0; i++)
    {
        u += 0.004; // 0,24 K/min
        e.track(1.0, true, u, 100.0);
    }
    CHECK(!e.boilDetected());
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
    idleHeat();
    boil();
    logs();
    std::printf("%d/%d Prüfungen bestanden\n", checks - failures, checks);
    return failures ? 1 : 0;
}
