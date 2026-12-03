/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 */
#include "esp_log.h"
#include "driver/gpio.h"

#include "hal/efuse_hal.h"

#include "wifi-connect.h"
#include "brew-engine.h"
#include "settings-manager.h"

#if CONFIG_GF_BLE_ENABLED
#include "grainfather-ble.h"
#endif

using std::cout;
using std::endl;
using std::runtime_error;

#ifndef CONFIG_ONEWIRE
#define CONFIG_ONEWIRE 17
#endif

#ifndef CONFIG_DISPLAY_SCL
#define CONFIG_DISPLAY_SCL 22
#endif

#ifndef CONFIG_DISPLAY_SDA
#define CONFIG_DISPLAY_SDA 21
#endif

#define OneWire_IO (gpio_num_t) CONFIG_ONEWIRE /* gpio number for one wire */
#define DisplaySCL_IO (gpio_num_t) CONFIG_DISPLAY_SCL /* gpio number for display SCL */
#define DisplaySDA_IO (gpio_num_t) CONFIG_DISPLAY_SDA /* gpio number for display SDA */
#define Heat1_IO (gpio_num_t) CONFIG_HEAT1     /* gpio number for heater 1  */
#define Heat2_IO (gpio_num_t) CONFIG_HEAT2     /* gpio number for heater 2 */
#define Stir_IO (gpio_num_t) CONFIG_STIR       /* gpio number for stir */
#define MQTT_URI CONFIG_MQTT_URI

WiFiConnect *wifiConnector;
string MacAddress;

BrewEngine *brewEngine;
SettingsManager *settingsManager;

static const char *TAG = "Main";

#if CONFIG_GF_BLE_ENABLED
// Adapter: Grainfather-G30-Protokoll -> BrewEngine
class EngineHardware : public gf::BrewHardware
{
public:
    explicit EngineHardware(BrewEngine *engine) : engine(engine) {}

    float temperatureC() override { return engine->GetTemperatureC(); }

    int heatPercent() override { return engine->GetOutputPercent(); }

    void apply(const gf::Outputs &o) override
    {
        ExternalControl c;
        c.heat = o.heat;
        c.targetC = o.setPointC;
        c.boil = o.boil;
        if (o.manualPowerMode)
        {
            c.powerPercent = (uint8_t)std::min<int>(o.manualPowerPercent, 100);
        }
        c.pump = o.pump;
        c.session = o.sessionActive;
        c.boilTempC = o.boilTempC;
        c.delayedStart = o.delayedStart;
        engine->SetExternalControl(c);
    }

    bool consumeStopRequest() override { return engine->ConsumeExternalStopRequest(); }
    bool consumeAbortRequest() override { return engine->ConsumeExternalAbortRequest(); }
    void connectionChanged(int connections) override { engine->ExternalConnectionChanged(connections); }

    void alarm(gf::Alarm a) override
    {
        switch (a)
        {
        case gf::Alarm::BoilReached:
        case gf::Alarm::TimerEnded:
            engine->Beep(2);
            break;
        default:
            engine->Beep(1);
            break;
        }
    }

private:
    BrewEngine *engine;
};
#endif

/* Inside .cpp file, app_main function must be declared with C linkage */
extern "C" void app_main(void)
{
    cout << "BrewEngine booting up!" << endl;

    try
    {
        // We get the mac address from the efuse, this is our unique idenfitier
        uint8_t macArray[6];
        char macChars[18] = {0};
        efuse_hal_get_mac(macArray);
        sprintf(macChars, "%X:%X:%X:%X:%X:%X", macArray[0], macArray[1], macArray[2], macArray[3], macArray[4], macArray[5]);
        string macAddress = macChars;
        ESP_LOGI(TAG, "MacAddress: %s", macChars);

        // Our settings manager is helper for the nvs_get/write
        settingsManager = new SettingsManager();
        settingsManager->Init();

        // BrewEngine is the main component to regulate all brewing stuff
        // Ausgänge zuerst in den sicheren Zustand setzen (früher erst nach bis zu 30 s WLAN-Verbindungsaufbau)
        brewEngine = new BrewEngine(settingsManager);
        brewEngine->InitOutputs();

        // WifiConnect is a helper that connects to wifi or starts a wifi ap
        wifiConnector = new WiFiConnect(settingsManager);
        wifiConnector->Connect();

        // We use the webinterface of our app to save the wifi settings, so we need to pipe the get/save functions through
        auto fpGetSettingsJson = std::bind(&WiFiConnect::GetSettingsJson, wifiConnector);
        auto fpSaveSettingsJson = std::bind(&WiFiConnect::SaveSettingsJson, wifiConnector, std::placeholders::_1);
        auto fpScanJson = std::bind(&WiFiConnect::Scan, wifiConnector);

        brewEngine->Hostname = wifiConnector->Hostname;
        brewEngine->GetWifiSettingsJson = fpGetSettingsJson;
        brewEngine->SaveWifiSettingsJson = fpSaveSettingsJson;
        brewEngine->ScanWifiJson = fpScanJson;
        brewEngine->IsApPasswordPublic = []()
        { return wifiConnector->ApPasswordIsPublic(); };
#if CONFIG_GF_BLE_ENABLED
        // Callbacks vor Init() setzen: Init startet die Tasks, die sie lesen (kein Data Race)
        brewEngine->PressSetCallback = []()
        { gf::GrainfatherBle::Instance().PressSet(); };
        brewEngine->ExternalStatusText = []() -> string
        {
            auto st = gf::GrainfatherBle::Instance().Status();
            if (!st.sessionActive && st.connections == 0)
            {
                return "";
            }
            return string(st.connections > 0 ? "App " : "App- ") + st.phase;
        };
        brewEngine->ExternalStatusJson = []() -> json
        {
            auto st = gf::GrainfatherBle::Instance().Status();
            return json{{"enabled", st.enabled},
                        {"connections", st.connections},
                        {"sessionActive", st.sessionActive},
                        {"interactionCode", st.interactionCode},
                        {"phase", st.phase},
                        {"taskStackFreeMin", st.taskStackFreeMin}};
        };
#endif
        brewEngine->Init();

#if CONFIG_GF_BLE_ENABLED
        // Grainfather-App-Anbindung (G30-Protokoll über BLE)
        static EngineHardware engineHardware(brewEngine);
        if (!gf::GrainfatherBle::Instance().Start(&engineHardware, CONFIG_GF_BLE_NAME))
        {
            ESP_LOGE(TAG, "Grainfather BLE could not be started");
        }
#endif


        ESP_LOGI(TAG, "BrewEngine booted");
    }
    catch (const std::exception &e)
    {
        cout << "Exception caught: " << e.what() << endl;
    }

    cout << "app_main done" << endl;
}
