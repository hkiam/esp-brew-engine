// Host-Test der Plausibilitätsprüfungen.
//   c++ -std=c++20 -I.. plausibility_test.cpp -o plausibility_test && ./plausibility_test
#include "plausibility.h"

#include <cmath>
#include <cstdio>

static int failures = 0, checks = 0;
#define CHECK(c)                                                    \
    do                                                              \
    {                                                               \
        checks++;                                                   \
        if (!(c))                                                   \
        {                                                           \
            failures++;                                             \
            std::printf("  FEHLER %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                           \
    } while (0)

// simuliert n Sekunden mit konstanter Leistung und Temperaturverlauf temp(t); liefert ersten Fehler
template <typename F>
static std::string run(PlausibilityMonitor &m, int seconds, int out, double target, F temp, double boil = 100)
{
    for (int t = 0; t < seconds; t++)
    {
        auto f = m.check((int64_t)t * 1000000, temp(t), target, out, boil);
        if (!f.empty())
            return f;
    }
    return "";
}

int main()
{
    {
        std::puts("Normales Aufheizen 20 L, 2 kW");
        PlausibilityMonitor m;
        CHECK(run(m, 3600, 100, 66, [](int t) { return 18 + t * (2000.0 / (4186 * 20)); }).empty());
    }
    {
        std::puts("Großer Kessel, schwache Heizung (40 L, 1 kW, 80 %)");
        PlausibilityMonitor m;
        CHECK(run(m, 3600, 80, 66, [](int t) { return 18 + t * (800.0 / (4186 * 40)); }).empty());
    }
    {
        std::puts("Fühler außerhalb des Kessels");
        PlausibilityMonitor m;
        CHECK(!run(m, 700, 100, 66, [](int) { return 21.0; }).empty());
    }
    {
        std::puts("Kochen am Siedepunkt (100 °C), volle Leistung");
        PlausibilityMonitor m;
        CHECK(run(m, 3600, 100, 100, [](int) { return 99.6; }).empty());
    }
    {
        std::puts("Kochen in der Höhe: Siedepunkt real 95 °C, eingestellt 100 °C");
        PlausibilityMonitor m;
        CHECK(run(m, 3600, 100, 100, [](int) { return 95.0; }).empty());
    }
    {
        std::puts("Kochen, Fühler fällt heraus");
        PlausibilityMonitor m;
        CHECK(!run(m, 700, 100, 100, [](int) { return 25.0; }).empty());
    }
    {
        std::puts("Schwacher Heizer im Gleichgewicht 2 K unter dem Soll");
        PlausibilityMonitor m;
        // echter Fühler rauscht um 1 LSB (0,0625 K)
        CHECK(run(m, 3600, 100, 78, [](int t) { return 76.0 + ((t / 240) % 2) * 0.0625; }).empty());
    }
    {
        std::puts("Eingefrorener Wert knapp unter dem Ziel bei steigender Leistung");
        PlausibilityMonitor m;
        std::string f;
        int t = 0;
        for (; t < 3600 && f.empty(); t++)
            f = m.check((int64_t)t * 1000000, 64.5, 65.0, std::min(100, 20 + t / 30), 100);
        CHECK(!f.empty());
        CHECK(std::string(m.lastCode()) == "SENSOR_FROZEN");
    }
    {
        std::puts("Einmaischen: Temperatur fällt im Fenster, steigt danach langsam");
        PlausibilityMonitor m;
        // 68 -> 62 °C in 4 min (Malz), danach +0,4 K/min bei voller Leistung, Ziel 72
        auto temp = [](int t) { return t < 240 ? 68.0 - t * (6.0 / 240) : 62.0 + (t - 240) * (0.4 / 60); };
        CHECK(run(m, 900, 100, 72, temp).empty());
    }
    {
        std::puts("Zugabe kurz vor Fensterende (Anstieg davor zählt)");
        PlausibilityMonitor m;
        // 50 °C, +0,5 K/min, bei 9,5 min fällt die Temperatur um 8 K (Zugabe), Ziel 72
        auto temp = [](int t) { return t < 570 ? 50.0 + t * (0.5 / 60) : 46.75 - 8.0 + (t - 570) * (0.5 / 60) + 3.0; };
        CHECK(run(m, 700, 100, 72, temp).empty());
    }
    {
        std::puts("Weiterhin: kein Anstieg trotz Zugabe -> NO_RISE");
        PlausibilityMonitor m;
        auto temp = [](int t) { return t < 300 ? 50.0 : 45.0; };
        CHECK(!run(m, 1300, 100, 72, temp).empty());
    }
    {
        std::puts("Einzelner Ausreißer ersetzt keinen Anstieg");
        PlausibilityMonitor m;
        auto temp = [](int t) { return t == 200 ? 50.8 : 50.0; };
        CHECK(!run(m, 700, 100, 72, temp).empty());
    }
    {
        std::puts("Relais klebt");
        PlausibilityMonitor m;
        CHECK(!run(m, 400, 0, 66, [](int t) { return 68 + t * 0.02; }).empty());
    }
    {
        std::puts("Nachlauf nach Boost-Ende (0 %, unter Soll)");
        PlausibilityMonitor m;
        CHECK(run(m, 600, 0, 66, [](int t) { return 56 + std::min(t, 300) * 0.006; }).empty());
    }
    {
        std::puts("Abkühlen ohne Heizung");
        PlausibilityMonitor m;
        CHECK(run(m, 1800, 0, 66, [](int t) { return 78 - t * 0.005; }).empty());
    }
    {
        std::puts("Wechselnde Leistung (Takten) setzt die Fenster zurück");
        PlausibilityMonitor m;
        std::string f;
        for (int t = 0; t < 3600 && f.empty(); t++)
            f = m.check((int64_t)t * 1000000, 66.0, 66.0, (t / 30) % 2 ? 100 : 0, 100);
        CHECK(f.empty());
    }
    {
        std::puts("Feste Leistung (Override/App), Fühler außerhalb, knapp unter dem Ziel");
        PlausibilityMonitor m;
        std::string f;
        for (int t = 0; t < 700 && f.empty(); t++)
            f = m.check((int64_t)t * 1000000, 21.0 + (t % 2) * 0.0625, 23.0, 100, 100, true);
        CHECK(!f.empty());
        CHECK(std::string(m.lastCode()) == "NO_RISE");
    }
    {
        std::puts("Feste Leistung ohne Ziel (NaN) wird geprüft");
        PlausibilityMonitor m;
        std::string f;
        for (int t = 0; t < 700 && f.empty(); t++)
            f = m.check((int64_t)t * 1000000, 30.0 + (t % 2) * 0.0625, NAN, 100, 100, true);
        CHECK(!f.empty());
    }
    {
        std::puts("Eingefrorener Messwert 4 K unter dem Ziel");
        PlausibilityMonitor m;
        std::string f;
        int t = 0;
        for (; t < 1200 && f.empty(); t++)
            f = m.check((int64_t)t * 1000000, 62.0, 66.0, 100, 100);
        CHECK(!f.empty());
        CHECK(std::string(m.lastCode()) == "SENSOR_FROZEN");
        CHECK(t > 590 && t < 610);
    }
    {
        std::puts("Rauschender Messwert 4 K unter dem Ziel: kein Einfrieren");
        PlausibilityMonitor m;
        std::string f;
        for (int t = 0; t < 1200 && f.empty(); t++)
            f = m.check((int64_t)t * 1000000, 62.0 + ((t / 20) % 2) * 0.0625, 66.0, 100, 100);
        CHECK(f.empty());
    }
    std::printf("%d/%d Prüfungen bestanden\n", checks - failures, checks);
    return failures ? 1 : 0;
}
