// Vergleich alter (1 Berechnung pro Fenster) und neuer PID (jede Sekunde, Anti-Windup)
// Kesselmodell: Heizstab/Durchmischung 20 s, Tauchhülse 15 s, 8 s Totzeit, 10 W/K Verlust,
// DS18B20-Auflösung 0,0625 °C. Szenario: 20 -> 65 °C (Rast 60 min), dann 72 °C.
// Exit-Code 1, wenn der neue Regler bei kleiner Menge schlechter wird (Regressionsschutz).
// an einem Kesselmodell. Host-Test, kein ESP-IDF nötig.
//   c++ -std=c++20 -O2 -I.. pid_sim.cpp -o /tmp/pid_sim && /tmp/pid_sim
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace oldpid
{
#include "pid_old.hpp"
}
#include "pidController.hpp"

struct Kettle
{
    double liters = 8, watt = 2500;
    double tauHeat = 20;  // Heizstab/Durchmischung
    double tauSensor = 15; // Tauchhülse
    double deadS = 8;      // Transport (Umwälzung)
    double lossWperK = 10;
    double water = 20, heatFlow = 0, sensor = 20;
    std::deque<double> pipe;

    void step(bool on)
    {
        pipe.push_back(on ? watt : 0);
        double in = 0;
        if (pipe.size() > deadS)
        {
            in = pipe.front();
            pipe.pop_front();
        }
        heatFlow += (in - heatFlow) / tauHeat;
        water += (heatFlow - lossWperK * (water - 20)) / (liters * 4186.0);
        sensor += (water - sensor) / tauSensor;
    }
    double read() const { return std::round(sensor / 0.0625) * 0.0625; }
};

struct Result
{
    double overshoot1 = 0, overshoot2 = 0, mae1 = 0, mae2 = 0;
    double lo1 = 1e9, hi1 = -1e9, lo2 = 1e9, hi2 = -1e9; int reach1 = -1, reach2 = -1, switches = 0, settle1 = 0, settle2 = 0;
};

double target(int t) { return t < 3600 ? 65 : 72; }

// alter Ablauf: Stellwert einmal pro Fenster, bei Sollwertwechsel sofort neues Fenster
Result runOld(Kettle k, double kp, double ki, double kd, int window)
{
    Result r;
    oldpid::PIDController pid(kp, ki, kd);
    pid.setMin(0);
    pid.setMax(100);
    int burnUntil = 0, w = window;
    double lastTarget = target(0);
    bool prevOn = false;
    for (int t = 0; t < 5400; t++)
    {
        if (target(t) != lastTarget)
        {
            lastTarget = target(t);
            w = window;
        }
        if (w >= window)
        {
            double out = pid.getOutput(k.read(), target(t));
            burnUntil = ((int)out * window) / 100;
            w = 0;
        }
        bool on = burnUntil > w;
        r.switches += on != prevOn;
        prevOn = on;
        k.step(on);
        w++;
        double tw = k.water, tg = target(t);
        if (t < 3600) { r.overshoot1 = std::max(r.overshoot1, tw - tg); if (r.reach1 < 0 && tw >= tg - 0.5) r.reach1 = t; if (t >= 2400) r.mae1 += std::fabs(tw - tg) / 1200; if (std::fabs(tw - tg) > 0.5) r.settle1 = t + 1; if (t >= 3000) { r.lo1 = std::min(r.lo1, tw - tg); r.hi1 = std::max(r.hi1, tw - tg); } }
        else { r.overshoot2 = std::max(r.overshoot2, tw - tg); if (r.reach2 < 0 && tw >= tg - 0.5) r.reach2 = t - 3600; if (t >= 4200) r.mae2 += std::fabs(tw - tg) / 1200; if (std::fabs(tw - tg) > 0.5) r.settle2 = t + 1 - 3600; if (t >= 4800) { r.lo2 = std::min(r.lo2, tw - tg); r.hi2 = std::max(r.hi2, tw - tg); } }
    }
    return r;
}

// neuer Ablauf (wie pidLoop): jede Sekunde rechnen, ein Ein-Puls pro Fenster
Result runNew(Kettle k, double kp, double ki, double kd, int window)
{
    Result r;
    PIDController pid(kp, ki, kd, window);
    pid.setMin(0);
    pid.setMax(100);
    int w = 0;
    bool on = false, offInWindow = false;
    double lastTarget = target(0);
    for (int t = 0; t < 5400; t++)
    {
        if (target(t) != lastTarget)
        {
            lastTarget = target(t);
            w = 0;
            offInWindow = false;
        }
        double out = pid.update(k.read(), target(t), 1.0);
        double onUntil = out * window / 100.0;
        bool should = w < onUntil;
        bool prev = on;
        if (on && !should) { on = false; offInWindow = true; }
        else if (!on && should && !offInWindow) on = true;
        r.switches += on != prev;
        k.step(on);
        if (++w >= window) { w = 0; offInWindow = false; }
        double tw = k.water, tg = target(t);
        if (t < 3600) { r.overshoot1 = std::max(r.overshoot1, tw - tg); if (r.reach1 < 0 && tw >= tg - 0.5) r.reach1 = t; if (t >= 2400) r.mae1 += std::fabs(tw - tg) / 1200; if (std::fabs(tw - tg) > 0.5) r.settle1 = t + 1; if (t >= 3000) { r.lo1 = std::min(r.lo1, tw - tg); r.hi1 = std::max(r.hi1, tw - tg); } }
        else { r.overshoot2 = std::max(r.overshoot2, tw - tg); if (r.reach2 < 0 && tw >= tg - 0.5) r.reach2 = t - 3600; if (t >= 4200) r.mae2 += std::fabs(tw - tg) / 1200; if (std::fabs(tw - tg) > 0.5) r.settle2 = t + 1 - 3600; if (t >= 4800) { r.lo2 = std::min(r.lo2, tw - tg); r.hi2 = std::max(r.hi2, tw - tg); } }
    }
    return r;
}

void print(const char *name, const Result &r)
{
    std::printf("  %-4s 20→65: erreicht %4ds, stabil ±0,5 ab %4ds, Übersch. %4.2f°C | 65→72: %4ds, stabil %4ds, Übersch. %4.2f°C | Schaltv. %d | letzte 10 min [%+.2f..%+.2f] [%+.2f..%+.2f]\n",
                name, r.reach1, r.settle1, r.overshoot1, r.reach2, r.settle2, r.overshoot2, r.switches, r.lo1, r.hi1, r.lo2, r.hi2);
}

int main()
{
    struct Case { const char *name; double liters, watt; };
    struct Par { double kp, ki, kd; int window; };
    std::vector<Case> cases = {{"8 L / 2,5 kW (klein)", 8, 2500}, {"15 L / 2,5 kW", 15, 2500}, {"30 L / 3,5 kW (groß)", 30, 3500}};
    std::vector<Par> pars = {{10, 1, 10, 60}, {10, 1, 10, 20}, {10, 1, 10, 10}, {20, 1, 20, 60}};
    int bad = 0;
    for (auto &c : cases)
    {
        std::printf("%s\n", c.name);
        for (auto &p : pars)
        {
            std::printf(" kP=%g kI=%g kD=%g Intervall=%ds\n", p.kp, p.ki, p.kd, p.window);
            Kettle k;
            k.liters = c.liters;
            k.watt = c.watt;
            auto ro = runOld(k, p.kp, p.ki, p.kd, p.window);
            auto rn = runNew(k, p.kp, p.ki, p.kd, p.window);
            print("alt", ro);
            print("neu", rn);
            if (c.liters < 10 && (rn.overshoot1 > ro.overshoot1 || rn.overshoot1 > 1.0 || rn.settle1 > ro.settle1))
            {
                std::printf("  !! Verschlechterung\n");
                bad++;
            }
        }
    }
    return bad ? 1 : 0;
}
