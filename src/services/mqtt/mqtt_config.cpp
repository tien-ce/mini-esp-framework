/**
 * @file mqtt_config.cpp
 * @brief MQTT settings: one copy in RAM (s_config), saved in NVS namespace "mqtt".
 *
 * The NVS keys are the ones of older firmware, so saved settings survive an update.
 */

/*---- INCLUDES ----*/
#include "services/mqtt/mqtt_config.h"
#include "core/core_nvs.h"
#include "config.h"

#ifdef USE_MQTT
#include <Arduino.h>
#include <string.h>

/*---- CONFIG ----*/

#define MQTT_CONFIG_NS  "mqtt"      /* NVS namespace (at most 15 characters) */

/*---- STATIC VARIABLES ----*/

static mqtt_config_t s_config;

/*---- PUBLIC FUNCTIONS ----*/

void mqtt_config_load(void) {
    core_nvs_register_namespace(MQTT_CONFIG_NS);

    // Step 1: strings; the String returned by core_nvs_read_string() lives until the end of the line
    strlcpy(s_config.server,    core_nvs_read_string(MQTT_CONFIG_NS, "server", MQTT_SERVER).c_str(), sizeof(s_config.server));
    strlcpy(s_config.user,      core_nvs_read_string(MQTT_CONFIG_NS, "user", MQTT_USER).c_str(),     sizeof(s_config.user));
    strlcpy(s_config.pass,      core_nvs_read_string(MQTT_CONFIG_NS, "pass", MQTT_PASS).c_str(),     sizeof(s_config.pass));
    strlcpy(s_config.device_id, core_nvs_read_string(MQTT_CONFIG_NS, "device_id", "").c_str(),       sizeof(s_config.device_id));

    // Step 2: numbers
    s_config.port     = (uint16_t)core_nvs_read_int(MQTT_CONFIG_NS, "port", MQTT_PORT);
    s_config.interval = (uint32_t)core_nvs_read_int(MQTT_CONFIG_NS, "interval", MQTT_INTERVAL);
}

const mqtt_config_t *mqtt_config_get(void) {
    return &s_config;
}

void mqtt_config_set(const mqtt_config_t *cfg) {
    if (cfg == NULL) return;

    // Step 1: RAM copy; the last byte of every string is forced to NUL
    s_config = *cfg;
    s_config.server[sizeof(s_config.server) - 1]       = '\0';
    s_config.user[sizeof(s_config.user) - 1]           = '\0';
    s_config.pass[sizeof(s_config.pass) - 1]           = '\0';
    s_config.device_id[sizeof(s_config.device_id) - 1] = '\0';

    // Step 2: NVS
    core_nvs_save_string(MQTT_CONFIG_NS, "server", s_config.server);
    core_nvs_save_int(MQTT_CONFIG_NS, "port", s_config.port);
    core_nvs_save_string(MQTT_CONFIG_NS, "user", s_config.user);
    core_nvs_save_string(MQTT_CONFIG_NS, "pass", s_config.pass);
    core_nvs_save_int(MQTT_CONFIG_NS, "interval", (int32_t)s_config.interval);
    core_nvs_save_string(MQTT_CONFIG_NS, "device_id", s_config.device_id);
}

#endif // USE_MQTT
