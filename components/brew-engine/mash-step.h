#ifndef _MashStep_H_
#define _MashStep_H_

#include "nlohmann_json.hpp"
#include "json-util.h"
using namespace std;
using json = nlohmann::json;

class MashStep
{
public:
    uint index;
    string name;
    float temperature; // früher int: keine Rasten wie 63,5 °C möglich
    int stepTime;
    int time;
    bool extendStepTimeIfNeeded; // if true, we extend the step time untit we reach our temperatue
    bool allowBoost;             // if true, we allow boost mode for this step
    bool waitForConfirm = false; // Ziel (bzw. strikeTemp) halten und auf Bestätigung warten (z. B. Malz eingemaischt)
    float strikeTemp = 0;        // 0 = keine; mit waitForConfirm zuerst auf diese Temperatur heizen
    bool confirmAtEnd = false;   // nach der Haltezeit Temperatur halten bis zur Bestätigung (z. B. Läutern)
    string pump = "keep";        // keep, on, off: Pumpe/Rührwerk zu Beginn der Rast

    json to_json()
    {

        json jStep;
        jStep["index"] = this->index;
        jStep["name"] = this->name;
        jStep["temperature"] = this->temperature;
        jStep["stepTime"] = this->stepTime;
        jStep["time"] = this->time;
        jStep["extendStepTimeIfNeeded"] = this->extendStepTimeIfNeeded;
        jStep["allowBoost"] = this->allowBoost;
        jStep["waitForConfirm"] = this->waitForConfirm;
        jStep["strikeTemp"] = this->strikeTemp;
        jStep["confirmAtEnd"] = this->confirmAtEnd;
        jStep["pump"] = this->pump;

        return jStep;
    }

    void from_json(const json &jsonData)
    {
        this->index = jsonutil::numberAt<int>(jsonData, "index");
        this->name = jsonutil::optString(jsonData, "name", "");
        this->temperature = jsonData.at("temperature").get<float>();
        this->stepTime = jsonutil::numberAt<int>(jsonData, "stepTime");
        this->time = jsonutil::numberAt<int>(jsonData, "time");
        this->extendStepTimeIfNeeded = jsonutil::optBool(jsonData, "extendStepTimeIfNeeded", false);
        this->allowBoost = jsonutil::optBool(jsonData, "allowBoost", false);
        this->waitForConfirm = jsonutil::optBool(jsonData, "waitForConfirm", false);
        this->strikeTemp = jsonutil::optNumber<float>(jsonData, "strikeTemp", 0.0f);
        this->confirmAtEnd = jsonutil::optBool(jsonData, "confirmAtEnd", false);
        this->pump = jsonutil::optString(jsonData, "pump", "keep");
        if (this->pump != "on" && this->pump != "off")
        {
            this->pump = "keep";
        }
    }

protected:
private:
};

#endif
