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
    string nextSchedule;    // optional: Plan, der nach diesem zur Auswahl vorgeschlagen wird (z. B. Kochen nach dem Maischen)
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
        jSchedule["nextSchedule"] = this->nextSchedule;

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
        this->nextSchedule = jsonutil::optString(jsonData, "nextSchedule", "");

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
        // stabil nach Bezug und Zeit sortieren (die Ausführungszeit wird beim Laden berechnet)
        stable_sort(this->notifications.begin(), this->notifications.end(), [](Notification *n1, Notification *n2)
                    {
                        auto key = [](Notification *n)
                        { return n->ref == "start" ? -1 : n->stepIndex; };
                        if (key(n1) != key(n2))
                            return key(n1) < key(n2);
                        if (n1->ref != n2->ref)
                            return n1->ref < n2->ref;
                        return n1->ref == "stepEnd" ? n1->timeFromStart > n2->timeFromStart : n1->timeFromStart < n2->timeFromStart; });
    }

protected:
private:
};

#endif
