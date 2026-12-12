/**
 * @file network_module.cpp
 * @brief Script module "network": network resources for scripts (network.HTTP(), network.mqtt_xxx()).
 *        mqtt_xxx exists only when USE_MQTT is set.
 *
 * MQTT: one broker connection for the whole device, kept by the MQTT task (docs/mqtt_convention.md),
 * so plain functions and no handle:
 *   bool network.mqtt_connected()                               broker connection open
 *   bool network.mqtt_update_telemetry(dict values)             add telemetry (DATA), sent at the next interval
 *   bool network.mqtt_update_telemetry(string key, value)       value: int, float, bool or string
 *   bool network.mqtt_update_client_attribute(dict values)      store client attributes (ATTR), sent when one changes
 *   bool network.mqtt_update_client_attribute(string key, value)
 *   void network.mqtt_subscribe_rpc(func handler)               handle the RPC requests IOT-MONITOR/<MAC>/RPC/REQ/<id>
 *   void network.mqtt_unsubscribe_rpc()                         stop handling them (only the script that subscribed)
 *   void network.mqtt_subscribe_shared_attribute(func handler)  handle the messages IOT-MONITOR/<MAC>/SHAREDATTR
 *   void network.mqtt_unsubscribe_shared_attribute()            stop handling them (only the script that subscribed)
 *   bytes network.mqtt_get_shared_attribute()                   last SHAREDATTR payload received; null: none yet
 *
 *   dict on_rpc(bytes payload) {                payload: {"method": "<name>", "params": {...}}
 *       dict req = from_json(payload.to_text());
 *       ...
 *       return {"ok": true, "msg": ""};         published on RPC/RES/<id>
 *   }
 *   network.mqtt_subscribe_rpc(on_rpc);
 *
 *   void on_shared_attribute(bytes payload) {   payload: ALL the shared attributes {"upper_sv": 60, ...}
 *       dict wanted = from_json(payload.to_text());
 *       ...                                     apply the keys it knows
 *       network.mqtt_update_client_attribute("upper_sv", 60);   report the real value (ATTR)
 *   }
 *   network.mqtt_subscribe_shared_attribute(on_shared_attribute);
 *   bytes last = network.mqtt_get_shared_attribute();    values that came before the subscribe
 *   if (last != null) {
 *       on_shared_attribute(last);
 *   }
 *
 * Shared attributes: same rules as RPC (one handler for the device, the last subscribe wins, runs on
 * the MQTT task), but no response: the return value is not used. SHAREDATTR is retained, so the broker
 * sends it at every connect, maybe before a script subscribes: the MQTT client keeps every message (with
 * or without a handler), mqtt_get_shared_attribute() returns the last one.
 *
 * ONE RPC handler for the whole device (one request gets exactly one response): the last
 * mqtt_subscribe_rpc wins, also over another script. Nothing tells this module that a script ended:
 * only the next request finds it (ti_call returns TI_ERR_STALE_HANDLE), so a second subscriber is
 * never refused. The handler runs on the MQTT task (ti_call), which waits for it: keep it short.
 *
 * Response of one request:
 *   handler returned {"ok": bool, "msg": string}    that ("msg" missing: "")
 *   no handler, or its script ended / is stopping   "unknown method"
 *   script not reached in MQTT_RPC_TIMEOUT_MS       "busy"
 *   handler raised an error, or no bool "ok"        "script error"
 *
 * VALUE OWNERSHIP (who frees what):
 *   - argv of the functions: owned by the interpreter, only read. The handler is kept as an OWN copy (val_copy).
 *   - ti_call borrows the function value and the argument: we create and free them. The result is ours too.
 */

/*---- INCLUDES ----*/
#include <Arduino.h>
#include <new>
#include "config.h"
#include "TienInterpreter.h"
#include "scripting/handle/network/http_handle.h"
#include "scripting/module/module_manager.h"
#include "core/core_log.h"
#ifdef USE_MQTT
#include <freertos/semphr.h>
#include <string.h>
#include "services/mqtt/mqtt_task.h"
#endif

/*---- CONFIG ----*/

#define HTTP_DEFAULT_TIMEOUT_MS      5000                  /* Attribute timeout_ms of a new http */
#define HTTP_DEFAULT_CONTENT_TYPE    "application/json"    /* Attribute content_type of a new http */

#ifdef USE_MQTT
#define MQTT_RPC_TIMEOUT_MS          500                   /* ti_call: how long an RPC request or a SHAREDATTR message waits for the script to reach a safe point */
#define MQTT_RPC_MSG_UNKNOWN         "unknown method"      /* No handler */
#define MQTT_RPC_MSG_BUSY            "busy"                /* Script not reached in time, or out of memory */
#define MQTT_RPC_MSG_SCRIPT          "script error"        /* Handler raised an error or returned no {"ok": bool} */
#endif

/*---- STATIC FUNCTION PROTOTYPES ----*/

static value_t *network_http(ti_handle_t handle, value_t **argv, int argc);
#ifdef USE_MQTT
static value_t *network_mqtt_connected(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_update_telemetry(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_update_client_attribute(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_subscribe_rpc(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_unsubscribe_rpc(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_subscribe_shared_attribute(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_unsubscribe_shared_attribute(ti_handle_t handle, value_t **argv, int argc);
static value_t *network_mqtt_get_shared_attribute(ti_handle_t handle, value_t **argv, int argc);
#endif

/*---- STATIC VARIABLES ----*/

#ifdef USE_MQTT
static ti_handle_t       s_mqtt_rpc_handle         = TI_INVALID_HANDLE;  /* Runtime that subscribed the RPC handler */
static value_t          *s_mqtt_rpc_func           = NULL;               /* RPC handler (own copy); NULL: none */
static ti_handle_t       s_mqtt_shared_attr_handle = TI_INVALID_HANDLE;  /* Runtime that subscribed the shared attribute handler */
static value_t          *s_mqtt_shared_attr_func   = NULL;               /* Shared attribute handler (own copy); NULL: none */
static SemaphoreHandle_t s_mqtt_lock               = NULL;               /* Guards the 4 above: written by scripts, read by the MQTT task */
#endif

/*---- PARAMS ----*/

#ifdef USE_MQTT
/** mqtt_subscribe_rpc(handler), mqtt_subscribe_shared_attribute(handler). */
static const param_t s_mqtt_subscribe_rpc_params[] = { PARAM_FUNC("handler"), };
#endif

/*---- FUNCTIONS ----*/

static const ti_builtin_def_t s_network_funcs[] = {
    { "HTTP",                         VAL_HANDLE, NULL,                         0, network_http                         },
#ifdef USE_MQTT
    /* mqtt_update_xxx take (dict values) or (string key, value): -1 = checked by the function */
    { "mqtt_connected",               VAL_BOOL,   NULL,                         0, network_mqtt_connected               },
    { "mqtt_update_telemetry",        VAL_BOOL,   NULL,                        -1, network_mqtt_update_telemetry        },
    { "mqtt_update_client_attribute", VAL_BOOL,   NULL,                        -1, network_mqtt_update_client_attribute },
    { "mqtt_subscribe_rpc",           VAL_VOID,   s_mqtt_subscribe_rpc_params,  1, network_mqtt_subscribe_rpc           },
    { "mqtt_unsubscribe_rpc",         VAL_VOID,   NULL,                         0, network_mqtt_unsubscribe_rpc         },
    { "mqtt_subscribe_shared_attribute",   VAL_VOID, s_mqtt_subscribe_rpc_params, 1, network_mqtt_subscribe_shared_attribute   },
    { "mqtt_unsubscribe_shared_attribute", VAL_VOID, NULL,                        0, network_mqtt_unsubscribe_shared_attribute },
    { "mqtt_get_shared_attribute",         VAL_BYTES, NULL,                       0, network_mqtt_get_shared_attribute         },
#endif
};

/*---- MODULE ----*/

static const ti_module_t s_network_module = {
    "network",                                                      /* name */
    s_network_funcs,                                                /* funcs */
    (int)(sizeof(s_network_funcs) / sizeof(s_network_funcs[0])),    /* func_count */
    NULL,                                                           /* consts: none */
    0                                                               /* const_count */
};

/*---- STATIC FUNCTIONS: HTTP ----*/

/**
 * @brief network.HTTP(): create an http handle; the script sends requests with http.get(url), http.post(url, body)
 *        or their _async versions.
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Unused (no arguments).
 * @param argc Unused.
 * @return Handle value of type "http"; NULL after raising an error.
 */
static value_t *network_http(ti_handle_t handle, value_t **argv, int argc) {
    (void)argv;
    (void)argc;

    // Step 1: the native object; new () runs the HTTPClient and String constructors and zeroes the plain fields
    //         (busy false, on_done and self_value NULL, code 0). nothrow: NULL instead of an exception
    http_handle_t *self = new (std::nothrow) http_handle_t();
    if (self == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "network.HTTP: out of memory");
        return NULL;
    }
    self->timeout_ms   = HTTP_DEFAULT_TIMEOUT_MS;
    self->content_type = HTTP_DEFAULT_CONTENT_TYPE;

    // Step 2: wrap it; on success the value owns self (http_destroy deletes it)
    value_t *v = val_new_handle(self, &g_http_handle_type);
    if (v == NULL) {
        delete self;   // not taken by val_new_handle on failure
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "network.HTTP: out of memory");
        return NULL;
    }
    return v;
}

#ifdef USE_MQTT
/*---- STATIC FUNCTIONS: MQTT HELPERS ----*/

/**
 * @brief Adds one telemetry pair.
 * @param[in]  key Telemetry key.
 * @param[in]  v   Value: int, float, bool or string.
 * @param[out] ok  Receives the result of mqtt_add_telemetry().
 * @return true when the type is supported, false for a container (dict, list, bytes, handle, ...).
 */
static bool mqtt_put_telemetry(const String &key, const value_t *v, bool *ok) {
    switch (v->type) {
        case VAL_INT:    *ok = mqtt_add_telemetry(key, (int)v->int_val);                                 return true;
        case VAL_FLOAT:  *ok = mqtt_add_telemetry(key, (float)v->float_val);                             return true;
        case VAL_BOOL:   *ok = mqtt_add_telemetry(key, (bool)v->bool_val);                               return true;
        case VAL_STRING: *ok = mqtt_add_telemetry(key, v->string_val ? (const char *)v->string_val : ""); return true;
        default:         return false;
    }
}

/**
 * @brief Stores one client attribute (published on ATTR when it changes).
 * @param[in]  key Attribute key.
 * @param[in]  v   Value: int, float, bool or string.
 * @param[out] ok  Receives the result of mqtt_set_attribute().
 * @return true when the type is supported, false for a container (dict, list, bytes, handle, ...).
 */
static bool mqtt_put_attribute(const String &key, const value_t *v, bool *ok) {
    switch (v->type) {
        case VAL_INT:    *ok = mqtt_set_attribute(key, (int)v->int_val);                                 return true;
        case VAL_FLOAT:  *ok = mqtt_set_attribute(key, (float)v->float_val);                             return true;
        case VAL_BOOL:   *ok = mqtt_set_attribute(key, (bool)v->bool_val);                               return true;
        case VAL_STRING: *ok = mqtt_set_attribute(key, v->string_val ? (const char *)v->string_val : ""); return true;
        default:         return false;
    }
}

/**
 * @brief val_dict_foreach callback of mqtt_update_telemetry(dict): skips container values.
 * @param user_context bool*, cleared when one pair is not stored.
 */
static bool mqtt_telemetry_entry(const char *key, value_t *value, void *user_context) {
    bool ok = true;
    if (mqtt_put_telemetry(String(key), value, &ok) && !ok) {
        *(bool *)user_context = false;
    }
    return true;   /* always go on with the next entry */
}

/**
 * @brief val_dict_foreach callback of mqtt_update_client_attribute(dict): skips container values.
 * @param user_context bool*, cleared when one pair is not stored.
 */
static bool mqtt_attribute_entry(const char *key, value_t *value, void *user_context) {
    bool ok = true;
    if (mqtt_put_attribute(String(key), value, &ok) && !ok) {
        *(bool *)user_context = false;
    }
    return true;   /* always go on with the next entry */
}

/**
 * @brief Removes the RPC handler if this runtime holds it (no-op otherwise).
 * @param handle Runtime whose handler is removed.
 */
static void mqtt_clear_rpc(ti_handle_t handle) {
    value_t *old = NULL;

    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    if (s_mqtt_rpc_func != NULL && s_mqtt_rpc_handle == handle) {
        old = s_mqtt_rpc_func;
        s_mqtt_rpc_func = NULL;
    }
    xSemaphoreGive(s_mqtt_lock);

    val_free(old);   // outside the lock (val_free(NULL) does nothing)
}

/**
 * @brief Reads the RPC handler's answer {"ok": bool, "msg": string}.
 * @param[in]  result   Value returned by the handler (may be NULL).
 * @param[out] msg      Receives "msg" ("" stays when missing), or "script error".
 * @param[in]  msg_size Size of msg in bytes, including NUL.
 * @return The "ok" entry; false when result is not a dict with a bool "ok".
 */
static bool mqtt_read_result(value_t *result, char *msg, size_t msg_size) {
    value_t *ok_val = NULL;
    value_t *msg_val = NULL;

    // Step 1: "ok" must be there, as a bool
    if (result == NULL || result->type != VAL_DICT ||
        val_dict_get(result->dict_val, "ok", &ok_val) != TI_OK || ok_val->type != VAL_BOOL) {
        val_free(ok_val);
        LOG_WARNING("network.mqtt: the RPC handler must return {\"ok\": bool, \"msg\": string}");
        strlcpy(msg, MQTT_RPC_MSG_SCRIPT, msg_size);
        return false;
    }
    bool ok = ok_val->bool_val;
    val_free(ok_val);

    // Step 2: "msg" is optional: msg stays "" when it is missing or not a string
    if (val_dict_get(result->dict_val, "msg", &msg_val) == TI_OK &&
        msg_val->type == VAL_STRING && msg_val->string_val != NULL) {
        strlcpy(msg, msg_val->string_val, msg_size);
    }
    val_free(msg_val);
    return ok;
}

/**
 * @brief mqtt_rpc_handler_t: calls the script's RPC handler with the request payload, on the MQTT task.
 * @param[in]  id       Request id (unused: the MQTT task publishes the response).
 * @param[in]  payload  Request JSON, not NUL-terminated.
 * @param[in]  length   Payload length in bytes.
 * @param[out] msg      Reason when refused; "" on entry.
 * @param[in]  msg_size Size of msg in bytes, including NUL.
 * @return "ok" of the response.
 */
static bool mqtt_on_rpc(const char *id, const uint8_t *payload, unsigned int length,
                        char *msg, size_t msg_size) {
    (void)id;

    // Step 1: own copy of the handler under the lock (a script may replace or remove it meanwhile)
    ti_handle_t handle = TI_INVALID_HANDLE;
    value_t *func = NULL;
    bool subscribed = false;
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    if (s_mqtt_rpc_func != NULL) {
        subscribed = true;
        handle = s_mqtt_rpc_handle;
        func = val_copy(s_mqtt_rpc_func);
    }
    xSemaphoreGive(s_mqtt_lock);

    if (!subscribed) {
        strlcpy(msg, MQTT_RPC_MSG_UNKNOWN, msg_size);
        return false;
    }

    // Step 2: call it with the payload as bytes (val_new_bytes copies it); ti_call borrows both values
    ti_status_t status = TI_ERR_NO_MEMORY;
    value_t *result = NULL;
    value_t *arg = (func != NULL) ? val_new_bytes(payload, (int)length) : NULL;
    if (arg != NULL) {
        value_t *args[1] = { arg };
        status = ti_call(handle, func, args, 1, &result, MQTT_RPC_TIMEOUT_MS);
    }
    val_free(arg);
    val_free(func);

    // Step 3: a failed call. Errors raised INSIDE the handler are logged by the runtime itself.
    const char *fail = NULL;
    if (status == TI_ERR_STALE_HANDLE || status == TI_ERR_INTERRUPTED) {
        mqtt_clear_rpc(handle);             /* the script ended or is stopping */
        fail = MQTT_RPC_MSG_UNKNOWN;
    } else if (status == TI_ERR_TIMEOUT || status == TI_ERR_NO_MEMORY) {
        fail = MQTT_RPC_MSG_BUSY;
    } else if (status != TI_OK) {
        fail = MQTT_RPC_MSG_SCRIPT;
    }
    if (fail != NULL) {
        val_free(result);
        strlcpy(msg, fail, msg_size);
        return false;
    }

    // Step 4: the returned dict
    bool ok = mqtt_read_result(result, msg, msg_size);
    val_free(result);
    return ok;
}

/**
 * @brief Removes the shared attribute handler if this runtime holds it (no-op otherwise).
 * @param handle Runtime whose handler is removed.
 */
static void mqtt_clear_shared_attr(ti_handle_t handle) {
    value_t *old = NULL;

    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    if (s_mqtt_shared_attr_func != NULL && s_mqtt_shared_attr_handle == handle) {
        old = s_mqtt_shared_attr_func;
        s_mqtt_shared_attr_func = NULL;
    }
    xSemaphoreGive(s_mqtt_lock);

    val_free(old);   // outside the lock (val_free(NULL) does nothing)
}

/**
 * @brief mqtt_shared_attr_handler_t: calls the script's shared attribute handler with the payload, on
 *        the MQTT task. No response: its return value is not used.
 * @param[in] payload JSON with all the shared attributes, not NUL-terminated.
 * @param[in] length  Payload length in bytes.
 */
static void mqtt_on_shared_attr(const uint8_t *payload, unsigned int length) {
    // Step 1: own copy of the handler under the lock (a script may replace or remove it meanwhile)
    ti_handle_t handle = TI_INVALID_HANDLE;
    value_t *func = NULL;
    bool subscribed = false;
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    if (s_mqtt_shared_attr_func != NULL) {
        subscribed = true;
        handle = s_mqtt_shared_attr_handle;
        func = val_copy(s_mqtt_shared_attr_func);
    }
    xSemaphoreGive(s_mqtt_lock);

    if (!subscribed) return;

    // Step 2: call it with the payload as bytes (val_new_bytes copies it); ti_call borrows both values
    ti_status_t status = TI_ERR_NO_MEMORY;
    value_t *result = NULL;
    value_t *arg = (func != NULL) ? val_new_bytes(payload, (int)length) : NULL;
    if (arg != NULL) {
        value_t *args[1] = { arg };
        status = ti_call(handle, func, args, 1, &result, MQTT_RPC_TIMEOUT_MS);
    }
    val_free(arg);
    val_free(func);
    val_free(result);

    // Step 3: a failed call. Errors raised INSIDE the handler are logged by the runtime itself.
    if (status == TI_ERR_STALE_HANDLE || status == TI_ERR_INTERRUPTED) {
        mqtt_clear_shared_attr(handle);     /* the script ended or is stopping */
    } else if (status == TI_ERR_TIMEOUT || status == TI_ERR_NO_MEMORY) {
        LOG_WARNING_STR("network.mqtt: shared attributes not delivered to the script (status %d)", (int)status);
    }
}

/*---- STATIC FUNCTIONS: MQTT ----*/

/**
 * @brief Function network.mqtt_connected(): broker connection open.
 * @return Bool value.
 */
static value_t *network_mqtt_connected(ti_handle_t handle, value_t **argv, int argc) {
    (void)handle;
    (void)argv;
    (void)argc;
    return val_new_bool(is_mqtt_connected());
}

/**
 * @brief Function network.mqtt_update_telemetry(dict values) / (string key, value): add telemetry (DATA).
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Arguments. Owned by the interpreter, only read.
 * @param argc Argument count: 1 (dict) or 2 (key, value).
 * @return Bool value: true if every pair was stored (a container value in the dict is skipped);
 *         NULL after raising an error.
 */
static value_t *network_mqtt_update_telemetry(ti_handle_t handle, value_t **argv, int argc) {
    // Form 1: one dict, add every entry
    if (argc == 1 && argv[0]->type == VAL_DICT) {
        bool all_ok = true;
        val_dict_foreach(argv[0]->dict_val, mqtt_telemetry_entry, &all_ok);
        return val_new_bool(all_ok);
    }

    // Form 2: (string key, value)
    if (argc != 2) {
        ti_raise_error(handle, TI_ERR_INVALID_ARG, "network.mqtt_update_telemetry: expects (dict values) or (string key, value), got %d args", argc);
        return NULL;
    }
    if (argv[0]->type != VAL_STRING) {
        ti_raise_error(handle, TI_ERR_TYPE_MISMATCH, "network.mqtt_update_telemetry: key must be a string");
        return NULL;
    }
    bool ok = false;
    if (!mqtt_put_telemetry(String(argv[0]->string_val), argv[1], &ok)) {
        ti_raise_error(handle, TI_ERR_TYPE_MISMATCH, "network.mqtt_update_telemetry: value must be int, float, bool or string");
        return NULL;
    }
    return val_new_bool(ok);
}

/**
 * @brief Function network.mqtt_update_client_attribute(dict values) / (string key, value): store client
 *        attributes (ATTR).
 * @param handle Calling runtime handle, used to raise errors.
 * @param argv Arguments. Owned by the interpreter, only read.
 * @param argc Argument count: 1 (dict) or 2 (key, value).
 * @return Bool value: true if every pair was stored (a container value in the dict is skipped);
 *         NULL after raising an error.
 */
static value_t *network_mqtt_update_client_attribute(ti_handle_t handle, value_t **argv, int argc) {
    // Form 1: one dict, set every entry
    if (argc == 1 && argv[0]->type == VAL_DICT) {
        bool all_ok = true;
        val_dict_foreach(argv[0]->dict_val, mqtt_attribute_entry, &all_ok);
        return val_new_bool(all_ok);
    }

    // Form 2: (string key, value)
    if (argc != 2) {
        ti_raise_error(handle, TI_ERR_INVALID_ARG, "network.mqtt_update_client_attribute: expects (dict values) or (string key, value), got %d args", argc);
        return NULL;
    }
    if (argv[0]->type != VAL_STRING) {
        ti_raise_error(handle, TI_ERR_TYPE_MISMATCH, "network.mqtt_update_client_attribute: key must be a string");
        return NULL;
    }
    bool ok = false;
    if (!mqtt_put_attribute(String(argv[0]->string_val), argv[1], &ok)) {
        ti_raise_error(handle, TI_ERR_TYPE_MISMATCH, "network.mqtt_update_client_attribute: value must be int, float, bool or string");
        return NULL;
    }
    return val_new_bool(ok);
}

/**
 * @brief Function network.mqtt_subscribe_rpc(func handler): the calling script handles the RPC requests.
 * @details Replaces the handler of any script (one handler for the device).
 * @param handle Calling runtime handle (stored so the MQTT task can reach the script later).
 * @param argv Arguments: (handler). Owned by the interpreter, only read.
 * @param argc Argument count (unused).
 * @return Void value; NULL after raising an error.
 */
static value_t *network_mqtt_subscribe_rpc(ti_handle_t handle, value_t **argv, int argc) {
    (void)argc;

    // Step 1: an empty function value ('func f;') has nothing to call
    if (val_func_name(argv[0]) == NULL) {
        ti_raise_error(handle, TI_ERR_INVALID_ARG, "network.mqtt_subscribe_rpc: expects a defined function");
        return NULL;
    }

    // Step 2: own copy of the handler (argv is freed after this call), made before taking the lock
    value_t *func = val_copy(argv[0]);
    if (func == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "network.mqtt_subscribe_rpc: out of memory");
        return NULL;
    }

    // Step 3: take the place of the current handler, whichever script it belongs to
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    value_t *old = s_mqtt_rpc_func;
    s_mqtt_rpc_handle = handle;
    s_mqtt_rpc_func = func;
    xSemaphoreGive(s_mqtt_lock);

    val_free(old);   // outside the lock (val_free(NULL) does nothing)
    return val_new_void();
}

/**
 * @brief Function network.mqtt_unsubscribe_rpc(): remove the RPC handler if the calling script holds it.
 * @param handle Calling runtime handle.
 * @param argv Unused.
 * @param argc Unused.
 * @return Void value.
 */
static value_t *network_mqtt_unsubscribe_rpc(ti_handle_t handle, value_t **argv, int argc) {
    (void)argv;
    (void)argc;
    mqtt_clear_rpc(handle);
    return val_new_void();
}

/**
 * @brief Function network.mqtt_subscribe_shared_attribute(func handler): the calling script handles the
 *        shared attributes messages.
 * @details Replaces the handler of any script (one handler for the device).
 * @param handle Calling runtime handle (stored so the MQTT task can reach the script later).
 * @param argv Arguments: (handler). Owned by the interpreter, only read.
 * @param argc Argument count (unused).
 * @return Void value; NULL after raising an error.
 */
static value_t *network_mqtt_subscribe_shared_attribute(ti_handle_t handle, value_t **argv, int argc) {
    (void)argc;

    // Step 1: an empty function value ('func f;') has nothing to call
    if (val_func_name(argv[0]) == NULL) {
        ti_raise_error(handle, TI_ERR_INVALID_ARG, "network.mqtt_subscribe_shared_attribute: expects a defined function");
        return NULL;
    }

    // Step 2: own copy of the handler (argv is freed after this call), made before taking the lock
    value_t *func = val_copy(argv[0]);
    if (func == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "network.mqtt_subscribe_shared_attribute: out of memory");
        return NULL;
    }

    // Step 3: take the place of the current handler, whichever script it belongs to
    xSemaphoreTake(s_mqtt_lock, portMAX_DELAY);
    value_t *old = s_mqtt_shared_attr_func;
    s_mqtt_shared_attr_handle = handle;
    s_mqtt_shared_attr_func = func;
    xSemaphoreGive(s_mqtt_lock);

    val_free(old);   // outside the lock (val_free(NULL) does nothing)
    return val_new_void();
}

/**
 * @brief Function network.mqtt_unsubscribe_shared_attribute(): remove the shared attribute handler if
 *        the calling script holds it.
 * @param handle Calling runtime handle.
 * @param argv Unused.
 * @param argc Unused.
 * @return Void value.
 */
static value_t *network_mqtt_unsubscribe_shared_attribute(ti_handle_t handle, value_t **argv, int argc) {
    (void)argv;
    (void)argc;
    mqtt_clear_shared_attr(handle);
    return val_new_void();
}

/**
 * @brief Function network.mqtt_get_shared_attribute(): the last SHAREDATTR payload received, for a script
 *        that starts after it came (the topic is retained: the broker sends it at every connect).
 * @param handle Calling runtime handle.
 * @param argv Unused.
 * @param argc Unused.
 * @return Bytes value (a copy); null when none was received yet; NULL after raising an error.
 */
static value_t *network_mqtt_get_shared_attribute(ti_handle_t handle, value_t **argv, int argc) {
    (void)argv;
    (void)argc;

    // Step 1: copy the payload out of the MQTT client into a temporary buffer (too big for the stack)
    uint8_t *buf = (uint8_t *)malloc(MQTT_SHARED_ATTR_MAX_LEN);
    if (buf == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "network.mqtt_get_shared_attribute: out of memory");
        return NULL;
    }
    unsigned int length = mqtt_get_shared_attr(buf, MQTT_SHARED_ATTR_MAX_LEN);

    // Step 2: bytes value (val_new_bytes copies), null when none was received yet
    value_t *result = (length == 0) ? val_new_null() : val_new_bytes(buf, (int)length);
    free(buf);

    if (result == NULL) {
        ti_raise_error(handle, TI_ERR_NO_MEMORY, "network.mqtt_get_shared_attribute: out of memory");
    }
    return result;
}
#endif // USE_MQTT

/*---- PUBLIC FUNCTIONS ----*/

/**
 * @brief Make the module importable by scripts ('import network;'); with USE_MQTT, also take the RPC
 *        requests of the MQTT task.
 */
void network_module_init(void) {
#ifdef USE_MQTT
    s_mqtt_lock = xSemaphoreCreateMutex();
    if (s_mqtt_lock == NULL) {
        LOG_ERROR("network module: cannot create the MQTT lock");
        return;
    }
#endif
    if (!ti_register_module(&s_network_module)) {
        LOG_ERROR("network module: registration failed");
        return;
    }
#ifdef USE_MQTT
    mqtt_set_rpc_handler(mqtt_on_rpc);   /* answers "unknown method" itself until a script subscribes */
    mqtt_set_shared_attr_handler(mqtt_on_shared_attr);
#endif
}
