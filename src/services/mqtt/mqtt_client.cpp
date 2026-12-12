/**
 * @file mqtt_client.cpp
 * @brief MQTT broker connection and the topics of docs/mqtt_convention.md.
 *
 * Every topic is IOT-MONITOR/<device_id>/<CHANNEL>:
 *   STATUS        "online" / "offline"            retained ("offline" is the Will, published by the broker)
 *   DATA          telemetry JSON                  not retained
 *   ATTR          all attributes JSON             retained
 *   RPC/REQ/<id>  {"method","params"}             subscribed (server -> device)
 *   RPC/RES/<id>  {"ok","msg"}                    not retained (answer of RPC/REQ/<id>)
 *   SHAREDATTR    all shared attributes JSON      subscribed (server -> device), no answer
 *
 * Values the user can change (host, port, user, password) are passed by the MQTT task; the
 * fixed values are the defines below. Only the MQTT task calls these functions, so s_mqtt has
 * no mutex.
 */

/*---- INCLUDES ----*/
#include "services/mqtt/mqtt_client.h"
#include "core/core_log.h"
#include "config.h"

#ifdef USE_MQTT
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

/*---- CONFIG ----*/

#define MQTT_CLIENT_TOPIC_ROOT      "IOT-MONITOR"
#define MQTT_CLIENT_CH_STATUS       "STATUS"
#define MQTT_CLIENT_CH_DATA         "DATA"
#define MQTT_CLIENT_CH_ATTR         "ATTR"
#define MQTT_CLIENT_CH_RPC_REQ      "RPC/REQ"
#define MQTT_CLIENT_CH_RPC_RES      "RPC/RES"
#define MQTT_CLIENT_CH_SHARED_ATTR  "SHAREDATTR"

#define MQTT_CLIENT_STATUS_ONLINE   "online"    /* Published by the device right after connecting */
#define MQTT_CLIENT_STATUS_OFFLINE  "offline"   /* Will: published by the broker when the device is lost */
#define MQTT_CLIENT_WILL_QOS        1           /* The broker must not lose "offline" */
#define MQTT_CLIENT_RPC_QOS         1           /* Subscribe QoS of RPC/REQ/+ */
#define MQTT_CLIENT_SHARED_ATTR_QOS 1           /* Subscribe QoS of SHAREDATTR */
#define MQTT_CLIENT_RPC_UNKNOWN     "{\"ok\":false,\"msg\":\"unknown method\"}"   /* Answer when no callback */
#define MQTT_CLIENT_RPC_MSG_LEN     128         /* "msg" of RPC/RES, including NUL; a longer msg is cut */
#define MQTT_CLIENT_RPC_RES_LEN     (2 * MQTT_CLIENT_RPC_MSG_LEN + 32)  /* {"ok":false,"msg":""} + msg with every char escaped */

#define MQTT_CLIENT_BUFFER_SIZE     2048        /* PubSubClient packet buffer: topic + payload must fit */
#define MQTT_CLIENT_HOST_LEN        64          /* Including NUL */
#define MQTT_CLIENT_TOPIC_LEN       48          /* "IOT-MONITOR/" + 12 hex + "/" + channel + NUL */
#define MQTT_CLIENT_RPC_ID_LEN      24          /* <id> of RPC/REQ/<id>, including NUL (server: an integer) */

/*---- STATIC VARIABLES ----*/

static WiFiClient   s_wifi_client;
static PubSubClient s_mqtt(s_wifi_client);

static char s_host[MQTT_CLIENT_HOST_LEN];               /* setServer() keeps the pointer, not a copy */
static char s_topic_status[MQTT_CLIENT_TOPIC_LEN];      /* IOT-MONITOR/<device_id>/STATUS */
static char s_topic_data[MQTT_CLIENT_TOPIC_LEN];        /* IOT-MONITOR/<device_id>/DATA */
static char s_topic_attr[MQTT_CLIENT_TOPIC_LEN];        /* IOT-MONITOR/<device_id>/ATTR */
static char s_topic_rpc_req[MQTT_CLIENT_TOPIC_LEN];     /* IOT-MONITOR/<device_id>/RPC/REQ/ (the id follows) */
static char s_topic_rpc_res[MQTT_CLIENT_TOPIC_LEN];     /* IOT-MONITOR/<device_id>/RPC/RES/ (the id follows) */
static char s_topic_shared_attr[MQTT_CLIENT_TOPIC_LEN]; /* IOT-MONITOR/<device_id>/SHAREDATTR */

/* Set by mqtt_client_set_xxx_callback() from any task, read by mqtt_client_on_message() on the
 * MQTT task. One 32-bit write/read is atomic on the ESP32; volatile: read exactly once per message */
static mqtt_client_rpc_cb_t volatile         s_rpc_cb         = NULL;
static mqtt_client_shared_attr_cb_t volatile s_shared_attr_cb = NULL;

/* Last SHAREDATTR payload: written by mqtt_client_on_message() on the MQTT task, read by
 * mqtt_client_get_shared_attr() from any task, so guarded by s_shared_attr_lock (created by
 * mqtt_client_start(); NULL before: nothing was received yet) */
static uint8_t           s_shared_attr_last[MQTT_CLIENT_SHARED_ATTR_MAX_LEN];
static unsigned int      s_shared_attr_last_len = 0;      /* 0: none received yet */
static SemaphoreHandle_t s_shared_attr_lock     = NULL;

/*---- STATIC FUNCTIONS ----*/

/**
 * @brief Publishes the response of one RPC request on IOT-MONITOR/<device_id>/RPC/RES/<id>
 *        (not retained).
 *
 * @param[in] id   The id given to the RPC callback.
 * @param[in] json {"ok": true, "msg": ""} or {"ok": false, "msg": "<short reason>"}.
 * @return true when sent, false when not connected or the publish failed.
 */
static bool mqtt_client_publish_rpc_response(const char *id, const char *json) {
    if (id == NULL || json == NULL || !s_mqtt.connected()) return false;

    char topic[MQTT_CLIENT_TOPIC_LEN + MQTT_CLIENT_RPC_ID_LEN];   /* IOT-MONITOR/<device_id>/RPC/RES/<id> */
    snprintf(topic, sizeof(topic), "%s%s", s_topic_rpc_res, id);
    if (!s_mqtt.publish(topic, json, false)) {
        LOG_ERROR_STR("MQTT RPC/RES publish failed, id=%s", id);
        return false;
    }
    return true;
}

/**
 * @brief PubSubClient callback: every message of a subscribed topic, called inside s_mqtt.loop().
 *
 * topic and payload point into the PubSubClient buffer; topic is NUL-terminated, payload is not.
 */
static void mqtt_client_on_message(char *topic, uint8_t *payload, unsigned int length) {
    size_t rpc_req_len = strlen(s_topic_rpc_req);

    // RPC request: IOT-MONITOR/<device_id>/RPC/REQ/<id>
    if (strncmp(topic, s_topic_rpc_req, rpc_req_len) == 0) {
        char id[MQTT_CLIENT_RPC_ID_LEN];    /* copy: a publish overwrites the topic in the buffer */
        if (strlcpy(id, topic + rpc_req_len, sizeof(id)) >= sizeof(id)) {
            LOG_ERROR_STR("MQTT RPC request dropped, id too long: %s", topic);
            return;
        }

        /* Read once: another task may set NULL between a test and a call of s_rpc_cb */
        mqtt_client_rpc_cb_t cb = s_rpc_cb;
        if (cb == NULL) {
            mqtt_client_publish_rpc_response(id, MQTT_CLIENT_RPC_UNKNOWN);
            return;
        }
        char msg[MQTT_CLIENT_RPC_MSG_LEN] = "";
        bool ok = cb(id, payload, length, msg, sizeof(msg));

        // {"ok":..,"msg":".."}: ArduinoJson escapes '"' and '\' of msg
        JsonDocument res;
        res["ok"]  = ok;
        res["msg"] = msg;
        char json[MQTT_CLIENT_RPC_RES_LEN];
        serializeJson(res, json, sizeof(json));
        mqtt_client_publish_rpc_response(id, json);
        return;
    }

    // Shared attributes: IOT-MONITOR/<device_id>/SHAREDATTR, no answer
    if (strcmp(topic, s_topic_shared_attr) == 0) {
        // Keep it for mqtt_client_get_shared_attr(), with or without a callback
        if (s_shared_attr_lock != NULL && xSemaphoreTake(s_shared_attr_lock, portMAX_DELAY) == pdTRUE) {
            if (length <= sizeof(s_shared_attr_last)) {     /* always: same size as the PubSubClient buffer */
                memcpy(s_shared_attr_last, payload, length);
                s_shared_attr_last_len = length;
            }
            xSemaphoreGive(s_shared_attr_lock);
        }

        mqtt_client_shared_attr_cb_t cb = s_shared_attr_cb;    /* read once, as for RPC */
        if (cb != NULL) {
            cb(payload, length);
        }
        return;
    }
}

/*---- PUBLIC FUNCTIONS ----*/

void mqtt_client_set_rpc_callback(mqtt_client_rpc_cb_t cb) {
    s_rpc_cb = cb;
}

void mqtt_client_set_shared_attr_callback(mqtt_client_shared_attr_cb_t cb) {
    s_shared_attr_cb = cb;
}

unsigned int mqtt_client_get_shared_attr(uint8_t *buf, size_t size) {
    if (buf == NULL || s_shared_attr_lock == NULL) return 0;

    unsigned int length = 0;
    if (xSemaphoreTake(s_shared_attr_lock, portMAX_DELAY) == pdTRUE) {
        if (s_shared_attr_last_len <= size) {
            memcpy(buf, s_shared_attr_last, s_shared_attr_last_len);
            length = s_shared_attr_last_len;
        }
        xSemaphoreGive(s_shared_attr_lock);
    }
    return length;
}

bool mqtt_client_start(const char *host, uint16_t port, const char *user, const char *pass,
                       const char *device_id) {
    if (s_mqtt.connected()) return true;

    if (host == NULL || host[0] == '\0' || device_id == NULL || device_id[0] == '\0') {
        LOG_ERROR("mqtt_client_start: host and device_id must not be empty");
        return false;
    }

    // Step 1: topics IOT-MONITOR/<device_id>/<CHANNEL>
    snprintf(s_topic_status, sizeof(s_topic_status), "%s/%s/%s",
             MQTT_CLIENT_TOPIC_ROOT, device_id, MQTT_CLIENT_CH_STATUS);
    snprintf(s_topic_data, sizeof(s_topic_data), "%s/%s/%s",
             MQTT_CLIENT_TOPIC_ROOT, device_id, MQTT_CLIENT_CH_DATA);
    snprintf(s_topic_attr, sizeof(s_topic_attr), "%s/%s/%s",
             MQTT_CLIENT_TOPIC_ROOT, device_id, MQTT_CLIENT_CH_ATTR);
    snprintf(s_topic_rpc_req, sizeof(s_topic_rpc_req), "%s/%s/%s/",
             MQTT_CLIENT_TOPIC_ROOT, device_id, MQTT_CLIENT_CH_RPC_REQ);
    snprintf(s_topic_rpc_res, sizeof(s_topic_rpc_res), "%s/%s/%s/",
             MQTT_CLIENT_TOPIC_ROOT, device_id, MQTT_CLIENT_CH_RPC_RES);
    snprintf(s_topic_shared_attr, sizeof(s_topic_shared_attr), "%s/%s/%s",
             MQTT_CLIENT_TOPIC_ROOT, device_id, MQTT_CLIENT_CH_SHARED_ATTR);

    // Step 1b: lock of the last SHAREDATTR payload, once (before the first subscribe can deliver it)
    if (s_shared_attr_lock == NULL) {
        s_shared_attr_lock = xSemaphoreCreateMutex();
        if (s_shared_attr_lock == NULL) {
            LOG_ERROR("MQTT: cannot create the SHAREDATTR lock, the last payload is not kept");
        }
    }

    // Step 2: server, received-message callback and packet buffer (PubSubClient defaults to
    // 256 bytes and drops larger packets)
    strncpy(s_host, host, sizeof(s_host) - 1);
    s_host[sizeof(s_host) - 1] = '\0';
    s_mqtt.setServer(s_host, port);
    s_mqtt.setCallback(mqtt_client_on_message);
    if (!s_mqtt.setBufferSize(MQTT_CLIENT_BUFFER_SIZE)) {
        LOG_ERROR("Failed to allocate MQTT packet buffer");
    }

    // Step 3: connect and hand the broker the Will (STATUS = "offline", retained)
    bool has_user = (user != NULL && user[0] != '\0');
    LOG_INFO_STR("Connecting to MQTT broker %s:%u", s_host, (unsigned)port);
    if (!s_mqtt.connect(device_id,
                        has_user ? user : NULL,
                        has_user ? pass : NULL,
                        s_topic_status,                 /* Will topic */
                        MQTT_CLIENT_WILL_QOS,
                        true,                           /* Will retained */
                        MQTT_CLIENT_STATUS_OFFLINE)) {  /* Will payload */
        LOG_ERROR_STR("MQTT connection failed, rc=%d", s_mqtt.state());
        return false;
    }
    LOG_INFO("MQTT broker connected");

    // Step 4: STATUS = "online" (retained), overwrites the "offline" left by the last Will
    if (!s_mqtt.publish(s_topic_status, MQTT_CLIENT_STATUS_ONLINE, true)) {
        LOG_ERROR("MQTT STATUS publish failed");
    }

    // Step 5: subscribe RPC requests and shared attributes (clean session: the broker forgets them
    // at every disconnect). SHAREDATTR is retained: the broker sends its last message right away
    char rpc_filter[MQTT_CLIENT_TOPIC_LEN];   /* IOT-MONITOR/<device_id>/RPC/REQ/+ */
    snprintf(rpc_filter, sizeof(rpc_filter), "%s+", s_topic_rpc_req);
    if (!s_mqtt.subscribe(rpc_filter, MQTT_CLIENT_RPC_QOS)) {
        LOG_ERROR_STR("MQTT subscribe failed: %s", rpc_filter);
    }
    if (!s_mqtt.subscribe(s_topic_shared_attr, MQTT_CLIENT_SHARED_ATTR_QOS)) {
        LOG_ERROR_STR("MQTT subscribe failed: %s", s_topic_shared_attr);
    }
    return true;
}

bool mqtt_client_loop(void) {
    return s_mqtt.loop();
}

bool mqtt_client_connected(void) {
    return s_mqtt.connected();
}

bool mqtt_client_publish_data(const char *json) {
    if (json == NULL || !s_mqtt.connected()) return false;

    if (!s_mqtt.publish(s_topic_data, json, false)) {
        LOG_ERROR_STR("MQTT DATA publish failed, payload bytes=%u", (unsigned)strlen(json));
        return false;
    }
    return true;
}

bool mqtt_client_publish_attribute(const char *json) {
    if (json == NULL || !s_mqtt.connected()) return false;

    if (!s_mqtt.publish(s_topic_attr, json, true)) {
        LOG_ERROR_STR("MQTT ATTR publish failed, payload bytes=%u", (unsigned)strlen(json));
        return false;
    }
    return true;
}

#endif // USE_MQTT
