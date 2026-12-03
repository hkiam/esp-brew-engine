/*
 * esp-brew-engine
 * Copyright (C) Dekien Jeroen 2024
 *
 * Überarbeitet: eigener NVS-Handle statt nicht initialisiertem Zeiger, nvs_commit nach
 * jedem Schreiben, keine Stack-VLAs/Lecks mehr, Lesefehler überschreiben keine Werte.
 */
#include "settings-manager.h"

using namespace std;

static const char *TAG = "SettingsManager";

SettingsManager::SettingsManager()
{
    ESP_LOGI(TAG, "SettingsManager Construct");
}

void SettingsManager::Init()
{
    ESP_LOGI(TAG, "NVS partition Init: Start");
    esp_err_t partInit = nvs_flash_init();
    if (partInit == ESP_ERR_NVS_NO_FREE_PAGES || partInit == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_LOGW(TAG, "NVS partition was truncated and needs to be erased");
        ESP_ERROR_CHECK(nvs_flash_erase());
        partInit = nvs_flash_init();
    }
    if (partInit != ESP_OK)
    {
        ESP_LOGE(TAG, "NVS Flash init failed: %s", esp_err_to_name(partInit));
        return; // Lesen liefert dann Standardwerte, Schreiben schlägt mit Log fehl
    }

    esp_err_t err = nvs_open(this->Namespace.c_str(), NVS_READWRITE, &this->nvsHandle);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return;
    }
    this->opened = true;

    nvs_stats_t nvs_stats;
    if (nvs_get_stats(NULL, &nvs_stats) == ESP_OK)
    {
        ESP_LOGI(TAG, "NVS Used:%d Free:%d Total:%d", nvs_stats.used_entries, nvs_stats.free_entries, nvs_stats.total_entries);
    }
    ESP_LOGI(TAG, "NVS partition Init: Done");
}

void SettingsManager::FactoryReset()
{
    ESP_LOGI(TAG, "FactoryReset: Start");
    if (this->opened)
    {
        nvs_close(this->nvsHandle);
        this->opened = false;
    }
    ESP_ERROR_CHECK(nvs_flash_erase());
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_LOGI(TAG, "FactoryReset: Done");
}

bool SettingsManager::Exists(const string &name)
{
    if (!this->opened)
    {
        return false;
    }
    nvs_type_t type;
    return nvs_find_key(this->nvsHandle, name.c_str(), &type) == ESP_OK;
}

void SettingsManager::Erase(const string &name)
{
    if (!this->opened)
    {
        return;
    }
    esp_err_t err = nvs_erase_key(this->nvsHandle, name.c_str());
    if (err == ESP_OK)
    {
        this->commit();
    }
    else if (err != ESP_ERR_NVS_NOT_FOUND)
    {
        this->writeFailed(name, err);
    }
}

void SettingsManager::BeginBatch() { this->batchDepth++; }

void SettingsManager::EndBatch()
{
    if (this->batchDepth > 0 && --this->batchDepth == 0 && this->commitPending.exchange(false))
    {
        this->commit();
    }
}

void SettingsManager::commit()
{
    if (this->batchDepth > 0)
    {
        this->commitPending = true; // gesammelt beim Ende des Blocks
        return;
    }
    esp_err_t err = nvs_commit(this->nvsHandle);
    if (err != ESP_OK)
    {
        this->WriteErrors++;
        ESP_LOGE(TAG, "nvs_commit failed: %s", esp_err_to_name(err));
    }
}

// Gemeinsame Logik: Wert vorhanden -> zurückgeben; nicht vorhanden -> Default (nicht speichern:
// früher schrieb z. B. GetSystemSettings unter dem Zustands-Lock ins NVS, und ein geänderter
// Firmware-Standard wirkte nie); anderer Fehler -> Default, gespeicherten Wert NICHT überschreiben.
template <typename T, typename Getter>
static T readScalar(bool opened, nvs_handle_t handle, const string &name, T defaultValue, Getter getter, SettingsManager *mgr)
{
    if (!opened)
    {
        return defaultValue;
    }
    T value{};
    esp_err_t err = getter(handle, name.c_str(), &value);
    if (err == ESP_OK)
    {
        return value;
    }
    if (err != ESP_ERR_NVS_NOT_FOUND)
    {
        ESP_LOGE(TAG, "Error reading Setting %s: %s", name.c_str(), esp_err_to_name(err));
    }
    return defaultValue;
}

string SettingsManager::Read(const string &name, const string &defaultValue)
{
    if (!this->opened)
    {
        return defaultValue;
    }
    size_t size = 0;
    esp_err_t err = nvs_get_str(this->nvsHandle, name.c_str(), NULL, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND)
    {
        return defaultValue; // Standardwert nicht schreiben: Lesen soll den Flash nicht beschreiben
    }
    if (err != ESP_OK || size == 0)
    {
        ESP_LOGE(TAG, "Error reading Setting %s: %s", name.c_str(), esp_err_to_name(err));
        return defaultValue;
    }

    string value(size, '\0');
    err = nvs_get_str(this->nvsHandle, name.c_str(), value.data(), &size);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Error reading Setting %s: %s", name.c_str(), esp_err_to_name(err));
        return defaultValue;
    }
    value.resize(size > 0 ? size - 1 : 0); // abschließendes NUL entfernen
    return value;
}

vector<uint8_t> SettingsManager::Read(const string &name, const vector<uint8_t> &defaultValue)
{
    if (!this->opened)
    {
        return defaultValue;
    }
    size_t size = 0;
    esp_err_t err = nvs_get_blob(this->nvsHandle, name.c_str(), NULL, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND)
    {
        return defaultValue; // Standardwert nicht schreiben: Lesen soll den Flash nicht beschreiben
    }
    if (err != ESP_OK || size == 0)
    {
        ESP_LOGE(TAG, "Error reading Setting %s: %s", name.c_str(), esp_err_to_name(err));
        return defaultValue;
    }

    // direkt in den Heap lesen (früher VLA auf dem Stack -> Stacküberlauf bei großen Blobs)
    vector<uint8_t> blob(size);
    err = nvs_get_blob(this->nvsHandle, name.c_str(), blob.data(), &size);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "Error reading Setting %s: %s", name.c_str(), esp_err_to_name(err));
        return defaultValue;
    }
    blob.resize(size);
    return blob;
}

bool SettingsManager::Read(const string &name, bool defaultValue)
{
    return readScalar<uint8_t>(this->opened, this->nvsHandle, name, (uint8_t)defaultValue, nvs_get_u8, this) != 0;
}

uint8_t SettingsManager::Read(const string &name, uint8_t defaultValue)
{
    return readScalar<uint8_t>(this->opened, this->nvsHandle, name, defaultValue, nvs_get_u8, this);
}

int8_t SettingsManager::Read(const string &name, int8_t defaultValue)
{
    return readScalar<int8_t>(this->opened, this->nvsHandle, name, defaultValue, nvs_get_i8, this);
}

uint16_t SettingsManager::Read(const string &name, uint16_t defaultValue)
{
    return readScalar<uint16_t>(this->opened, this->nvsHandle, name, defaultValue, nvs_get_u16, this);
}

void SettingsManager::writeFailed(const string &name, esp_err_t err)
{
    this->WriteErrors++;
    ESP_LOGE(TAG, "Error writing Setting %s: %s", name.c_str(), esp_err_to_name(err));
}

void SettingsManager::Write(const string &name, const string &value)
{
    esp_err_t err = this->opened ? nvs_set_str(this->nvsHandle, name.c_str(), value.c_str()) : ESP_ERR_NVS_INVALID_HANDLE;
    err == ESP_OK ? this->commit() : this->writeFailed(name, err);
}

void SettingsManager::Write(const string &name, const vector<uint8_t> &value)
{
    esp_err_t err = this->opened ? nvs_set_blob(this->nvsHandle, name.c_str(), value.data(), value.size()) : ESP_ERR_NVS_INVALID_HANDLE;
    err == ESP_OK ? this->commit() : this->writeFailed(name, err);
}

void SettingsManager::Write(const string &name, bool value)
{
    this->Write(name, (uint8_t)value);
}

void SettingsManager::Write(const string &name, uint8_t value)
{
    esp_err_t err = this->opened ? nvs_set_u8(this->nvsHandle, name.c_str(), value) : ESP_ERR_NVS_INVALID_HANDLE;
    err == ESP_OK ? this->commit() : this->writeFailed(name, err);
}

void SettingsManager::Write(const string &name, int8_t value)
{
    esp_err_t err = this->opened ? nvs_set_i8(this->nvsHandle, name.c_str(), value) : ESP_ERR_NVS_INVALID_HANDLE;
    err == ESP_OK ? this->commit() : this->writeFailed(name, err);
}

void SettingsManager::Write(const string &name, uint16_t value)
{
    esp_err_t err = this->opened ? nvs_set_u16(this->nvsHandle, name.c_str(), value) : ESP_ERR_NVS_INVALID_HANDLE;
    err == ESP_OK ? this->commit() : this->writeFailed(name, err);
}
