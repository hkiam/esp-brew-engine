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
 *   - stagniert die Temperatur bei voller Leistung knapp unter dem eingestellten Siedepunkt
 *     (Siedepunkt zu hoch, Höhenlage), gilt der erreichte Wert als Siedepunkt
 */
#ifndef _BOIL_CONTROL_H_
#define _BOIL_CONTROL_H_

#include <cmath>
#include <algorithm>
#include <cstdint>

class BoilControl
{
public:
    static constexpr double kReachedBelowK = 1.0;  // gilt als kochend ab Siedepunkt - 1 K
    static constexpr double kReleaseBelowK = 3.0;  // Verriegelung löst unter Siedepunkt - 3 K
    static constexpr double kCountBelowK = 5.0;    // Kochzeit zählt ab Siedepunkt - 5 K
    // Siedepunkt zu hoch eingestellt (Höhenlage): steigt die Temperatur oberhalb Siedepunkt - 5 K
    // bei voller Leistung 5 min lang um weniger als 0,2 K, kocht es -> tatsächlicher Siedepunkt.
    static constexpr double kStallWindowS = 300.0;
    static constexpr double kStallMinRiseK = 0.2;
    // Kochzeit (Trockenkochschutz) zählt über kurze Unterbrechungen weiter (Halten unter dem
    // Siedepunkt beim Warten auf eine Bestätigung, App aus/ein). Früher begann sie danach bei null,
    // und "Verlängern" erlaubte ein zweites volles Kochen. Erst nach 30 min ohne Kochen neu.
    static constexpr double kBoilForgetS = 30.0 * 60.0;

    static bool isBoilTarget(double targetC, double boilC) { return std::isfinite(targetC) && targetC >= boilC - 0.05; }

    // Liefert die Leistung im Kochmodus (0-100). Nur aufrufen, wenn isBoilTarget() und ein gültiger
    // Messwert vorliegt.
    int output(double tempC, double boilC, int boilPowerPercent)
    {
        double eff = effectiveBoilC(boilC);
        if (latched && tempC < eff - kReleaseBelowK)
            latched = false;
        if (!latched && tempC >= eff - kReachedBelowK)
            latched = true;
        return latched ? boilPowerPercent : 100;
    }

    bool isLatched() const { return latched; }

    // Siedepunkt für die Regelung: der eingestellte oder, falls erkannt, der tatsächliche (niedrigere)
    double effectiveBoilC(double boilC) const
    {
        return std::isfinite(detectedBoilC) ? std::min(boilC, detectedBoilC) : boilC;
    }
    bool boilDetected() const { return std::isfinite(detectedBoilC); }
    // true genau einmal nach einer neuen Erkennung (für Protokoll/Hinweis)
    bool takeDetectionEvent()
    {
        bool e = detectionEvent;
        detectionEvent = false;
        return e;
    }

    // Zeit am Siedepunkt (Sekunden) fortschreiben; nach kBoilForgetS außerhalb des Kochmodus zurücksetzen
    // detect: Stagnation darf als Kochen erkannt werden (nur bei voller Leistung auf ein Kochziel)
    void track(double dtSeconds, bool boilMode, double tempC, double boilC, bool detect = true)
    {
        if (!boilMode)
        {
            latched = false;
            stallS = -1;
            if (dtSeconds > 0 && (outsideS += dtSeconds) > kBoilForgetS)
            {
                boilSeconds = 0;
                detectedBoilC = NAN;
            }
            return;
        }
        outsideS = 0;
        if (!std::isfinite(tempC) || dtSeconds <= 0)
            return;
        if (tempC >= boilC - kCountBelowK)
            boilSeconds += dtSeconds;

        // Stagnation nur vor der Verriegelung (volle Leistung) und oberhalb Siedepunkt - 5 K
        if (detect && !latched && !boilDetected() && tempC >= boilC - kCountBelowK && tempC < boilC - kReachedBelowK)
        {
            // Fenster neu bei Anstieg ODER Abfall um 0,2 K: ein Einbruch (Zugabe, Deckel offen) mit
            // langsamer Erholung ist keine Stagnation am Siedepunkt
            if (stallS < 0 || std::fabs(tempC - stallStartTemp) >= kStallMinRiseK)
            {
                stallS = 0;
                stallStartTemp = tempC;
            }
            else if ((stallS += dtSeconds) >= kStallWindowS)
            {
                detectedBoilC = tempC + kReachedBelowK; // tempC gilt damit als "erreicht"
                detectionEvent = true;
                stallS = -1;
            }
        }
        else if (!boilDetected())
        {
            stallS = -1;
        }
    }

    double secondsAtBoil() const { return boilSeconds; }

    void reset()
    {
        latched = false;
        boilSeconds = 0;
        stallS = -1;
        outsideS = 0;
        detectedBoilC = NAN;
        detectionEvent = false;
    }

private:
    bool latched = false;
    double boilSeconds = 0;
    double stallS = -1;
    double stallStartTemp = 0;
    double outsideS = 0;
    double detectedBoilC = NAN;
    bool detectionEvent = false;
};

#endif
