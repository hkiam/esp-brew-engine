/*
 * Hilfsfunktionen für optionale JSON-Felder.
 * operator[] auf ein konstantes json mit fehlendem Schlüssel ist in nlohmann::json nicht erlaubt
 * (früher Assert-Abbruch, jetzt Exception). Optionale Felder daher immer über diese Helfer lesen,
 * Pflichtfelder über .at() (wirft json::out_of_range, wird vom Aufrufer abgefangen).
 */
#ifndef _JSON_UTIL_H_
#define _JSON_UTIL_H_

#include <cmath>
#include <limits>
#include <stdexcept>
#include <string>
#include <type_traits>
#include "nlohmann_json.hpp"

namespace jsonutil
{
// Verschachtelungstiefe eines JSON-Texts ohne Parsen prüfen (Klammern außerhalb von Strings).
// Hintergrund: Kopieren eines json-Werts ist in nlohmann::json rekursiv; ein Request mit tausenden
// Ebenen sprengte den Stack des HTTP-Tasks (Neustart mitten im Sud), auch ohne PIN.
inline bool depthOk(const std::string &text, int maxDepth)
{
    int depth = 0;
    bool inString = false, escaped = false;
    for (char c : text)
    {
        if (inString)
        {
            if (escaped)
                escaped = false;
            else if (c == '\\')
                escaped = true;
            else if (c == '"')
                inString = false;
            continue;
        }
        if (c == '"')
            inString = true;
        else if (c == '{' || c == '[')
        {
            if (++depth > maxDepth)
                return false;
        }
        else if (c == '}' || c == ']')
            depth--;
    }
    return true;
}

inline bool optBool(const nlohmann::json &j, const char *key, bool def)
{
    auto it = j.find(key);
    return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
}

// Zahl in den Zieltyp wandeln: erst als double prüfen (früher: get<int> auf 1e12 = undefiniertes
// Verhalten, uint16_t aus 100000 wurde 34464). Außerhalb des Bereichs: Ausnahme (Aufrufer meldet INVALID).
template <typename T>
inline T toNumber(const nlohmann::json &v, const char *key)
{
    double d = v.get<double>();
    if constexpr (std::is_integral_v<T>)
    {
        if (!std::isfinite(d) || d < (double)std::numeric_limits<T>::min() || d > (double)std::numeric_limits<T>::max())
            throw std::out_of_range(std::string(key) + " out of range");
        return (T)d;
    }
    else
    {
        if (!std::isfinite(d))
            throw std::out_of_range(std::string(key) + " out of range");
        return (T)d;
    }
}

template <typename T>
inline T optNumber(const nlohmann::json &j, const char *key, T def)
{
    auto it = j.find(key);
    return (it != j.end() && it->is_number()) ? toNumber<T>(*it, key) : def;
}

// Pflichtfeld als Zahl (wirft bei fehlendem Feld, falschem Typ oder Bereich)
template <typename T>
inline T numberAt(const nlohmann::json &j, const char *key)
{
    const auto &v = j.at(key);
    if (!v.is_number())
        throw std::invalid_argument(std::string(key) + " must be a number");
    return toNumber<T>(v, key);
}

inline std::string optString(const nlohmann::json &j, const char *key, const std::string &def)
{
    auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
}
} // namespace jsonutil

#endif
