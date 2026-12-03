/*
 * Hardwarefreie Sicherheitsbausteine (auf dem Host testbar, test/safety_test.cpp):
 *
 *  - Pin-Prüfung: Eignung je Verwendung und Doppelbelegungen. Ein Heizer auf dem Pin eines Tasters,
 *    Summers oder Rührwerks würde sonst z. B. bei jedem Piepton heizen. UART0-Pins geben beim Booten
 *    Daten aus (Relais flackert) und sind gesperrt; Strapping-Pins erzeugen nur einen kurzen Puls
 *    und werden gemeldet, aber nicht gesperrt (bestehende Aufbauten laufen weiter).
 *  - Fühlerfilter: verwirft typische Fehlwerte des DS18B20 (85 °C Einschaltwert, 0 °C bei einem
 *    komplett mit 0 gelesenen Scratchpad, -127) und unplausible Sprünge.
 *  - Kompensation: begrenzt und in °C angewandt.
 *  - Abweichung mehrerer Steuerfühler.
 */
#ifndef _SAFETY_H_
#define _SAFETY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace safety
{

// ------------------------------------------------------------------ Pins (ESP32)
enum class PinKind
{
    Power,  // Heizung, Pumpe/Rührwerk: kein Strapping-, UART-, Flash- oder Eingangs-Pin
    Signal, // Summer
    Input,  // Taster (interner Pull-up, daher nur bis GPIO33)
    Bus,    // 1-Wire, I²C (bidirektional)
};

inline bool gpioExists(int pin) { return pin >= 0 && pin <= 39 && pin != 20 && pin != 24 && !(pin >= 28 && pin <= 31); }
inline bool isFlashPin(int pin) { return pin >= 6 && pin <= 11; }
inline bool isInputOnly(int pin) { return pin >= 34 && pin <= 39; }
inline bool isUart0(int pin) { return pin == 1 || pin == 3; }
inline bool isStrapping(int pin) { return pin == 0 || pin == 2 || pin == 5 || pin == 12 || pin == 15; }

enum class PinVerdict
{
    Ok,
    Warn, // funktioniert, aber Strapping-Pin: Pegel beim Booten/externe Beschaltung kann stören
    Bad,  // nicht verwendbar (Flash, UART0, nur Eingang, existiert nicht)
};

// pin 0 bedeutet bei allen Verwendungen "nicht belegt"
inline PinVerdict pinVerdict(int pin, PinKind kind)
{
    if (pin == 0)
        return PinVerdict::Ok;
    if (!gpioExists(pin) || isFlashPin(pin) || isUart0(pin))
        return PinVerdict::Bad;
    switch (kind)
    {
    case PinKind::Power:
    case PinKind::Signal:
        // UART0 gibt beim Booten Logausgaben aus bzw. hat einen Pull-up -> Relais flackert
        if (isInputOnly(pin))
            return PinVerdict::Bad;
        // 2/5/12/15: Pull-ups/-downs beim Booten (kurzer Puls), GPIO12 high -> falsche Flash-Spannung
        return isStrapping(pin) ? PinVerdict::Warn : PinVerdict::Ok;
    case PinKind::Input:
        return pin <= 33 ? PinVerdict::Ok : PinVerdict::Bad; // 34-39 ohne internen Pull-up
    case PinKind::Bus:
        if (isInputOnly(pin))
            return PinVerdict::Bad;
        return pin == 12 ? PinVerdict::Warn : PinVerdict::Ok; // externer Pull-up an GPIO12 -> Bootfehler
    }
    return PinVerdict::Bad;
}

inline bool pinSuitable(int pin, PinKind kind) { return pinVerdict(pin, kind) != PinVerdict::Bad; }

inline const char *pinKindText(PinKind kind)
{
    switch (kind)
    {
    case PinKind::Power:
    case PinKind::Signal:
        return "output (not 1, 3, 6-11, 34-39)";
    case PinKind::Input:
        return "button input (not 1, 3, 6-11, 34-39)";
    case PinKind::Bus:
        return "bus pin (not 1, 3, 6-11, 34-39)";
    }
    return "";
}

struct PinUse
{
    std::string role; // z. B. "Heater 1", "Stir", "Buzzer"
    int pin;
    PinKind kind;
};

struct PinReport
{
    std::vector<std::string> errors;   // blockieren (Konfigurationsfehler)
    std::vector<std::string> warnings; // nur Hinweis
};

inline PinReport checkPins(const std::vector<PinUse> &uses)
{
    PinReport r;
    for (size_t i = 0; i < uses.size(); i++)
    {
        const auto &u = uses[i];
        auto v = pinVerdict(u.pin, u.kind);
        if (v == PinVerdict::Bad)
            r.errors.push_back(u.role + ": GPIO" + std::to_string(u.pin) + " cannot be used as " + pinKindText(u.kind));
        else if (v == PinVerdict::Warn)
            r.warnings.push_back(u.role + ": GPIO" + std::to_string(u.pin) + " is a strapping pin (level at boot may pulse the output or prevent booting)");
        if (u.pin == 0)
            continue;
        for (size_t j = 0; j < i; j++)
        {
            if (uses[j].pin == u.pin)
                r.errors.push_back(u.role + " and " + uses[j].role + " both use GPIO" + std::to_string(u.pin));
        }
    }
    return r;
}

// Ist eine bestimmte Rolle von einem Fehler (nicht Warnung) betroffen?
inline bool roleAffected(const std::vector<PinUse> &uses, const std::string &role)
{
    for (size_t i = 0; i < uses.size(); i++)
    {
        if (uses[i].role != role)
            continue;
        if (!pinSuitable(uses[i].pin, uses[i].kind))
            return true;
        if (uses[i].pin == 0)
            return false;
        for (size_t j = 0; j < uses.size(); j++)
            if (j != i && uses[j].pin == uses[i].pin)
                return true;
        return false;
    }
    return false;
}

inline std::string joinLines(const std::vector<std::string> &lines, const char *sep = "; ")
{
    std::string out;
    for (auto &l : lines)
    {
        if (!out.empty())
            out += sep;
        out += l;
    }
    return out;
}

// ------------------------------------------------------------------ Fühlerwerte
// Filter je Fühler (Rohwerte in °C). Verworfen werden:
//  - nicht endliche Werte und Werte außerhalb -55..125 °C
//  - 85,0 / 0,0 / -127,0 (Einschaltwert, Null-Scratchpad, Fehlercode), außer die letzte gültige
//    Messung lag bereits in der Nähe (echte 85 °C beim Aufheizen, echtes Eiswasser)
//  - Sprünge > 15 K gegenüber der letzten gültigen Messung, bis ein zweiter Wert sie bestätigt
class SensorFilter
{
public:
    static constexpr float kNearK = 2.0f;
    static constexpr float kJumpK = 15.0f;
    static constexpr float kConfirmK = 1.0f;

    bool accept(float rawC)
    {
        if (!std::isfinite(rawC) || rawC < -55.0f || rawC > 125.0f)
            return false;
        bool special = rawC == 85.0f || rawC == 0.0f || rawC == -127.0f;
        if (special && !(std::isfinite(lastGood) && std::fabs(lastGood - rawC) <= kNearK))
        {
            return false;
        }
        if (std::isfinite(lastGood) && std::fabs(rawC - lastGood) > kJumpK)
        {
            // großer Sprung: nur übernehmen, wenn der nächste Wert ihn bestätigt
            if (std::isfinite(jumpCandidate) && std::fabs(rawC - jumpCandidate) <= kConfirmK)
            {
                jumpCandidate = NAN;
                lastGood = rawC;
                return true;
            }
            jumpCandidate = rawC;
            return false;
        }
        jumpCandidate = NAN;
        lastGood = rawC;
        return true;
    }

    void reset()
    {
        lastGood = NAN;
        jumpCandidate = NAN;
    }

    float lastGoodC() const { return lastGood; }

private:
    float lastGood = NAN;
    float jumpCandidate = NAN;
};

// ------------------------------------------------------------------ Kompensation (in °C)
constexpr float kMaxOffsetK = 10.0f;
constexpr float kMinFactor = 0.8f;
constexpr float kMaxFactor = 1.2f;

inline float clampOffset(float k)
{
    if (!std::isfinite(k))
        return 0.0f;
    return std::clamp(k, -kMaxOffsetK, kMaxOffsetK);
}

inline float clampFactor(float f)
{
    if (!std::isfinite(f) || f == 0.0f)
        return 1.0f; // 0 = alter Standard für "keine Kompensation"
    return std::clamp(f, kMinFactor, kMaxFactor);
}

inline bool offsetValid(float k) { return std::isfinite(k) && std::fabs(k) <= kMaxOffsetK; }
inline bool factorValid(float f) { return f == 0.0f || (std::isfinite(f) && f >= kMinFactor && f <= kMaxFactor); }

inline float compensate(float rawC, float offsetK, float factor)
{
    return (rawC + clampOffset(offsetK)) * clampFactor(factor);
}

// ------------------------------------------------------------------ mehrere Steuerfühler
// Weichen die Steuerfühler länger als kHoldUs um mehr als kMaxSpreadK voneinander ab, liegt
// vermutlich einer außerhalb des Kessels oder am Heizelement.
class SpreadMonitor
{
public:
    static constexpr float kMaxSpreadK = 10.0f;
    static constexpr int64_t kHoldUs = 120LL * 1000000;

    // true = Fehler
    bool check(int64_t nowUs, float spreadK)
    {
        if (!std::isfinite(spreadK) || spreadK <= kMaxSpreadK)
        {
            sinceUs = -1;
            return false;
        }
        if (sinceUs < 0)
        {
            sinceUs = nowUs;
            return false;
        }
        return nowUs - sinceUs >= kHoldUs;
    }

    void reset() { sinceUs = -1; }

private:
    int64_t sinceUs = -1;
};

// ------------------------------------------------------------------ Übertemperatur
// Flüssigkeit kann nicht nennenswert über den Siedepunkt steigen. Höher heißt: Kessel trocken,
// Fühler am Heizelement oder Kompensation falsch. Absolut höchstens 110 °C.
inline float overTemperatureLimitC(float boilC)
{
    if (!std::isfinite(boilC))
        boilC = 100.0f;
    return std::min(110.0f, boilC + 8.0f);
}

// ------------------------------------------------------------------ Relais-Mindestschaltzeit
// Regelungsbedingtes Umschalten erst, wenn der Ausgang mindestens minUs im aktuellen Zustand war
// (Relais/Schütze: kurze Pulse und Prellen bei Sollwertwechseln). Gilt NUR für die Regelung;
// Sicherheitsabschaltungen (outputLoop-Freigabe, Stop, Störung) schalten sofort.
// lastSwitchUs < 0: noch nie geschaltet -> sofort erlaubt.
inline bool switchAllowed(bool current, bool wanted, int64_t nowUs, int64_t lastSwitchUs, int64_t minUs)
{
    if (current == wanted)
        return false;
    if (minUs <= 0 || lastSwitchUs < 0)
        return true;
    return nowUs - lastSwitchUs >= minUs;
}

} // namespace safety

#endif
