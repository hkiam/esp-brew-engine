/*
 * Plausibilitätsprüfungen für die Heizungsregelung (Review 2, P1).
 *
 * Erkennt zwei gefährliche Fehlerbilder, die weder Sensor-Timeout noch Übertemperatur abdecken:
 *
 *  1. "Kein Temperaturanstieg": mindestens 80 % Leistung über 10 min, aber weniger als 0,5 K Anstieg.
 *     Ursachen: Fühler liegt außerhalb des Kessels, Kessel leer/Trockenlauf, Heizer defekt.
 *     Nur, wenn die Temperatur noch mindestens 5 K unter dem Ziel liegt.
 *     Nicht in Siedenähe, dort stagniert die Temperatur bei voller Leistung zwangsläufig.
 *     Im Kochmodus (Soll >= Siedepunkt - 1 K) wird nur unterhalb von 80 °C geprüft, damit eine
 *     falsch eingestellte Siedetemperatur (z. B. in der Höhe) keinen Fehlalarm auslöst.
 *
 *  2. "Anstieg ohne Heizleistung": 0 % Leistung über 3 min, trotzdem >= 2 K Anstieg und Ist > Soll + 2 K.
 *     Ursache: klebendes Relais/SSR (durchlegiert) oder falsch verdrahteter Ausgang.
 *
 * Hardwarefrei, auf dem Host testbar (test/plausibility_test.cpp).
 */
#ifndef _PLAUSIBILITY_H_
#define _PLAUSIBILITY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

class PlausibilityMonitor
{
public:
    static constexpr int64_t kNoRiseWindowUs = 10LL * 60 * 1000000;
    static constexpr double kNoRiseMinPercent = 80.0;
    static constexpr double kNoRiseMinRiseK = 0.5;
    static constexpr double kNoRiseMinBelowTargetK = 5.0;

    static constexpr int64_t kStuckWindowUs = 3LL * 60 * 1000000;
    static constexpr double kStuckMinRiseK = 2.0;
    static constexpr double kStuckAboveTargetK = 2.0;

    void reset()
    {
        highSinceUs = -1;
        zeroSinceUs = -1;
    }

    // Liefert einen Fehlertext oder "" (alles plausibel). Temperaturen in °C.
    std::string check(int64_t nowUs, double tempC, double targetC, int outputPercent, double boilTempC)
    {
        if (!std::isfinite(tempC) || !std::isfinite(targetC))
        {
            reset();
            return "";
        }

        // 1. Volle Leistung ohne Anstieg
        if (outputPercent >= kNoRiseMinPercent)
        {
            if (highSinceUs < 0)
            {
                highSinceUs = nowUs;
                highStartTemp = tempC;
            }
            else if (nowUs - highSinceUs >= kNoRiseWindowUs)
            {
                bool boilMode = targetC >= boilTempC - 1.0;
                double limit = boilMode ? 80.0 : boilTempC - 3.0;
                // nur weit unter dem Ziel: ein schwacher Heizer im Gleichgewicht knapp unter dem
                // Soll (Wärmeverluste = Heizleistung) ist kein Defekt
                if (tempC < limit && targetC - tempC >= kNoRiseMinBelowTargetK && tempC - highStartTemp < kNoRiseMinRiseK)
                {
                    reset();
                    return "No temperature rise at full power (sensor outside kettle or kettle empty?)";
                }
                // Fenster weiterschieben
                highSinceUs = nowUs;
                highStartTemp = tempC;
            }
        }
        else
        {
            highSinceUs = -1;
        }

        // 2. Anstieg ohne Leistung
        if (outputPercent <= 0)
        {
            if (zeroSinceUs < 0)
            {
                zeroSinceUs = nowUs;
                zeroStartTemp = tempC;
            }
            else if (nowUs - zeroSinceUs >= kStuckWindowUs)
            {
                if (tempC - zeroStartTemp >= kStuckMinRiseK && tempC > targetC + kStuckAboveTargetK)
                {
                    reset();
                    return "Temperature rising without heating (relay stuck?)";
                }
                zeroSinceUs = nowUs;
                zeroStartTemp = tempC;
            }
        }
        else
        {
            zeroSinceUs = -1;
        }
        return "";
    }

private:
    int64_t highSinceUs = -1;
    double highStartTemp = 0;
    int64_t zeroSinceUs = -1;
    double zeroStartTemp = 0;
};

#endif
