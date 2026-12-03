/*
 * Hilfsfunktionen für optionale JSON-Felder.
 * operator[] auf ein konstantes json mit fehlendem Schlüssel ist in nlohmann::json nicht erlaubt
 * (früher Assert-Abbruch, jetzt Exception). Optionale Felder daher immer über diese Helfer lesen,
 * Pflichtfelder über .at() (wirft json::out_of_range, wird vom Aufrufer abgefangen).
 */
#ifndef _JSON_UTIL_H_
#define _JSON_UTIL_H_

#include <string>
#include "nlohmann_json.hpp"

namespace jsonutil
{
inline bool optBool(const nlohmann::json &j, const char *key, bool def)
{
    auto it = j.find(key);
    return (it != j.end() && it->is_boolean()) ? it->get<bool>() : def;
}

template <typename T>
inline T optNumber(const nlohmann::json &j, const char *key, T def)
{
    auto it = j.find(key);
    return (it != j.end() && it->is_number()) ? it->get<T>() : def;
}

inline std::string optString(const nlohmann::json &j, const char *key, const std::string &def)
{
    auto it = j.find(key);
    return (it != j.end() && it->is_string()) ? it->get<std::string>() : def;
}
} // namespace jsonutil

#endif
