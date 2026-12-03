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

        return jStep;
    }

    void from_json(const json &jsonData)
    {
        this->index = jsonData.at("index").get<int>();
        this->name = jsonutil::optString(jsonData, "name", "");
        this->temperature = jsonData.at("temperature").get<float>();
        this->stepTime = jsonData.at("stepTime").get<int>();
        this->time = jsonData.at("time").get<int>();
        this->extendStepTimeIfNeeded = jsonutil::optBool(jsonData, "extendStepTimeIfNeeded", false);
        this->allowBoost = jsonutil::optBool(jsonData, "allowBoost", false);
    }

protected:
private:
};

#endif
