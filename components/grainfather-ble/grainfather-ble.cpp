/*
 * Grainfather-BLE – NimBLE-GATT-Server und Steuer-Task, siehe grainfather-ble.h
 */
#include "grainfather-ble.h"

#include <cmath>
#include <exception>
#include <cstring>
#include <vector>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

namespace gf
{

namespace
{
const char *TAG = "GrainfatherBLE";

// Service 0xCDD0; Characteristics nutzen eine nicht standardkonforme Basis-UUID (…805f9b0131)
const ble_uuid16_t kServiceUuid = BLE_UUID16_INIT(0xCDD0);
// 0003cdd1-0000-1000-8000-00805f9b0131 (Notify, Controller -> App), little endian
const ble_uuid128_t kNotifyUuid = BLE_UUID128_INIT(0x31, 0x01, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
                                                   0x00, 0x10, 0x00, 0x00, 0xd1, 0xcd, 0x03, 0x00);
// 0003cdd2-0000-1000-8000-00805f9b0131 (Write, App -> Controller)
const ble_uuid128_t kWriteUuid = BLE_UUID128_INIT(0x31, 0x01, 0x9b, 0x5f, 0x80, 0x00, 0x00, 0x80,
                                                  0x00, 0x10, 0x00, 0x00, 0xd2, 0xcd, 0x03, 0x00);

// höchstens eine App gleichzeitig: ein zweites Handy in Reichweite könnte sonst die Session
// übernehmen oder beenden (das G30-Protokoll kennt keine Anmeldung)
constexpr int kMaxConnections = 1;
static_assert(CONFIG_BT_NIMBLE_MAX_CONNECTIONS >= 1, "BLE needs at least one connection");
constexpr TickType_t kPollTicks = pdMS_TO_TICKS(100);
constexpr int64_t kStatusPeriodUs = 1000 * 1000;
constexpr int64_t kMinStatusGapUs = 200 * 1000; // nach Befehlen zügig, aber gedrosselt antworten

struct CommandItem
{
    uint8_t len;
    char data[kCommandLen + 5];
};

struct Connection
{
    uint16_t handle = BLE_HS_CONN_HANDLE_NONE;
    bool notify = false;
};

QueueHandle_t commandQueue = nullptr;
uint16_t notifyValHandle = 0;
uint8_t ownAddrType = 0;
std::string advName = "Grain";

// Verbindungen werden im NimBLE-Host-Task geändert und im gf-Task gelesen
std::mutex connMutex;
Connection connections[kMaxConnections];

int connectionCount()
{
    std::lock_guard<std::mutex> lock(connMutex);
    int n = 0;
    for (auto &c : connections)
        n += c.handle != BLE_HS_CONN_HANDLE_NONE;
    return n;
}

void advertise();

int gapEvent(struct ble_gap_event *event, void *arg)
{
    switch (event->type)
    {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0)
        {
            std::lock_guard<std::mutex> lock(connMutex);
            for (auto &c : connections)
                if (c.handle == BLE_HS_CONN_HANDLE_NONE)
                {
                    c = {event->connect.conn_handle, false};
                    break;
                }
            ESP_LOGI(TAG, "Verbunden (handle %d)", event->connect.conn_handle);
        }
        if (connectionCount() < kMaxConnections)
            advertise();
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
    {
        std::lock_guard<std::mutex> lock(connMutex);
        for (auto &c : connections)
            if (c.handle == event->disconnect.conn.conn_handle)
                c = Connection();
        ESP_LOGI(TAG, "Getrennt (Grund 0x%x)", event->disconnect.reason);
    }
        advertise();
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE:
        if (event->subscribe.attr_handle == notifyValHandle)
        {
            std::lock_guard<std::mutex> lock(connMutex);
            for (auto &c : connections)
                if (c.handle == event->subscribe.conn_handle)
                    c.notify = event->subscribe.cur_notify || event->subscribe.cur_indicate;
        }
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGD(TAG, "MTU %d", event->mtu.value);
        return 0;

    default:
        return 0;
    }
}

void advertise()
{
    if (ble_gap_adv_active() || connectionCount() >= kMaxConnections)
        return;

    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.name = (const uint8_t *)advName.c_str();
    fields.name_len = advName.size();
    fields.name_is_complete = 1;
    fields.uuids16 = &kServiceUuid;
    fields.num_uuids16 = 1;
    fields.uuids16_is_complete = 1;

    int rc = ble_gap_adv_set_fields(&fields);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "Advertising-Daten ungültig: %d", rc);
        return;
    }

    struct ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    rc = ble_gap_adv_start(ownAddrType, nullptr, BLE_HS_FOREVER, &params, gapEvent, nullptr);
    if (rc != 0 && rc != BLE_HS_EALREADY)
        ESP_LOGE(TAG, "Advertising-Start fehlgeschlagen: %d", rc);
}

int accessCallback(uint16_t connHandle, uint16_t attrHandle, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR)
    {
        CommandItem item = {};
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, item.data, sizeof(item.data) - 1, &len) != 0)
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        item.len = (uint8_t)len;
        if (xQueueSend(commandQueue, &item, 0) != pdTRUE)
        {
            ESP_LOGW(TAG, "Befehlspuffer voll, verwerfe Befehl");
            return BLE_ATT_ERR_PREPARE_QUEUE_FULL;
        }
        return 0;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR)
        return 0; // Lesen liefert leeren Wert; Daten kommen per Notify
    return BLE_ATT_ERR_UNLIKELY;
}

const struct ble_gatt_chr_def kCharacteristics[] = {
    {
        .uuid = &kNotifyUuid.u,
        .access_cb = accessCallback,
        .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ,
        .val_handle = &notifyValHandle,
    },
    {
        .uuid = &kWriteUuid.u,
        .access_cb = accessCallback,
        .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE,
    },
    {}, // Ende
};

const struct ble_gatt_svc_def kServices[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &kServiceUuid.u,
        .characteristics = kCharacteristics,
    },
    {}, // Ende
};

void onSync()
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &ownAddrType);
    advertise();
    ESP_LOGI(TAG, "Advertising als '%s'", advName.c_str());
}

void onReset(int reason) { ESP_LOGW(TAG, "NimBLE-Reset, Grund %d", reason); }

void hostTask(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}
} // namespace

GrainfatherBle &GrainfatherBle::Instance()
{
    static GrainfatherBle instance;
    return instance;
}

bool GrainfatherBle::Start(BrewHardware *hw, const std::string &name)
{
    if (this->hardware)
        return true;
    this->hardware = hw;
    advName = name.substr(0, 20);

    commandQueue = xQueueCreate(32, sizeof(CommandItem));
    if (!commandQueue)
        return false;

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "nimble_port_init fehlgeschlagen: %s", esp_err_to_name(err));
        return false;
    }

    ble_hs_cfg.sync_cb = onSync;
    ble_hs_cfg.reset_cb = onReset;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(kServices);
    if (rc == 0)
        rc = ble_gatts_add_svcs(kServices);
    if (rc != 0)
    {
        ESP_LOGE(TAG, "GATT-Registrierung fehlgeschlagen: %d", rc);
        return false;
    }
    ble_svc_gap_device_name_set(advName.c_str());

    if (xTaskCreate(&GrainfatherBle::task, "gf_ble_task", 6144, this, 5, nullptr) != pdPASS)
    {
        ESP_LOGE(TAG, "gf_ble_task konnte nicht gestartet werden");
        return false;
    }
    nimble_port_freertos_init(hostTask);

    std::lock_guard<std::mutex> lock(statusMutex);
    status.enabled = true;
    return true;
}

void GrainfatherBle::PressSet() { setPressed = true; }

BleStatus GrainfatherBle::Status()
{
    std::lock_guard<std::mutex> lock(statusMutex);
    BleStatus s = status;
    s.connections = connectionCount();
    return s;
}

void GrainfatherBle::sendLine(const std::string &line)
{
    std::lock_guard<std::mutex> lock(connMutex);
    for (auto &c : connections)
    {
        if (c.handle == BLE_HS_CONN_HANDLE_NONE || !c.notify)
            continue;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(line.data(), line.size());
        if (!om)
            continue; // kein Puffer frei – Status kommt in einer Sekunde erneut
        int rc = ble_gatts_notify_custom(c.handle, notifyValHandle, om); // gibt om in jedem Fall frei
        if (rc != 0)
            ESP_LOGD(TAG, "Notify fehlgeschlagen: %d", rc);
    }
}

void GrainfatherBle::task(void *arg)
{
    auto *self = static_cast<GrainfatherBle *>(arg);
    while (true)
    {
        try
        {
            self->taskLoop(); // kehrt nur über eine Exception zurück
        }
        catch (const std::exception &e)
        {
            ESP_LOGE(TAG, "gf-Task: Exception %s – Neustart des Protokollkerns", e.what());
        }
        catch (...)
        {
            ESP_LOGE(TAG, "gf-Task: unbekannte Exception – Neustart des Protokollkerns");
        }
        // Kern neu: App-Session ist verloren, Heizung aus melden
        if (self->hardware)
        {
            try
            {
                self->hardware->apply(Outputs{});
            }
            catch (...)
            {
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void GrainfatherBle::taskLoop()
{
    std::vector<std::string> pendingOneOffs;
    G30Controller ctl([&](const std::string &line) { pendingOneOffs.push_back(line); },
                      [this](Alarm a) { this->hardware->alarm(a); });

    int64_t lastTickUs = esp_timer_get_time();
    int64_t lastStatusUs = 0;
    int lastConnections = 0;
    bool dirty = false;

    while (true)
    {
        CommandItem item;
        if (xQueueReceive(commandQueue, &item, kPollTicks) == pdTRUE)
        {
            do
            {
                std::string cmd(item.data, item.len);
                ESP_LOGD(TAG, "<- '%s'", cmd.c_str());
                ctl.write(cmd);
                dirty = true;
            } while (xQueueReceive(commandQueue, &item, 0) == pdTRUE);
        }
        if (setPressed.exchange(false))
        {
            ctl.pressSetOnUnit();
            dirty = true;
        }
        int conns = connectionCount();
        if (conns != lastConnections)
        {
            lastConnections = conns;
            this->hardware->connectionChanged(conns); // Protokoll (nicht im NimBLE-Callback: Locks)
        }
        if (this->hardware->consumeAbortRequest())
        {
            ctl.localStop();
            dirty = true;
        }
        if (this->hardware->consumeStopRequest())
        {
            ctl.forceHeatOff();
            dirty = true;
        }

        int64_t now = esp_timer_get_time();
        bool periodic = now - lastStatusUs >= kStatusPeriodUs;
        if (!periodic && !(dirty && now - lastStatusUs >= kMinStatusGapUs) && pendingOneOffs.empty())
            continue;

        float dt = (float)(now - lastTickUs) / 1e6f;
        lastTickUs = now;
        ctl.setReportedHeatPercent(this->hardware->heatPercent());
        ctl.tick(dt, this->hardware->temperatureC());
        this->hardware->apply(ctl.outputs());

        for (auto &line : pendingOneOffs)
            this->sendLine(line);
        pendingOneOffs.clear();

        if (periodic || dirty)
        {
            for (auto &line : ctl.statusLines())
                this->sendLine(line);
            lastStatusUs = now;
            dirty = false;
        }

        std::lock_guard<std::mutex> lock(statusMutex);
        status.sessionActive = ctl.autoMode();
        status.interactionCode = ctl.activity().interactionMode ? ctl.activity().interactionCode : 0;
        status.phase = ctl.phaseName();
        status.taskStackFreeMin = (uint32_t)uxTaskGetStackHighWaterMark(nullptr);
    }
}

} // namespace gf
