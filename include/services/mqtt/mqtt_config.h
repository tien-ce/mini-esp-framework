#ifndef MQTT_CONFIG_H
#define MQTT_CONFIG_H

/**
 * @file mqtt_config.h
 * @brief MQTT settings: one copy in RAM, saved in NVS namespace "mqtt".
 *
 * Internal to the MQTT service: only the mqtt_*.cpp files include it. Other modules use
 * getMqtt*() / updateMqttConfig() of mqtt_task.h.
 *
 * No mutex: a read that meets a write from another task may see a string mixed from the old
 * and the new value; the next reconnect reads it again. The fields are fixed char arrays, so
 * no buffer is ever freed under a reader.
 */

#include <stdint.h>

#define MQTT_CONFIG_SERVER_LEN     64   /* Including NUL */
#define MQTT_CONFIG_USER_LEN       32
#define MQTT_CONFIG_PASS_LEN       64
#define MQTT_CONFIG_DEVICE_ID_LEN  32

typedef struct {
    char     server[MQTT_CONFIG_SERVER_LEN];        /* Broker address, IP or name */
    uint16_t port;
    char     user[MQTT_CONFIG_USER_LEN];            /* "" = broker without authentication */
    char     pass[MQTT_CONFIG_PASS_LEN];
    uint32_t interval;                              /* Telemetry period in ms */
    char     device_id[MQTT_CONFIG_DEVICE_ID_LEN];  /* User-set id, stored for later use (topics use the MAC) */
} mqtt_config_t;

/**
 * @brief Reads the settings from NVS into RAM; a missing key takes its default from config.h.
 *        Call once, when the MQTT task starts.
 */
void mqtt_config_load(void);

/**
 * @brief Gives the settings in RAM, without a copy.
 * @return Pointer to the settings, never NULL. Read only: change them with mqtt_config_set().
 */
const mqtt_config_t *mqtt_config_get(void);

/**
 * @brief Replaces the settings in RAM and saves them in NVS.
 *
 * To change one field: copy mqtt_config_get(), change the field, pass the copy here.
 * The values are not checked here (port range, minimum interval): the caller checks them.
 *
 * @param[in] cfg New settings; NULL is ignored.
 */
void mqtt_config_set(const mqtt_config_t *cfg);

#endif // MQTT_CONFIG_H
