/**
 * @file task_priority.h
 * @brief FreeRTOS priority of every task the framework creates, in one place.
 *
 * Higher number = runs first when two tasks are ready on the same core. A task that waits (queue, notify,
 * vTaskDelay, socket, UART) uses no CPU, whatever its priority.
 *
 * Three levels, all below the network tasks of ESP-IDF (async_tcp 10, tcpip 18, wifi 23), so the framework never
 * delays a network packet:
 *   Hardware 6  short work on hardware events, then waits again
 *   Service  3  Wi-Fi, web, MQTT, commands, log output: equal, so they share the CPU by turns and none starves
 *   Script   2  user code, may loop without waiting: below every service, so Wi-Fi, MQTT and commands
 *               (including the one that stops the script) keep running
 */

#ifndef TASK_PRIORITY_H
#define TASK_PRIORITY_H

/*---- LEVELS ----*/
#define TASK_PRIORITY_LEVEL_HARDWARE    6
#define TASK_PRIORITY_LEVEL_SERVICE     3
#define TASK_PRIORITY_LEVEL_SCRIPT      2

/*---- TASKS ----*/

/* Hardware */
#define TASK_PRIORITY_DISPATCHER        TASK_PRIORITY_LEVEL_HARDWARE    // DispatcherTask: signals to Xdrv / Xsns / Xadp

/* Services */
#define TASK_PRIORITY_COMMAND           TASK_PRIORITY_LEVEL_SERVICE     // LogTask: commands from Serial / web
#define TASK_PRIORITY_LOG_OUTPUT        TASK_PRIORITY_LEVEL_SERVICE     // log_dispatch: prints the log queue
#define TASK_PRIORITY_WIFI              TASK_PRIORITY_LEVEL_SERVICE     // WifiTask
#define TASK_PRIORITY_WEB_MONITOR       TASK_PRIORITY_LEVEL_SERVICE     // WebMonitorTask
#define TASK_PRIORITY_MQTT              TASK_PRIORITY_LEVEL_SERVICE     // MqttTask
#define TASK_PRIORITY_WEB_DEFERRED      TASK_PRIORITY_LEVEL_SERVICE     // save_*_task, deferred_restart, ota_restart_task

/* Scripts */
#define TASK_PRIORITY_SCRIPT            TASK_PRIORITY_LEVEL_SCRIPT      // One task per running .ti script

#endif // TASK_PRIORITY_H
