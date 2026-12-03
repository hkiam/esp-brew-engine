#ifndef _Notification_H_
#define _Notification_H_

#include <chrono>
#include "nlohmann_json.hpp"
#include "json-util.h"

using namespace std;
using namespace std::chrono;
using json = nlohmann::json;

class Notification
{
public:
    string name;
    string message;
    int timeFromStart;
    system_clock::time_point timePoint;
    bool buzzer = true;
    bool done = false;

    json to_json()
    {
        int seconds = 0;
        if (this->timePoint.time_since_epoch() != decltype(this->timePoint)::duration::zero())
        {
            seconds = std::chrono::duration_cast<std::chrono::seconds>(this->timePoint.time_since_epoch()).count();
        }

        json jNotification;
        jNotification["name"] = this->name;
        jNotification["message"] = this->message;
        jNotification["timeFromStart"] = this->timeFromStart;
        jNotification["timePoint"] = seconds;
        jNotification["buzzer"] = this->buzzer;
        jNotification["done"] = this->done;

        return jNotification;
    }

    void from_json(const json &jsonData)
    {
        this->name = jsonutil::optString(jsonData, "name", "");
        this->timeFromStart = jsonData.at("timeFromStart").get<int>();
        this->buzzer = jsonutil::optBool(jsonData, "buzzer", true);
        this->done = false; // this can never come from json, always from control loop
        this->message = jsonutil::optString(jsonData, "message", this->message);
    }

protected:
private:
};

#endif
