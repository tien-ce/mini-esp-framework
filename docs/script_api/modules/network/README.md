# Module `network`

Requests to other machines on the network, and the MQTT link to the server.

[Back to the API index](../../README.md)

```c
import network;
```

## Handles

| Create with | Handle | Use it for |
| :--- | :--- | :--- |
| `network.HTTP()` | [`http`](http.md) | HTTP GET and POST, waiting for the answer or with a callback |

## MQTT

Only in firmware built with MQTT. The device has one broker connection, kept by the firmware (server and port set with
the `MQTT_SERVER` and `MQTT_PORT` commands), so these are plain functions, not a handle. Topics and payloads follow
[docs/mqtt_convention.md](../../../mqtt_convention.md).

| Function | Returns | Description |
| :--- | :--- | :--- |
| `mqtt_connected()` | `bool` | The broker connection is open |
| `mqtt_update_telemetry(string key, value)`<br>`mqtt_update_telemetry(dict values)` | `bool` | Telemetry for the next `DATA` message, sent every MQTT interval |
| `mqtt_update_client_attribute(string key, value)`<br>`mqtt_update_client_attribute(dict values)` | `bool` | Real state of the device on `ATTR`, sent within about 1 s when a value changes |
| `mqtt_subscribe_rpc(func handler)` | void | Handle the RPC requests of the server |
| `mqtt_unsubscribe_rpc()` | void | Stop handling them (only the script that subscribed) |

- Values are `int`, `float`, `bool` or `string`. In the dict form, other value types are skipped.
- The `bool` result is `true` when every pair was stored.
- Setting a client attribute to the value it already has sends nothing.

### RPC requests

The handler gets the request payload `{"method": "<name>", "params": {...}}` as `bytes` and returns
`{"ok": bool, "msg": string}`, which the firmware publishes as the response.

```c
dict on_rpc(bytes payload) {
    dict req = from_json(payload.to_text());
    if (req["method"] == "set_relay") {
        // ...
        network.mqtt_update_client_attribute("relay", true);
        return {"ok": true, "msg": ""};
    }
    return {"ok": false, "msg": "unknown method"};
}

network.mqtt_subscribe_rpc(on_rpc);
```

- The device has **one** handler: the last `mqtt_subscribe_rpc` wins, also over another script.
- The MQTT task waits for the handler: keep it short (under 1 s), no `delay()`, HTTP or long loops.
- Answers made by the firmware itself:

| Case | Response |
| :--- | :--- |
| No handler, or its script ended | `{"ok": false, "msg": "unknown method"}` |
| The script was not reached within 500 ms | `{"ok": false, "msg": "busy"}` |
| The handler raised an error, or returned no `bool` `"ok"` | `{"ok": false, "msg": "script error"}` |

## Examples

- [`examples/network/http/`](../../../../examples/network/http)
- [`examples/network/mqtt/mqtt.ti`](../../../../examples/network/mqtt/mqtt.ti)
