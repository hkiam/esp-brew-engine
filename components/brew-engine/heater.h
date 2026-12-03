#ifndef _Heater_H_
#define _Heater_H_

#include "nlohmann_json.hpp"
#include "json-util.h"

using namespace std;
using json = nlohmann::json;

class Heater
{
public:
    uint8_t id;
    string name;
    uint8_t preference;
    gpio_num_t pinNr;
    uint16_t watt;
    bool useForMash;
    bool useForBoil;
    uint8_t burnTime = 0;  // runtime burn Time flag, doesn't go to json, in %
    bool burn = false;     // runtime burn flag true means burn now
    bool offInWindow = false; // runtime: in diesem Schaltfenster bereits abgeschaltet (max. ein Ein-Puls je Fenster)
    int64_t lastSwitchUs = -1; // runtime: letzter regelungsbedingter Schaltzeitpunkt (Mindestschaltzeit)
    bool enabled = false;  // runtime flag to make it easyer to filter in loops, is set based on mode and mash/boil

    json to_json()
    {
        json jHeater;
        jHeater["id"] = this->id;
        jHeater["name"] = this->name;
        jHeater["preference"] = this->preference;
        jHeater["pinNr"] = this->pinNr;
        jHeater["watt"] = this->watt;
        jHeater["useForMash"] = this->useForMash;
        jHeater["useForBoil"] = this->useForBoil;

        return jHeater;
    };

    void from_json(const json &jsonData)
    {
        this->id = jsonutil::numberAt<uint8_t>(jsonData, "id");
        this->name = jsonutil::optString(jsonData, "name", "");
        this->preference = jsonutil::optNumber<uint8_t>(jsonData, "preference", 0);
        this->pinNr = (gpio_num_t)jsonutil::numberAt<uint8_t>(jsonData, "pinNr");
        this->watt = jsonutil::optNumber<uint16_t>(jsonData, "watt", 0);
        this->useForMash = jsonutil::optBool(jsonData, "useForMash", true);
        this->useForBoil = jsonutil::optBool(jsonData, "useForBoil", true);

        this->burnTime = 0;
        this->burn = false;
        this->lastSwitchUs = -1;
        this->enabled = false;
    };

protected:
private:
};

#endif /* _Heater_H_ */