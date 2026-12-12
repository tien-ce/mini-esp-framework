/**
 * @file mqtt_cmd.cpp
 * @brief MQTT console / web commands: without an argument a command prints the value, with an
 *        argument it changes the value through mqtt_config_set() (RAM + NVS).
 *
 * A new broker setting is used at the next connection attempt.
 */

/*---- INCLUDES ----*/
#include "services/mqtt/mqtt_cmd.h"
#include "services/mqtt/mqtt_config.h"
#include "services/mqtt/mqtt_task.h"
#include "services/logger/log_task.h"
#include "core/core_log.h"
#include "config.h"
#include "cmd.h"

#ifdef USE_MQTT
#include <Arduino.h>
#include <string.h>

/*---- CONFIG ----*/

#define MQTT_CMD_MIN_INTERVAL_MS  500   /* Shortest telemetry period accepted by MQTT_INTERVAL */

/*---- STATIC FUNCTIONS ----*/

/**
 * @brief Copies a command argument into a text field of the settings.
 * @param[out] dst  Field of an mqtt_config_t copy.
 * @param[in]  size sizeof the field, NUL included.
 * @param[in]  arg  Command argument.
 * @param[in]  what Field name for the error message.
 * @return true when copied, false when the value does not fit (nothing copied).
 */
static bool copy_text(char *dst, size_t size, const String &arg, const char *what) {
    if (arg.length() >= size) {
        LOG_ERROR_STR("%s too long (max %u characters)", what, (unsigned)(size - 1));
        return false;
    }
    strlcpy(dst, arg.c_str(), size);
    return true;
}

/** @brief MQTT_SERVER [address]: gets or sets the broker address. */
static void mqtt_cmd_server(const String &arg) {
    if (arg.length() == 0) {
        LOG_INFO_STR("MQTT Server: %s", mqtt_config_get()->server);
        return;
    }
    mqtt_config_t cfg = *mqtt_config_get();
    if (!copy_text(cfg.server, sizeof(cfg.server), arg, "MQTT Server")) return;
    mqtt_config_set(&cfg);
    LOG_INFO_STR("MQTT Server updated to: %s", cfg.server);
}

/** @brief MQTT_PORT [1..65535]: gets or sets the broker port. */
static void mqtt_cmd_port(const String &arg) {
    if (arg.length() == 0) {
        LOG_INFO_STR("MQTT Port: %u", (unsigned)mqtt_config_get()->port);
        return;
    }
    int port = arg.toInt();
    if (port <= 0 || port > 65535) {
        LOG_ERROR_STR("Invalid MQTT port: %s", arg.c_str());
        return;
    }
    mqtt_config_t cfg = *mqtt_config_get();
    cfg.port = (uint16_t)port;
    mqtt_config_set(&cfg);
    LOG_INFO_STR("MQTT Port updated to: %u", (unsigned)cfg.port);
}

/** @brief MQTT_USER [name]: gets or sets the user name. */
static void mqtt_cmd_user(const String &arg) {
    if (arg.length() == 0) {
        LOG_INFO_STR("MQTT User: %s", mqtt_config_get()->user);
        return;
    }
    mqtt_config_t cfg = *mqtt_config_get();
    if (!copy_text(cfg.user, sizeof(cfg.user), arg, "MQTT User")) return;
    mqtt_config_set(&cfg);
    LOG_INFO_STR("MQTT User updated to: %s", cfg.user);
}

/** @brief MQTT_PASSWORD [password]: gets or sets the password. */
static void mqtt_cmd_password(const String &arg) {
    if (arg.length() == 0) {
        LOG_INFO_STR("MQTT Password: %s", mqtt_config_get()->pass);
        return;
    }
    mqtt_config_t cfg = *mqtt_config_get();
    if (!copy_text(cfg.pass, sizeof(cfg.pass), arg, "MQTT Password")) return;
    mqtt_config_set(&cfg);
    LOG_INFO("MQTT Password updated.");
}

/** @brief MQTT_INTERVAL [ms]: gets or sets the telemetry period (at least MQTT_CMD_MIN_INTERVAL_MS). */
static void mqtt_cmd_interval(const String &arg) {
    if (arg.length() == 0) {
        LOG_INFO_STR("MQTT Interval: %lu ms", (unsigned long)mqtt_config_get()->interval);
        return;
    }
    int interval = arg.toInt();
    if (interval < MQTT_CMD_MIN_INTERVAL_MS) {
        LOG_ERROR_STR("MQTT Interval too low (minimum %dms): %s", MQTT_CMD_MIN_INTERVAL_MS, arg.c_str());
        return;
    }
    mqtt_config_t cfg = *mqtt_config_get();
    cfg.interval = (uint32_t)interval;
    mqtt_config_set(&cfg);
    LOG_INFO_STR("MQTT Interval updated to: %lu ms", (unsigned long)cfg.interval);
}

/** @brief MQTT_STATUS: prints the settings and whether the broker is connected. */
static void mqtt_cmd_status(const String &arg) {
    (void)arg;
    const mqtt_config_t *cfg = mqtt_config_get();
    LOG_INFO("--- MQTT Configuration & Status ---");
    LOG_INFO_STR("Server: %s:%u", cfg->server, (unsigned)cfg->port);
    LOG_INFO_STR("User: %s", cfg->user);
    LOG_INFO_STR("Connected: %s", is_mqtt_connected() ? "YES" : "NO");
    LOG_INFO_STR("Interval: %lu ms", (unsigned long)cfg->interval);
    LOG_INFO("------------------------------------");
}

/*---- PUBLIC FUNCTIONS ----*/

void mqtt_cmd_register(void) {
    register_cmd(CMD_MQTT_SERVER, mqtt_cmd_server);
    register_cmd("MQTT_HOST", mqtt_cmd_server);
    register_cmd("BROKER", mqtt_cmd_server);

    register_cmd(CMD_MQTT_PORT, mqtt_cmd_port);

    register_cmd(CMD_MQTT_USER, mqtt_cmd_user);
    register_cmd("MQTT_USERNAME", mqtt_cmd_user);

    register_cmd(CMD_MQTT_PASSWORD, mqtt_cmd_password);
    register_cmd("MQTT_PASS", mqtt_cmd_password);

    register_cmd(CMD_MQTT_INTERVAL, mqtt_cmd_interval);

    register_cmd(CMD_MQTT_STATUS, mqtt_cmd_status);
}

#endif // USE_MQTT
