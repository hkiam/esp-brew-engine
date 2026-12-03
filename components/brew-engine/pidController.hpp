/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 * PID-Regler für die Zeitproportional-Ansteuerung (Relais/SSR, Schaltfenster = pidLoopTime).
 *
 * Überarbeitet (Review #33). Ausgangslage: Der alte Regler rechnete nur einmal pro Fenster und
 * hielt den Stellwert das ganze Fenster lang. Bei kleinen Wassermengen stieg die Temperatur in
 * dieser Zeit um mehrere Grad, bevor er reagierte; ein kürzeres Fenster half nur bedingt, weil kI
 * und kD "pro Fenster" galten und sich damit mitverstellten. Dazu kam ein Integral-Windup beim
 * Aufheizen (bis kI·50 %), der sich nur sehr langsam wieder abbaute -> 2 °C und mehr Überschwingen.
 *
 * Jetzt (Vergleich alt/neu: test/pid_sim.cpp):
 *  - Auswertung jede Sekunde; das Schaltfenster bestimmt nur noch die Relais-Periode.
 *  - Feste Bezugszeit 60 s für kI und kD, unabhängig vom Fenster:
 *      P = kP·e,  I = kI·Σ(e·dt/60 s)/2,  D = −kD·(Temperaturänderung je 60 s)
 *    Beim Standardfenster von 60 s ist das genau die bisherige Bedeutung der Parameter.
 *  - D-Anteil auf die Messgröße (Steigung per Regressionsgerade über die letzten 8–20 s):
 *    kein Ausschlag bei Sollwertsprüngen, unempfindlich gegen die 0,0625-°C-Stufen des DS18B20.
 *  - Anti-Windup: integriert wird der um den D-Vorhalt korrigierte Fehler (e + D/kP), d. h.
 *    solange die Temperatur ohnehin auf den Sollwert zuläuft, wächst der I-Anteil kaum. Bei
 *    begrenztem Ausgang wird nicht weiter integriert, der I-Anteil liegt in [min, max].
 *    Im Beharrungszustand (Steigung 0) ist das identisch mit einem normalen I-Anteil.
 *  - kI/kD = 0 sind gültig, NaN/Inf vergiften den Zustand nicht.
 * Temperaturen in °C übergeben (bei °F-Anzeige vorher umrechnen), damit dieselben Parameter
 * für beide Einheiten gleich wirken.
 */
#ifndef INCLUDE_PIDCONTROLLER_HPP_
#define INCLUDE_PIDCONTROLLER_HPP_

#include <algorithm>
#include <cmath>
#include <deque>
#include <utility>

class PIDController
{
public:
    static constexpr double kTimeBaseS = 60.0; // Bezugszeit für kI und kD

private:
    double kp;
    double ki;
    double kd;
    double max = 100;
    double min = 0;

    double integral = 0.0; // Σ e·dt / kTimeBaseS
    double timeS = 0.0;
    std::deque<std::pair<double, double>> samples; // (t, Messwert) für die Steigung
    double slopeWindowS;

    double lastP = 0, lastI = 0, lastD = 0;

    static double sanitize(double v)
    {
        return (std::isfinite(v) && v > 0) ? v : 0.0;
    }

    // Steigung in °C/s per Regressionsgerade, 0 bei zu wenigen Punkten
    double slope() const
    {
        size_t n = samples.size();
        if (n < 3)
        {
            return 0.0;
        }
        double t0 = samples.front().first;
        double st = 0, sy = 0, stt = 0, sty = 0;
        for (auto &[t, y] : samples)
        {
            double x = t - t0;
            st += x;
            sy += y;
            stt += x * x;
            sty += x * y;
        }
        double den = n * stt - st * st;
        return den > 1e-9 ? (n * sty - st * sy) / den : 0.0;
    }

public:
    bool debug = false;

    // windowS: Schaltfenster (pidLoopTime); bestimmt nur, über wie viele Sekunden die Steigung
    // geglättet wird (genug Punkte gegen Quantisierungsrauschen, aber kurz genug für schnelle Reaktion)
    PIDController(double p, double i, double d, double windowS = 60.0)
        : kp(sanitize(p)), ki(sanitize(i)), kd(sanitize(d))
    {
        slopeWindowS = std::clamp(windowS / 3.0, 8.0, 20.0);
    }

    void setMax(double max) { this->max = max; }
    void setMin(double min) { this->min = min; }

    void reset()
    {
        integral = 0.0;
        samples.clear();
    }

    double pTerm() const { return lastP; }
    double iTerm() const { return lastI; }
    double dTerm() const { return lastD; }

    // dtS: seit dem letzten Aufruf vergangene Zeit.
    // integrate=false friert den I-Anteil ein (z. B. während Boost oder fester Leistung).
    // Liefert min bei ungültigen Eingaben (sicherer Zustand: Heizung aus).
    double update(double actual, double setpoint, double dtS, bool integrate = true)
    {
        if (!std::isfinite(actual) || !std::isfinite(setpoint))
        {
            samples.clear(); // keine Steigung über eine Lücke hinweg
            return min;
        }
        dtS = std::isfinite(dtS) ? std::clamp(dtS, 0.0, 10.0) : 0.0;
        timeS += dtS;

        samples.emplace_back(timeS, actual);
        while (samples.size() > 2 && timeS - samples.front().first > slopeWindowS)
        {
            samples.pop_front();
        }

        double error = setpoint - actual;
        double p = kp * error;
        double d = -kd * slope() * kTimeBaseS;

        if (integrate && ki > 0)
        {
            double iError = kp > 0 ? error + d / kp : error; // Fehler nach dem D-Vorhalt
            double candidate = integral + iError * dtS / kTimeBaseS;
            double unclamped = p + ki * candidate / 2 + d;
            bool saturatedHigh = unclamped > max && iError > 0;
            bool saturatedLow = unclamped < min && iError < 0;
            if (!saturatedHigh && !saturatedLow)
            {
                integral = candidate;
            }
            integral = std::clamp(integral, 2 * min / ki, 2 * max / ki);
        }
        else if (ki <= 0)
        {
            integral = 0;
        }
        double i = ki * integral / 2;

        lastP = p;
        lastI = i;
        lastD = d;
        return std::clamp(p + i + d, min, max);
    }
};

#endif /* INCLUDE_PIDCONTROLLER_HPP_ */
