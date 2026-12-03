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
 *     Bei fest vorgegebener Leistung (Override, App-Leistungsmodus) entfällt die Bedingung
 *     "5 K unter dem Ziel": dort gibt es kein Ziel, das die Leistung begrenzt.
 *
 *  2. "Anstieg ohne Heizleistung": 0 % Leistung über 3 min, trotzdem >= 2 K Anstieg und Ist > Soll + 2 K.
 *     Ursache: klebendes Relais/SSR (durchlegiert) oder falsch verdrahteter Ausgang.
 *
 *  3. "Eingefrorener Messwert": über 10 min exakt derselbe Wert bei >= 80 % Leistung, mindestens
 *     3 K unter dem Ziel und dem Siedepunkt. Ein echter Kessel steigt oder rauscht dabei; ein
 *     hängender Bus oder ein festes Scratchpad nicht. Ergänzt (1) im Bereich 3-5 K unter dem Ziel.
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

    static constexpr int64_t kFrozenWindowUs = 10LL * 60 * 1000000;
    static constexpr double kFrozenMinPercent = 80.0;
    static constexpr double kFrozenEpsilonK = 0.01;

    void reset()
    {
        highSinceUs = -1;
        zeroSinceUs = -1;
        frozenSinceUs = -1;
    }

    // Fehlercode zum letzten gemeldeten Fehler (NO_RISE, RISE_WITHOUT_HEAT, SENSOR_FROZEN)
    const char *lastCode() const { return code; }

    // Liefert einen Fehlertext oder "" (alles plausibel). Temperaturen in °C.
    // fixedPower: Leistung fest vorgegeben (kein Regelziel)
    std::string check(int64_t nowUs, double tempC, double targetC, int outputPercent, double boilTempC, bool fixedPower = false)
    {
        if (!std::isfinite(tempC) || (!std::isfinite(targetC) && !fixedPower))
        {
            reset();
            return "";
        }
        if (!std::isfinite(targetC))
            targetC = boilTempC; // feste Leistung ohne Ziel: Siedepunkt als Bezug

        bool boilMode = targetC >= boilTempC - 1.0;
        double limit = boilMode ? 80.0 : boilTempC - 3.0;

        // 3. Eingefrorener Messwert
        if (outputPercent >= kFrozenMinPercent && tempC < limit && (fixedPower || tempC < targetC - 3.0))
        {
            if (frozenSinceUs < 0 || std::fabs(tempC - frozenValue) > kFrozenEpsilonK)
            {
                frozenSinceUs = nowUs;
                frozenValue = tempC;
            }
            else if (nowUs - frozenSinceUs >= kFrozenWindowUs)
            {
                reset();
                code = "SENSOR_FROZEN";
                return "Temperature reading frozen while heating (sensor or bus fault?)";
            }
        }
        else
        {
            frozenSinceUs = -1;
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
                // nur weit unter dem Ziel: ein schwacher Heizer im Gleichgewicht knapp unter dem
                // Soll (Wärmeverluste = Heizleistung) ist kein Defekt
                bool farBelow = fixedPower || targetC - tempC >= kNoRiseMinBelowTargetK;
                if (tempC < limit && farBelow && tempC - highStartTemp < kNoRiseMinRiseK)
                {
                    reset();
                    code = "NO_RISE";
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
                    code = "RISE_WITHOUT_HEAT";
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
    int64_t frozenSinceUs = -1;
    double frozenValue = 0;
    const char *code = "";
};

#endif
