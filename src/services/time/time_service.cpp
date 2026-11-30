/**
 * @file time_service.cpp
 * @brief Wall-clock time from an NTP server: starts the SNTP client when Wi-Fi connects, reads the system clock.
 */

/*---- INCLUDES ----*/
#include <Arduino.h>
#include <time.h>
#include "config.h"
#include "core/core_log.h"
#include "services/time/time_service.h"
#include "services/wifi/wifi_task.h"
#include "services/logger/log_task.h"
#include "core/core_nvs.h"
#include "cmd.h"

/*---- STATIC VARIABLES ----*/

/* configTime() keeps only the pointer to the server name: the text must stay in this buffer */
static char s_ntp_server[TIME_NTP_SERVER_SIZE] = TIME_NTP_SERVER;

/*---- STATIC FUNCTIONS ----*/

/**
 * @brief Read the system clock as local time (time zone set by configTime()).
 * @param[out] local Filled when the function returns true.
 * @return true if the clock was set by NTP, false if not synced yet.
 */
static bool time_service_read_local(struct tm *local) {
    time_t epoch = time(NULL);
    if (epoch < TIME_SYNCED_MIN_EPOCH) return false;
    localtime_r(&epoch, local);    // UTC -> local time
    return true;
}

/**
 * @brief Command handler CMD_TIME: print the local time, or that NTP has not synced yet.
 * @param arg Unused.
 */
static void time_cmd_time(const String &arg) {
    char text[TIME_TEXT_SIZE];
    if (time_service_get_text(text, sizeof(text))) {
        LOG_INFO(String("Time: ") + text);
    } else {
        LOG_WARNING("Time: not synced with NTP yet");
    }
}

/**
 * @brief Command handler CMD_TIME_NTP_SERVER: print the NTP server, or set it, save it to NVS and restart SNTP
 *        with it when Wi-Fi is connected.
 * @param arg New server name or IP, empty to print the current one.
 */
static void time_cmd_ntp_server(const String &arg) {
    // Step 1: no argument: print the current server
    if (arg.length() == 0) {
        LOG_INFO(String("NTP server: ") + s_ntp_server);
        return;
    }
    if (arg.length() >= TIME_NTP_SERVER_SIZE) {
        LOG_ERROR("NTP server name too long, max " + String(TIME_NTP_SERVER_SIZE - 1) + " characters");
        return;
    }

    // Step 2: keep and save the new server
    strlcpy(s_ntp_server, arg.c_str(), sizeof(s_ntp_server));
    core_nvs_save_string(TIME_NVS_NAMESPACE, TIME_NVS_KEY_SERVER, s_ntp_server);
    LOG_INFO(String("NTP server updated to: ") + s_ntp_server);

    // Step 3: use it now when the network is up, otherwise at the next Wi-Fi connection
    if (is_wifi_connected()) {
        time_service_on_wifi_connected();
    }
}

/*---- PUBLIC FUNCTIONS ----*/

void time_service_init(void) {
    // Step 1: NTP server saved by CMD_TIME_NTP_SERVER, TIME_NTP_SERVER when never saved
    core_nvs_register_namespace(TIME_NVS_NAMESPACE);
    String server = core_nvs_read_string(TIME_NVS_NAMESPACE, TIME_NVS_KEY_SERVER, TIME_NTP_SERVER);
    strlcpy(s_ntp_server, server.c_str(), sizeof(s_ntp_server));
    LOG_INFO(String("Time config loaded from NVS, NTP server ") + s_ntp_server);

    // Step 2: commands
    register_cmd(CMD_TIME, time_cmd_time);
    register_cmd(CMD_TIME_NTP_SERVER, time_cmd_ntp_server);
}

void time_service_on_wifi_connected(void) {
    /*
     * configTime() sets the time zone and starts the SNTP client. Called again after a reconnect, it stops the
     * old client and starts a new one: the system clock keeps its value meanwhile
     */
    configTime(TIME_GMT_OFFSET_S, TIME_DST_OFFSET_S, s_ntp_server);
    LOG_INFO(String("NTP started with server ") + s_ntp_server);
}

bool time_service_get_date(TimeDate_t *date) {
    // Step 1: valid argument, clock synced
    if (date == NULL) return false;
    struct tm local;
    if (!time_service_read_local(&local)) return false;

    // Step 2: struct tm counts years from 1900 and months from 0: give the real values
    date->year   = (uint16_t)(local.tm_year + 1900);
    date->month  = (uint8_t)(local.tm_mon + 1);
    date->day    = (uint8_t)local.tm_mday;
    date->hour   = (uint8_t)local.tm_hour;
    date->minute = (uint8_t)local.tm_min;
    date->second = (uint8_t)local.tm_sec;
    return true;
}

bool time_service_get_text(char *text, size_t size) {
    // Step 1: valid arguments, clock synced
    if (text == NULL || size < TIME_TEXT_SIZE) return false;
    struct tm local;
    if (!time_service_read_local(&local)) return false;

    // Step 2: format; strftime returns 0 when the text does not fit
    return strftime(text, size, TIME_TEXT_FORMAT, &local) > 0;
}
