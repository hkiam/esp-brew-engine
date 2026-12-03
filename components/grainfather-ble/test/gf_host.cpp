// Host-Harness für den G30-Kern: spricht dasselbe JSON-Zeilen-Pipe-Protokoll wie der
// Python-Simulator (python -m gfsim pipe --period 0), damit der Cross-Check gegen den
// Original-App-Code (simulator/crosscheck/crosscheck.mjs) auch die Firmware-Logik prüft.
//   stdin : {"write":"<ascii>"} | {"tick":<s>} | {"status":true}
//   stdout: {"notify":"<hex>"}
// Bauen: c++ -std=c++20 -I.. gf_host.cpp ../gf_g30.cpp -o gf_host
#include "gf_g30.h"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <string>

namespace
{
void notify(const std::string &line)
{
    static const char *hex = "0123456789abcdef";
    std::string out;
    for (unsigned char c : line)
    {
        out.push_back(hex[c >> 4]);
        out.push_back(hex[c & 15]);
    }
    std::cout << "{\"notify\": \"" << out << "\"}\n";
    std::cout.flush();
}

// Minimaler Extraktor für {"key": "string"} bzw. {"key": number}
bool getString(const std::string &msg, const std::string &key, std::string &out)
{
    auto p = msg.find("\"" + key + "\"");
    if (p == std::string::npos)
        return false;
    p = msg.find('"', msg.find(':', p) + 1);
    out.clear();
    for (++p; p < msg.size() && msg[p] != '"'; ++p)
    {
        if (msg[p] == '\\' && p + 1 < msg.size())
            ++p;
        out.push_back(msg[p]);
    }
    return true;
}

bool getNumber(const std::string &msg, const std::string &key, double &out)
{
    auto p = msg.find("\"" + key + "\"");
    if (p == std::string::npos)
        return false;
    out = std::stod(msg.substr(msg.find(':', p) + 1));
    return true;
}
} // namespace

int main()
{
    gf::G30Controller ctl(notify);
    float temp = 18.0f; // einfaches Wärmemodell wie im Python-Simulator
    const float heatRate = 1.5f / 60.0f, coolRate = 0.15f / 60.0f, ambient = 18.0f;

    std::string line;
    while (std::getline(std::cin, line))
    {
        std::string s;
        double n;
        if (getString(line, "write", s))
            ctl.write(s);
        if (getNumber(line, "tick", n))
        {
            // in 1-s-Schritten, damit Rampen/Timer wie auf der Hardware laufen
            for (double left = n; left > 0; left -= 1.0)
            {
                float dt = (float)std::min(1.0, left);
                auto o = ctl.outputs();
                float target = std::min(o.setPointC, ctl.boilTempC());
                if (o.heat && temp < target)
                    temp = std::min(target, temp + heatRate * dt);
                else if (temp > (o.heat ? target : ambient))
                    temp = std::max(o.heat ? target : ambient, temp - coolRate * dt);
                ctl.tick(dt, temp);
            }
        }
        if (line.find("\"status\"") != std::string::npos)
        {
            ctl.tick(0, temp);
            for (auto &l : ctl.statusLines())
                notify(l);
        }
    }
    return 0;
}
