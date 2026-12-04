#ifndef MQTT_CMD_H
#define MQTT_CMD_H

/**
 * @file mqtt_cmd.h
 * @brief MQTT console / web commands (MQTT_SERVER, MQTT_PORT, ... MQTT_STATUS).
 *
 * Internal to the MQTT service: only the mqtt_*.cpp files include it.
 */

/**
 * @brief Registers every MQTT command and its aliases. Call once, when the MQTT task starts.
 */
void mqtt_cmd_register(void);

#endif // MQTT_CMD_H
