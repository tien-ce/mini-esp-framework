#ifndef MQTT_TASK_H
#define MQTT_TASK_H

#include <Arduino.h>
#include <ArduinoJson.h>

/* -------------------------------------------------------------------------- */
/*                              PUBLIC CONFIG APIS                            */
/* -------------------------------------------------------------------------- */

String getMqttServer();
uint16_t getMqttPort();
String getMqttUser();
String getMqttPass();
uint32_t getMqttInterval();
String getMqttDeviceId();

void updateMqttConfig(const String &server, uint16_t port, const String &user,
                      const String &pass, uint32_t interval, const String &deviceId);

/* -------------------------------------------------------------------------- */
/*                              PUBLIC DATA API                               */
/* -------------------------------------------------------------------------- */

/**
 * @brief Create the MQTT mutex. Call once, single-threaded, before starting any task that uses the MQTT API.
 *
 * @return true if the mutex exists after the call, false on allocation failure.
 */
bool mqtt_init();

/**
 * @brief Thread-safe API to add a telemetry key-value pair to the MQTT payload.
 *
 * The pair is sent once, in the next telemetry message: the payload is cleared after every
 * successful publish, so a key not added again is not resent with its old value.
 *
 * Supported value types: int, float, bool, const char* (another type: link error, add its
 * instantiation in mqtt_task.cpp).
 * Must not be called while the caller already holds the MQTT mutex.
 *
 * @param[in] key   Telemetry field name.
 * @param[in] value Telemetry field value.
 * @return true if the pair was stored, false if the mutex could not be taken.
 */
template <typename T>
bool mqtt_add_telemetry(const String &key, T value);

/**
 * @brief Thread-safe API to set an attribute: a value that rarely changes (serial, setpoint,
 *        clientID, ip...), published retained on IOT-MONITOR/<DEVICE_ID>/ATTR instead of with
 *        every telemetry payload.
 *
 * Never waits on the network: it only stores the value. When the value differs from the stored
 * one it raises a "changed" flag; the MQTT task tests that flag about once per second and then
 * publishes ALL attributes in one message (also again after every reconnect).
 * Supported value types: int, float, bool, const char*, String (another type: link error, add
 * its instantiation in mqtt_task.cpp).
 * Must not be called while the caller already holds the MQTT mutex.
 *
 * @param[in] key   Attribute name, not empty.
 * @param[in] value Attribute value.
 * @return true if stored (changed or not), false if the mutex could not be taken, the key is
 *         empty, or the build has no MQTT.
 */
template <typename T>
bool mqtt_set_attribute(const String &key, T value);

/* -------------------------------------------------------------------------- */
/*                                  RPC API                                   */
/* -------------------------------------------------------------------------- */

/**
 * @brief Handles one RPC request IOT-MONITOR/<DEVICE_ID>/RPC/REQ/<id>; runs on the MQTT task.
 *
 * After it returns, the MQTT task publishes RPC/RES/<id> {"ok": <return value>, "msg": <msg>}.
 * The MQTT task waits for it: answer fast (docs/mqtt_convention.md: under 1..2 s).
 *
 * @param[in]  id       The part of the topic after RPC/REQ/ (valid until the handler returns).
 * @param[in]  payload  Request JSON {"method", "params"}, NOT NUL-terminated, valid until the
 *                      handler returns: copy it to keep it.
 * @param[in]  length   Payload length in bytes.
 * @param[out] msg      Reason when refused ("unknown method", "bad params", "busy"...); "" on entry.
 *                      Write it with strlcpy(msg, text, msg_size): a longer text is cut.
 * @param[in]  msg_size Size of msg in bytes, including NUL.
 * @return true = done or accepted ("ok": true), false = refused ("ok": false).
 */
typedef bool (*mqtt_rpc_handler_t)(const char *id, const uint8_t *payload, unsigned int length,
                                   char *msg, size_t msg_size);

/**
 * @brief Sets the RPC handler; any task, any time. A request being handled at that moment still
 *        uses the old handler, the next one uses the new.
 *
 * @param[in] handler Handler; NULL = every request is answered {"ok": false, "msg": "unknown method"}.
 */
void mqtt_set_rpc_handler(mqtt_rpc_handler_t handler);

/* -------------------------------------------------------------------------- */
/*                           SHARED ATTRIBUTE API                             */
/* -------------------------------------------------------------------------- */

/**
 * @brief Handles one message IOT-MONITOR/<DEVICE_ID>/SHAREDATTR; runs on the MQTT task, which waits
 *        for it. No response: the handler reports the values it applied with mqtt_set_attribute().
 *
 * @param[in] payload JSON object with ALL the shared attributes, NOT NUL-terminated, valid until the
 *                    handler returns: copy it to keep it.
 * @param[in] length  Payload length in bytes.
 */
typedef void (*mqtt_shared_attr_handler_t)(const uint8_t *payload, unsigned int length);

/**
 * @brief Sets the shared attribute handler; any task, any time (same rule as mqtt_set_rpc_handler()).
 *
 * @param[in] handler Handler; NULL = the messages are ignored.
 */
void mqtt_set_shared_attr_handler(mqtt_shared_attr_handler_t handler);

/** Longest payload mqtt_get_shared_attr() gives (= MQTT_CLIENT_SHARED_ATTR_MAX_LEN). */
#define MQTT_SHARED_ATTR_MAX_LEN  2048

/**
 * @brief Copies the last SHAREDATTR payload received (retained: it comes at every connect, maybe
 *        before a handler was set); any task, any time.
 *
 * @param[out] buf  Receives the payload, NOT NUL-terminated.
 * @param[in]  size Size of buf in bytes; MQTT_SHARED_ATTR_MAX_LEN always fits.
 * @return Payload length in bytes; 0 when none was received yet, or when buf is too small.
 */
unsigned int mqtt_get_shared_attr(uint8_t *buf, size_t size);

/* -------------------------------------------------------------------------- */
/*                              CORE ENGINE API                               */
/* -------------------------------------------------------------------------- */

bool is_mqtt_connected();

/**
 * @brief Starts the FreeRTOS MQTT client task.
 */
void mqtt_task_start();

/**
 * @brief FreeRTOS task that maintains the MQTT broker connection and periodically publishes telemetry.
 *
 * @param[in] pvParameters FreeRTOS task parameter (unused, may be NULL).
 */
void vMqttTask(void *pvParameters);

#endif // MQTT_TASK_H
