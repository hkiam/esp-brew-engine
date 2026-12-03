#ifndef _TemperatureSensor_H_
#define _TemperatureSensor_H_

#include "nlohmann_json.hpp"
#include "json-util.h"
#include "safety.h"

using namespace std;
using json = nlohmann::json;

class TemperatureSensor
{
public:
    uint64_t id;
    string name;
    string color;
    bool show;
    bool useForControl;
    bool connected;
    float compensateAbsolute;
    float compensateRelative;
    float lastTemp = 0;
    ds18b20_device_handle_t handle = NULL;
    uint8_t failCount = 0; // aufeinanderfolgende Lesefehler (Laufzeit)
    float lastRawC = NAN;  // letzter gültiger Rohwert des DS18B20 in °C
    safety::SensorFilter filter; // verwirft 85/0/-127 und unbestätigte Sprünge

    json to_json()
    {
        json jSensor;
        jSensor["id"] = to_string(this->id); // js doesn't support uint64_t, so we convert to string
        jSensor["name"] = this->name;
        jSensor["color"] = this->color;
        jSensor["show"] = this->show;
        jSensor["useForControl"] = this->useForControl;
        jSensor["connected"] = this->connected;
        jSensor["compensateAbsolute"] = this->compensateAbsolute;
        jSensor["compensateRelative"] = this->compensateRelative;
        jSensor["lastTemp"] = std::round(this->lastTemp * 10) / 10.0; // 0.1 für die Anzeige
        jSensor["rawTemp"] = std::isfinite(this->lastRawC) ? json(std::round(this->lastRawC * 100) / 100.0) : json(nullptr); // °C, unkompensiert

        return jSensor;
    };

    void from_json(const json &jsonData)
    {
        string stringId = jsonData.at("id").get<string>(); // js doesn't support uint64_t, so we convert it from string
        uint64_t sensorId = std::stoull(stringId);

        this->id = sensorId;
        this->name = jsonutil::optString(jsonData, "name", "");
        this->color = jsonutil::optString(jsonData, "color", "#ffffff");
        this->show = jsonutil::optBool(jsonData, "show", true);
        this->useForControl = jsonutil::optBool(jsonData, "useForControl", true);
        // früher nur bei Gleitkommawerten übernommen: ganzzahlige Eingaben (z. B. 1) gingen verloren
        this->compensateAbsolute = jsonutil::optNumber<float>(jsonData, "compensateAbsolute", 0.0f);
        this->compensateRelative = jsonutil::optNumber<float>(jsonData, "compensateRelative", 1.0f);
        // begrenzen: ein Tippfehler (z. B. Faktor 10) darf die Messung nicht unbrauchbar machen
        this->compensateAbsolute = safety::clampOffset(this->compensateAbsolute);
        this->compensateRelative = safety::clampFactor(this->compensateRelative);

        // will be set by detection
        this->connected = false;
    };

protected:
private:
};

#endif /* _TemperatureSensor_H_ */