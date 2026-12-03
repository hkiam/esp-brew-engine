#ifndef _MashSchedule_H_
#define _MashSchedule_H_

#include <deque>
#include "nlohmann_json.hpp"
#include "json-util.h"
#include "mash-step.h"
#include "notification.h"

using namespace std;
using json = nlohmann::json;

class MashSchedule
{
public:
    string name;
    bool boil = false;      // if true boil else mash
    bool temporary = false; // will not be saved to flash
    std::deque<MashStep *> steps;
    std::deque<Notification *> notifications;

    MashSchedule() = default;
    MashSchedule(const MashSchedule &) = delete;
    MashSchedule &operator=(const MashSchedule &) = delete;
    ~MashSchedule()
    {
        for (auto step : this->steps)
            delete step;
        for (auto notification : this->notifications)
            delete notification;
    }

    json to_json()
    {
        this->sort_steps();
        this->sort_notifications();

        json jSchedule;
        jSchedule["name"] = this->name;
        jSchedule["boil"] = this->boil;
        jSchedule["temporary"] = this->temporary;

        json jSteps = json::array({});

        for (auto const &step : this->steps)
        {
            json jStep = step->to_json();
            jSteps.push_back(jStep);
        }

        jSchedule["steps"] = jSteps;

        json jNotifications = json::array({});
        for (auto const &notification : this->notifications)
        {
            json jNotification = notification->to_json();
            jNotifications.push_back(jNotification);
        }

        jSchedule["notifications"] = jNotifications;

        return jSchedule;
    };

    void from_json(const json &jsonData)
    {
        this->name = jsonData.at("name").get<string>();
        this->boil = jsonutil::optBool(jsonData, "boil", false);           // ältere Programme ohne "boil"
        this->temporary = jsonutil::optBool(jsonData, "temporary", false);

        auto steps = jsonData.find("steps");
        if (steps != jsonData.end() && steps->is_array())
        {
            for (const auto &jStep : *steps)
            {
                auto step = new MashStep();
                try
                {
                    step->from_json(jStep);
                }
                catch (...)
                {
                    delete step;
                    throw;
                }
                this->steps.push_back(step);
            }
        }

        auto notifications = jsonData.find("notifications");
        if (notifications != jsonData.end() && notifications->is_array())
        {
            for (const auto &jNotification : *notifications)
            {
                auto notification = new Notification();
                try
                {
                    notification->from_json(jNotification);
                }
                catch (...)
                {
                    delete notification;
                    throw;
                }
                this->notifications.push_back(notification);
            }
        }
    };

    void sort_steps()
    {
        // sort our steps by index
        sort(this->steps.begin(), this->steps.end(), [](MashStep *s1, MashStep *s2)
             { return (s1->index < s2->index); });
    }

    void sort_notifications()
    {
        // sort our notifications by time
        sort(this->notifications.begin(), this->notifications.end(), [](Notification *n1, Notification *n2)
             { return (n1->timeFromStart < n2->timeFromStart); });
    }

protected:
private:
};

#endif
