/**
 * @file mqtt_task.cpp
 * @brief MQTT task: keeps the broker connection, publishes the telemetry (DATA) every interval
 *        and the attributes (ATTR) when they change.
 *
 * Other tasks fill the payloads with mqtt_add_telemetry() / mqtt_set_attribute(); only this
 * task talks to the broker, through mqtt_client. Settings: mqtt_config. Commands: mqtt_cmd.
 */

#include "services/mqtt/mqtt_task.h"
#include "services/mqtt/mqtt_client.h"
#include "services/mqtt/mqtt_config.h"
#include "services/mqtt/mqtt_cmd.h"
#include "core/core_engine.h"
#include "core/dispatcher.h"
#include "core/core_log.h"
#include "core/info.h"
#include "services/wifi/wifi_task.h"
#include "config.h"
#include "core/task_priority.h"

#include <WiFi.h>
#include <freertos/semphr.h>
#include <esp_mac.h>
#include <string.h>

#ifdef USE_MQTT

/* -------------------------------------------------------------------------- */
/*                                   CONFIG                                   */
/* -------------------------------------------------------------------------- */

/** Max time a caller waits for mqttMutex in mqtt_add_telemetry() / mqtt_set_attribute(). */
#define MQTT_TELEMETRY_LOCK_TIMEOUT_MS 1000

/** How often mqtt_client_loop() runs: must stay well under the keepalive so pings go out on time. */
#define MQTT_LOOP_PERIOD_MS      100

/** Minimum gap between two connection attempts while the broker is unreachable. */
#define MQTT_RECONNECT_PERIOD_MS 5000

/** How often the "attributes changed" flag is tested. */
#define MQTT_ATTR_CHECK_PERIOD_MS 1000

/** Device id passed to mqtt_client_start(): Wi-Fi station MAC, 12 hex digits + NUL. */
#define MQTT_MAC_ID_LEN          13

/* -------------------------------------------------------------------------- */
/*                              STATIC VARIABLES                              */
/* -------------------------------------------------------------------------- */

/* Device id of every topic, built once in vMqttTask() (e.g. 3C84279A1B20): fixed and unique
 * per chip, so it never depends on a name typed by hand */
static char mac_id[MQTT_MAC_ID_LEN];

static SemaphoreHandle_t mqttMutex = NULL;  /* Guards mqttDoc, attrDoc and attrDirty */

/* Telemetry JSON, published with mqtt_client_publish_data() every interval. Not cleared after
 * a publish: each key is overwritten when it is updated */
static JsonDocument mqttDoc;

/*
 * Attributes: values that rarely change (clientID, ip, serial, setpoint...), so they are not
 * resent with every telemetry payload. mqtt_set_attribute() only stores the value, and raises
 * attrDirty when it differs from the stored one. Every MQTT_ATTR_CHECK_PERIOD_MS the MQTT task
 * tests the flag (no scan of the attributes) and, if raised, publishes ALL attributes in one
 * message: a retained topic keeps only its last message, so sending the changed key alone would
 * make the broker forget the others.
 */
static JsonDocument attrDoc;
static bool attrDirty = false;              /* attrDoc changed since the last publish */

/* -------------------------------------------------------------------------- */
/*                              STATIC FUNCTIONS                              */
/* -------------------------------------------------------------------------- */

/**
 * @brief Opens the MQTT session, then announces the device to the central monitor.
 *
 * Order matters:
 *   1. mqtt_client_start() connects with the Will (STATUS = "offline", part of the CONNECT
 *      packet), then publishes STATUS = "online".
 *   2. Once connected: publish INFO (retained) and send the attributes again.
 * Runs again after every reconnect, so the monitor always gets "online" and INFO back.
 */
static void connectBroker() {
    /* Step 1: Connect with the settings of mqtt_config */
    const mqtt_config_t *cfg = mqtt_config_get();
    if (!mqtt_client_start(cfg->server, cfg->port, cfg->user, cfg->pass, mac_id)) {
        return;
    }

    /* Step 2a: INFO (retained): who this device is, shown and searched by name in the monitor */
    JsonDocument info;
    info["name"]         = getWifiClientID();          /* Set by whoever installs the board; may be empty */
    info["mac"]          = esp_info_get_mac_str();     /* "AA:BB:CC:DD:EE:FF" */
    info["ip"]           = WiFi.localIP().toString();
    info["fw"]           = FW_VERSION_STR;
    info["board"]        = BOARD_NAME;
    info["reset_reason"] = esp_info_get_reset_reason(); /* Why the board last restarted, e.g. "PANIC" */

    String payload;
    serializeJson(info, payload);
    mqtt_client_publish_info(payload.c_str());         /* A failure is logged by mqtt_client */

    /* Step 2b: Send the attributes again at the next attribute check: the broker may have
     * lost its retained messages (e.g. restarted without persistence) */
    if (mqttMutex != NULL && xSemaphoreTake(mqttMutex, portMAX_DELAY) == pdTRUE) {
        attrDirty = attrDoc.size() > 0;
        xSemaphoreGive(mqttMutex);
    }
}

/**
 * @brief Publishes all attributes (retained) if one changed since the last publish.
 *        Called only by the MQTT task, every MQTT_ATTR_CHECK_PERIOD_MS.
 */
static void publishAttributes() {
    if (mqttMutex == NULL || !mqtt_client_connected()) return;

    /* Step 1: Test the flag; only when it is raised, copy the attributes out under the mutex */
    String payload;
    if (xSemaphoreTake(mqttMutex, portMAX_DELAY) != pdTRUE) return;
    bool dirty = attrDirty;
    if (dirty) {
        serializeJson(attrDoc, payload);
        attrDirty = false;
    }
    xSemaphoreGive(mqttMutex);
    if (!dirty) return;

    /* Step 2: Publish outside the mutex, so callers of mqtt_set_attribute() never wait on the network */
    if (!mqtt_client_publish_attribute(payload.c_str())) {     /* A failure is logged by mqtt_client */
        if (xSemaphoreTake(mqttMutex, portMAX_DELAY) == pdTRUE) {
            attrDirty = true;                        /* Retry at the next check */
            xSemaphoreGive(mqttMutex);
        }
    }
}

/**
 * @brief Collects the telemetry (system values, then the drivers and scripts) and publishes it.
 *        Called only by the MQTT task, every interval.
 */
static void publishTelemetry() {
    /* Step 0: clientID and ip are attributes: stored here, sent only when they change.
     * Called before taking the mutex: mqtt_set_attribute() takes it itself. */
    String clientID = getWifiClientID();
    mqtt_set_attribute("clientID", clientID.length() > 0 ? clientID : (String(esp_info_get_model()) + "_" + String(esp_info_get_mac_str())));
    mqtt_set_attribute("ip", WiFi.localIP().toString());

    /* Step 1: Refresh system metadata under the mutex. The document is NOT cleared:
     * script/driver values pushed via mqtt_add_telemetry() between publishes must
     * survive until the next publish; each key is simply overwritten on update. */
    if (mqttMutex != NULL && xSemaphoreTake(mqttMutex, portMAX_DELAY) == pdTRUE) {
        mqttDoc["rssi"]     = WiFi.RSSI();
        mqttDoc["freeHeap"] = ESP.getFreeHeap();
        mqttDoc["uptime"]   = millis() / 1000;

        /* Release the mutex before dispatching: drivers call mqtt_add_telemetry(),
         * which takes it again (avoids deadlock and keeps the critical section short). */
        xSemaphoreGive(mqttMutex);
    }

    /* Step 2: Let drivers append their telemetry via mqtt_add_telemetry() */
    dispatch_signal_sync(SIG_MQTT_PUBLISH);

    /* Step 3: Re-take the mutex, serialize the payload and publish it (not retained) */
    if (mqttMutex != NULL && xSemaphoreTake(mqttMutex, portMAX_DELAY) == pdTRUE) {
        String jsonBuffer;
        serializeJson(mqttDoc, jsonBuffer);
        mqtt_client_publish_data(jsonBuffer.c_str());  /* A failure is logged by mqtt_client */
        xSemaphoreGive(mqttMutex);
    }
}

/* -------------------------------------------------------------------------- */
/*                              PUBLIC CONFIG APIS                            */
/* -------------------------------------------------------------------------- */

String getMqttServer() { return String(mqtt_config_get()->server); }
uint16_t getMqttPort() { return mqtt_config_get()->port; }
String getMqttUser() { return String(mqtt_config_get()->user); }
String getMqttPass() { return String(mqtt_config_get()->pass); }
uint32_t getMqttInterval() { return mqtt_config_get()->interval; }
String getMqttDeviceId() { return String(mqtt_config_get()->device_id); }

void updateMqttConfig(const String &server, uint16_t port, const String &user,
                      const String &pass, uint32_t interval, const String &deviceId) {
    mqtt_config_t cfg = *mqtt_config_get();
    strlcpy(cfg.server, server.c_str(), sizeof(cfg.server));
    cfg.port = port;
    strlcpy(cfg.user, user.c_str(), sizeof(cfg.user));
    strlcpy(cfg.pass, pass.c_str(), sizeof(cfg.pass));
    cfg.interval = interval;
    strlcpy(cfg.device_id, deviceId.c_str(), sizeof(cfg.device_id));
    mqtt_config_set(&cfg);
}

/* -------------------------------------------------------------------------- */
/*                                  THE TASK                                  */
/* -------------------------------------------------------------------------- */
/**
 * @brief MQTT task: connect to the broker, collect telemetry and publish periodically.
 * @param[in] pvParameters Unused.
 */
void vMqttTask(void *pvParameters) {
    core_state_wait(g_wifi_state_group, (uint8_t)WIFI_STATE_STA, portMAX_DELAY);

    mqtt_config_load();
    mqtt_cmd_register();

    /* Device id of every topic: Wi-Fi station MAC as 12 hex digits, no ':' */
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(mac_id, sizeof(mac_id), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    /* mqtt_client_loop() runs every MQTT_LOOP_PERIOD_MS to keep the connection alive (keepalive
     * pings); attributes are checked every MQTT_ATTR_CHECK_PERIOD_MS, telemetry every interval */
    TickType_t lastPublish = xTaskGetTickCount();
    TickType_t lastAttrCheck = xTaskGetTickCount();
    TickType_t lastConnectTry = 0;
    bool firstConnectTry = true;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(MQTT_LOOP_PERIOD_MS));

        if (!is_wifi_connected()) continue;

        if (!mqtt_client_connected()) {
            /* connect() blocks: don't retry on every pass while the broker is unreachable */
            TickType_t now = xTaskGetTickCount();
            if (firstConnectTry || now - lastConnectTry >= pdMS_TO_TICKS(MQTT_RECONNECT_PERIOD_MS)) {
                firstConnectTry = false;
                lastConnectTry = now;
                connectBroker();
            }
        }

        mqtt_client_loop();

        if (xTaskGetTickCount() - lastAttrCheck >= pdMS_TO_TICKS(MQTT_ATTR_CHECK_PERIOD_MS)) {
            lastAttrCheck = xTaskGetTickCount();
            publishAttributes();
        }

        if (mqtt_client_connected() &&
            xTaskGetTickCount() - lastPublish >= pdMS_TO_TICKS(mqtt_config_get()->interval)) {
            lastPublish = xTaskGetTickCount();
            publishTelemetry();
        }
    }
}

void mqtt_task_start() {
    if (mqttMutex == NULL) {
        mqttMutex = xSemaphoreCreateMutex();
    }
    xTaskCreatePinnedToCore(
        vMqttTask,
        "MqttTask",
        6144,
        NULL,
        TASK_PRIORITY_MQTT,
        NULL,
        1
    );
}

/* -------------------------------------------------------------------------- */
/*                              PUBLIC DATA API                               */
/* -------------------------------------------------------------------------- */

template <typename T>
bool mqtt_add_telemetry(const String &key, T value) {
    /* Step 1: Reject the call if mqtt_init() has not created the mutex yet */
    if (mqttMutex == NULL) return false;

    /* Step 2: Write the pair into the shared document under the mutex */
    if (xSemaphoreTake(mqttMutex, pdMS_TO_TICKS(MQTT_TELEMETRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        LOG_ERROR("mqtt_add_telemetry: mutex timeout for key " + key);
        return false;
    }
    mqttDoc[key] = value;
    xSemaphoreGive(mqttMutex);

    LOG_DEBUG("Added telemetry: " + key);
    return true;
}

/* The template body lives here, so the types used by other files are generated here:
 * builtin_mqtt.cpp (int, float, bool, const char*) */
template bool mqtt_add_telemetry<int>(const String&, int);
template bool mqtt_add_telemetry<float>(const String&, float);
template bool mqtt_add_telemetry<const char*>(const String&, const char*);
template bool mqtt_add_telemetry<bool>(const String&, bool);

template <typename T>
bool mqtt_set_attribute(const String &key, T value) {
    /* Step 1: Reject the call if mqtt_init() has not created the mutex yet */
    if (mqttMutex == NULL || key.length() == 0) return false;

    if (xSemaphoreTake(mqttMutex, pdMS_TO_TICKS(MQTT_TELEMETRY_LOCK_TIMEOUT_MS)) != pdTRUE) {
        LOG_ERROR("mqtt_set_attribute: mutex timeout for key " + key);
        return false;
    }
    /* Step 2: Store and raise the flag only when the value really changed; the MQTT task
     * publishes all attributes at its next check */
    if (attrDoc[key] != value) {       /* ArduinoJson: numbers by value, text by content */
        attrDoc[key] = value;
        attrDirty = true;
    }
    xSemaphoreGive(mqttMutex);
    return true;
}

/* builtin_mqtt.cpp (int, float, bool, const char*) and publishTelemetry() above (String) */
template bool mqtt_set_attribute<int>(const String&, int);
template bool mqtt_set_attribute<float>(const String&, float);
template bool mqtt_set_attribute<const char*>(const String&, const char*);
template bool mqtt_set_attribute<String>(const String&, String);
template bool mqtt_set_attribute<bool>(const String&, bool);

bool is_mqtt_connected() {
    return mqtt_client_connected();
}

/* -------------------------------------------------------------------------- */
/*                                  RPC API                                   */
/* -------------------------------------------------------------------------- */

/* Same signature as mqtt_client_rpc_cb_t: mqtt_client calls the handler directly */
void mqtt_set_rpc_handler(mqtt_rpc_handler_t handler) {
    mqtt_client_set_rpc_callback(handler);
}

#endif //USE_MQTT
