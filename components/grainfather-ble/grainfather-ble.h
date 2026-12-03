/*
 * Grainfather-BLE: stellt die Brausteuerung als Grainfather-G30-Controller dar,
 * sodass die offizielle Grainfather-App (Android/iOS) sie steuern kann.
 *
 * Architektur:
 *   NimBLE-Host-Task --(Befehle)--> Queue --> gf-Task (G30Controller, 1-s-Takt)
 *   gf-Task --(Stellgrößen)--> BrewHardware (Adapter zur BrewEngine)
 *   gf-Task --(Status/One-Offs)--> Notify an alle abonnierten Verbindungen
 * Der G30Controller wird ausschließlich im gf-Task benutzt (keine Locks nötig).
 */
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "gf_g30.h"

namespace gf
{

// Adapter zur echten Hardware. Alle Methoden werden aus dem gf-Task aufgerufen.
class BrewHardware
{
public:
    virtual ~BrewHardware() = default;
    virtual float temperatureC() = 0;          // gemittelte Ist-Temperatur, NaN wenn ungültig
    virtual int heatPercent() = 0;             // aktuelle Heizleistung 0..100
    virtual void apply(const Outputs &o) = 0;  // Stellgrößen übernehmen
    virtual void alarm(Alarm a) = 0;           // Summer o. ä.
    // true, wenn die Hardware lokal gestoppt wurde und die Heizung im Kern aus sein soll
    virtual bool consumeStopRequest() { return false; }
    // true nach einem lokalen Stopp (Web, Taster, Schutzabschaltung): Session im Kern beenden
    virtual bool consumeAbortRequest() { return false; }
    // Zahl der verbundenen Apps hat sich geändert (aus dem gf-Task, nicht aus dem BLE-Callback)
    virtual void connectionChanged(int connections) { (void)connections; }
};

struct BleStatus
{
    bool enabled = false;
    int connections = 0;
    bool sessionActive = false;
    int interactionCode = 0;
    std::string phase = "manual";
    uint32_t taskStackFreeMin = 0; // Bytes, minimal freier Stack des gf-Tasks
};

class GrainfatherBle
{
public:
    // name: Advertising-Name; die App filtert unter Android exakt auf "Grain"
    bool Start(BrewHardware *hardware, const std::string &name = "Grain");

    // SET-Taste am Gerät (z. B. Hardware-Taster), threadsicher
    void PressSet();

    BleStatus Status();

    static GrainfatherBle &Instance();

private:
    GrainfatherBle() = default;
    static void task(void *arg);
    void taskLoop();
    void sendLine(const std::string &line);

    BrewHardware *hardware = nullptr;
    std::mutex statusMutex;
    BleStatus status;
    std::atomic<bool> setPressed{false};
};

} // namespace gf
