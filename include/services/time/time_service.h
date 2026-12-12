/**
 * @file time_service.h
 * @brief Wall-clock time from an NTP server.
 *
 * No task of its own: the SNTP client of ESP-IDF runs in the network task. Once started it asks the server, sets
 * the system clock (time()) from the reply, and asks again by itself every hour. Between two replies the chip's own
 * clock keeps the time, so reading the time never goes to the network.
 */

#ifndef TIME_SERVICE_H
#define TIME_SERVICE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Before the first NTP reply the clock starts near 1970: any time before this one means "not synced yet" */
#define TIME_SYNCED_MIN_EPOCH   1577836800              // 2020-01-01 00:00:00 UTC

#define TIME_TEXT_FORMAT        "%Y-%m-%d %H:%M:%S"     // strftime format of time_service_get_text()
#define TIME_TEXT_SIZE          20                      // "YYYY-MM-DD HH:MM:SS" + '\0'

/** Local date and time, in real values (not the offsets of struct tm) */
typedef struct {
    uint16_t year;      // e.g. 2026
    uint8_t  month;     // 1 .. 12
    uint8_t  day;       // 1 .. 31
    uint8_t  hour;      // 0 .. 23
    uint8_t  minute;    // 0 .. 59
    uint8_t  second;    // 0 .. 59
} TimeDate_t;

#define TIME_NVS_NAMESPACE      "time"                  // NVS namespace of the time settings
#define TIME_NVS_KEY_SERVER     "ntp_server"            // NVS key of the NTP server name or IP
#define TIME_NTP_SERVER_SIZE    64                      // Longest NTP server name + '\0'

/**
 * @brief Load the NTP server from NVS (TIME_NTP_SERVER when not saved yet) and register the commands
 *        CMD_TIME and CMD_TIME_NTP_SERVER.
 * @details Called once by wifi_task, before the first connection.
 */
void time_service_init(void);

/**
 * @brief Start (or restart) the SNTP client with the NTP server loaded by time_service_init() and the
 *        TIME_GMT_OFFSET_S time zone.
 * @details Called by wifi_task each time the station gets an IP. Returns at once: the system clock is set later,
 *          when the server's reply comes (usually within a few seconds).
 */
void time_service_on_wifi_connected(void);

/**
 * @brief Read the local date and time from the system clock. Never waits.
 * @param[out] date Filled when the function returns true, unchanged otherwise.
 * @return true if the clock was set by NTP, false if not synced yet or date is NULL.
 */
bool time_service_get_date(TimeDate_t *date);

/**
 * @brief Read the local date and time as text in TIME_TEXT_FORMAT, e.g. "2026-11-28 14:30:05". Never waits.
 * @param[out] text Buffer of at least TIME_TEXT_SIZE bytes. Filled when the function returns true.
 * @param[in]  size Size of text in bytes.
 * @return true if the clock was set by NTP, false if not synced yet, text is NULL or size is too small.
 */
bool time_service_get_text(char *text, size_t size);

#endif // TIME_SERVICE_H
