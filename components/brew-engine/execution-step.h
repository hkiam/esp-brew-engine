#ifndef _ExecutionStep_H_
#define _ExecutionStep_H_

#include <chrono>
#include "nlohmann_json.hpp"

using namespace std;
using namespace std::chrono;
using json = nlohmann::json;

class ExecutionStep
{
public:
    system_clock::time_point time;
    float temperature;
    bool extendIfNeeded = false;
    bool allowBoost = false;
    bool cooling = false;      // Ziel liegt unter der vorherigen Temperatur: Überzeit wartet nach unten
    int mashStepIndex = -1;    // zugehörige Rast (Index in schedule->steps), -1 = Startpunkt
    string name;               // Name der Rast (für Anzeige)
    bool hold = false;         // Haltezeit (sonst Rampe/Aufheizen)
    bool confirmAfter = false; // nach Erreichen dieses Punkts Temperatur halten und auf Bestätigung warten
    string confirmKind;        // "start" (Einmaischen) oder "end" (Rastende)
    bool settle = false;       // Richtung (heizen/abkühlen) erst bei Fälligkeit bestimmen
    int resumeHoldSeconds = -1; // Wiederaufheizen nach Neustart in der Haltezeit: Resthaltezeit

    json to_json()
    {
        auto seconds = std::chrono::duration_cast<std::chrono::seconds>(this->time.time_since_epoch()).count();

        json jStep;
        jStep["temperature"] = this->temperature;
        jStep["time"] = seconds;
        jStep["extendIfNeeded"] = this->extendIfNeeded;
        jStep["allowBoost"] = this->allowBoost;
        jStep["cooling"] = this->cooling;
        jStep["mashStep"] = this->mashStepIndex;
        jStep["name"] = this->name;
        jStep["hold"] = this->hold;
        jStep["confirm"] = this->confirmAfter;

        return jStep;
    };

protected:
private:
};

#endif /* _ExecutionStep_H_ */