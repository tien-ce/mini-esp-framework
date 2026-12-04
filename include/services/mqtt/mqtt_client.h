#ifndef MQTT_CLIENT_H
#define MQTT_CLIENT_H

/**
 * @file mqtt_client.h
 * @brief MQTT broker connection and the topics of docs/mqtt_convention.md:
 *        IOT-MONITOR/<device_id>/<CHANNEL>.
 *
 * Only the MQTT task calls these functions: they are not thread-safe.
 */

#include <stddef.h>
#include <stdint.h>

/**
 * @brief Called for every RPC request IOT-MONITOR/<device_id>/RPC/REQ/<id>, on the MQTT task,
 *        inside mqtt_client_loop().
 *
 * After it returns, mqtt_client publishes RPC/RES/<id> {"ok": <return value>, "msg": <msg>}:
 * exactly one response per request, the callback publishes none itself.
 *
 * @param[in]  id       The part of the topic after RPC/REQ/ (a copy, valid until the callback returns).
 * @param[in]  payload  Request JSON {"method", "params"}, NOT NUL-terminated. It points into the
 *                      PubSubClient buffer, which every mqtt_client_publish_*() overwrites: read
 *                      (deserialize) it before publishing anything.
 * @param[in]  length   Payload length in bytes.
 * @param[out] msg      Reason when refused ("unknown method", "bad params", "busy"...); "" on entry.
 *                      Write it with strlcpy(msg, text, msg_size): a longer text is cut.
 * @param[in]  msg_size Size of msg in bytes, including NUL.
 * @return true = done or accepted ("ok": true), false = refused ("ok": false).
 */
typedef bool (*mqtt_client_rpc_cb_t)(const char *id, const uint8_t *payload, unsigned int length,
                                     char *msg, size_t msg_size);

/**
 * @brief Sets the function called for every RPC request.
 *
 * The only function of this file that any task may call, at any time: a message being handled
 * at that moment still uses the old callback, the next one uses the new.
 *
 * @param[in] cb Callback; NULL = every request is answered {"ok": false, "msg": "unknown method"}.
 */
void mqtt_client_set_rpc_callback(mqtt_client_rpc_cb_t cb);

/**
 * @brief Connects to the broker if not connected yet, publishes STATUS = "online", then
 *        subscribes IOT-MONITOR/<device_id>/RPC/REQ/+.
 *
 * The CONNECT packet carries the Will STATUS = "offline" (retained, QoS 1): the broker publishes
 * it when the device is lost without a DISCONNECT. Call it again after the connection is lost.
 *
 * @param[in] host      Broker address (IP or name), not empty.
 * @param[in] port      Broker port.
 * @param[in] user      User name; NULL or "" = broker without authentication.
 * @param[in] pass      Password; used only with a user.
 * @param[in] device_id Wi-Fi station MAC, 12 upper-case hex digits, no ':' (e.g. "A842E3EE3964").
 *                      Second level of every topic, also the MQTT client id.
 * @return true when connected (also when it already was), false otherwise.
 */
bool mqtt_client_start(const char *host, uint16_t port, const char *user, const char *pass,
                       const char *device_id);

/**
 * @brief Keeps the connection alive; call it often (every MQTT_LOOP_PERIOD_MS of the MQTT task).
 *
 * Each call sends PINGREQ when nothing was exchanged for the keepalive time (15 s), drops the
 * connection when the previous ping got no answer, and reads the packets that arrived.
 *
 * @return true while connected, false when not connected or the connection was just lost.
 */
bool mqtt_client_loop(void);

/**
 * @brief Tells whether the broker connection is open.
 * @return true when connected.
 */
bool mqtt_client_connected(void);

/**
 * @brief Publishes telemetry on IOT-MONITOR/<device_id>/DATA (not retained).
 *
 * @param[in] json One flat JSON object (docs/mqtt_convention.md, Payload Format).
 * @return true when sent, false when not connected or the publish failed.
 */
bool mqtt_client_publish_data(const char *json);

/**
 * @brief Publishes the attributes on IOT-MONITOR/<device_id>/ATTR (retained).
 *
 * The broker keeps only the last message of a retained topic, so json must hold ALL attributes.
 *
 * @param[in] json One flat JSON object with every attribute.
 * @return true when sent, false when not connected or the publish failed.
 */
bool mqtt_client_publish_attribute(const char *json);

/**
 * @brief Publishes who this device is on IOT-MONITOR/<device_id>/INFO (retained).
 *
 * @param[in] json One JSON object, e.g. {"name","mac","ip","fw","board","reset_reason"}.
 * @return true when sent, false when not connected or the publish failed.
 */
bool mqtt_client_publish_info(const char *json);

#endif // MQTT_CLIENT_H
