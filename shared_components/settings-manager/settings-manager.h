/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 */
#ifndef INCLUDE_SETTINGSMANAGER_H
#define INCLUDE_SETTINGSMANAGER_H

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include "esp_log.h"

#include <vector>
#include <atomic>

#include "nvs_flash.h"
#include "nvs.h"
#include "nvs_handle.hpp"

using namespace std;

class SettingsManager
{
private:
    nvs_handle_t nvsHandle = 0; // war ein nicht initialisierter Zeiger -> Speicherkorruption
    bool opened = false;
    void commit();
    void writeFailed(const string &name, esp_err_t err);

public:
    SettingsManager(); // constructor
    void Init();
    void FactoryReset();

    bool IsOpen() const { return this->opened; }
    // Schlüssel vorhanden? Liest ohne (anders als Read) einen Standardwert zu schreiben.
    bool Exists(const string &name);
    void Erase(const string &name);

    // maby an option for the future, atm it just seems to make it more complex
    // template <typename T>
    // T *Read(const string &name, T *defaultValue);

    // we only implemented the types we use atm, might me needed to add more in the future
    string Read(const string &name, const string &defaultValue);
    vector<uint8_t> Read(const string &name, const vector<uint8_t> &defaultValue);
    bool Read(const string &name, bool defaultValue);
    uint8_t Read(const string &name, uint8_t defaultValue);
    int8_t Read(const string &name, int8_t defaultValue);
    uint16_t Read(const string &name, uint16_t defaultValue);

    void Write(const string &name, const string &value);
    void Write(const string &name, const vector<uint8_t> &value);
    void Write(const string &name, bool value);
    void Write(const string &name, uint8_t value);
    void Write(const string &name, int8_t value);
    void Write(const string &name, uint16_t value);

    string Namespace = "Settings";
    std::atomic<uint32_t> WriteErrors{0}; // fehlgeschlagene Schreibvorgänge (NVS voll/defekt)
};

#endif /* INCLUDE_SETTINGSMANAGER_H */
