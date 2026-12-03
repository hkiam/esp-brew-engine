/*
 * Kochregelung (auf dem Host testbar, test/safety_test.cpp).
 *
 * Früher regelte der PID bis Siedepunkt - 1 K und drosselte dabei schon ab ~90 °C; die Temperatur
 * stagnierte je nach Parametern bei 97-98 °C, die Überzeit endete per Stagnation und die Kochzeit
 * lief ohne wallendes Kochen. Außerdem brach die feste Kochleistung bei jedem kurzen Abfall unter
 * Siedepunkt - 1 K (Zugabe, Deckel offen) für Minuten auf PID-Leistung ein.
 *
 * Jetzt im Kochmodus (Soll >= Siedepunkt):
 *   - bis Siedepunkt - 1 K volle Leistung
 *   - danach feste Kochleistung, verriegelt, bis die Temperatur unter Siedepunkt - 3 K fällt
 *     (Hysterese: kurze Einbrüche heizen nicht wieder mit Vollgas hoch, echte Abkühlung schon)
 *   - die Zeit am Siedepunkt wird gezählt (Sicherheitsgrenze maxBoilMinutes)
 */
#ifndef _BOIL_CONTROL_H_
#define _BOIL_CONTROL_H_

#include <cmath>
#include <cstdint>

class BoilControl
{
public:
    static constexpr double kReachedBelowK = 1.0;  // gilt als kochend ab Siedepunkt - 1 K
    static constexpr double kReleaseBelowK = 3.0;  // Verriegelung löst unter Siedepunkt - 3 K
    static constexpr double kCountBelowK = 5.0;    // Kochzeit zählt ab Siedepunkt - 5 K

    static bool isBoilTarget(double targetC, double boilC) { return std::isfinite(targetC) && targetC >= boilC - 0.05; }

    // Liefert die Leistung im Kochmodus (0-100). Nur aufrufen, wenn isBoilTarget() und ein gültiger
    // Messwert vorliegt.
    int output(double tempC, double boilC, int boilPowerPercent)
    {
        if (latched && tempC < boilC - kReleaseBelowK)
            latched = false;
        if (!latched && tempC >= boilC - kReachedBelowK)
            latched = true;
        return latched ? boilPowerPercent : 100;
    }

    bool isLatched() const { return latched; }

    // Zeit am Siedepunkt (Sekunden) fortschreiben; außerhalb des Kochmodus zurücksetzen
    void track(double dtSeconds, bool boilMode, double tempC, double boilC)
    {
        if (!boilMode)
        {
            latched = false;
            boilSeconds = 0;
            return;
        }
        if (std::isfinite(tempC) && tempC >= boilC - kCountBelowK && dtSeconds > 0)
            boilSeconds += dtSeconds;
    }

    double secondsAtBoil() const { return boilSeconds; }

    void reset()
    {
        latched = false;
        boilSeconds = 0;
    }

private:
    bool latched = false;
    double boilSeconds = 0;
};

#endif
