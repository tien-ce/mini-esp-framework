# Global functions

Available in every script without `import`.

[Back to the API index](README.md)

| Group | Functions |
| :--- | :--- |
| [Console](#console) | `print`, `print_info`, `print_warning`, `print_error`, `print_debug` |
| [Timing](#timing) | `delay` |
| [Files](#files) | `file_read`, `file_exists`, `file_remove` |
| [Web UI](#web-ui) | `web_ui_update` |
| [Older functions](#older-functions) | `get_device_ip`, `get_device_info`, `run_script`, `script_run` |
| [Removed functions](#removed-functions) | what replaces `file_write`, `get_json...`, `http_get`, `http_post`, `mqtt_...`, `is_none` |

---

## Console

```c
print(value, ...);
print_info(value, ...);      // same as print
print_warning(value, ...);
print_error(value, ...);
print_debug(value, ...);
```

- Joins the arguments without a separator and logs them at the matching level.
- Accepts `string`, `int`, `float` (2 decimals), `bool` and `null`.
- A `list`, `dict`, `bytes` or handle prints a placeholder (`<print: unprintable type N>`). Use `to_string()` for a list or dict.

## Timing

### `void delay(int ms)`

Pauses the script for `ms` milliseconds. Events, signal handlers and other scripts keep running during the wait.

| `ms` | Wait |
| :--- | :--- |
| `> 0` | `ms` milliseconds |
| `-1` | Until the script is stopped |
| `0`, other values `< 0` | None, returns at once |

`delay(-1)` keeps a script alive that only reacts to events, without a `while (true)` loop:

```c
import hardware as hw;

void on_object(int duration_ms) {
    print("Object: ", duration_ms, " ms");
}

handle photo = hw.PE_SENSOR();
photo.open(1, on_object);
delay(-1);    // on_object runs on each object until the script is stopped
```

## Files

One-call access to LittleFS. To write a file, use the [`file` handle](modules/storage/file.md).

| Function | Returns | On failure |
| :--- | :--- | :--- |
| `file_read(string path)` | `string`, the whole file | `null` (not found, not mounted) |
| `file_exists(string path)` | `bool` | `false` |
| `file_remove(string path)` | `bool` | `false` |

## Web UI

### `bool web_ui_update(string element_id, value)` / `bool web_ui_update(dict values)`

Updates elements of the web template page. Values are `int`, `float`, `bool` or `string`. In the dict form, each key is an element id and other value types are skipped.

## Older functions

They still work, but new scripts should use the replacement.

| Function | Use instead | Notes |
| :--- | :--- | :--- |
| `get_device_info()` | [`system.info()`](modules/system/README.md) | Also has network fields: `ip`, `hostname`, `ssid`, `wifi_connected`, `rssi`, `mqtt_connected`, `mac`, plus `model`, `fw_version`, `uptime`, `free_heap` |
| `get_device_ip()` | no replacement yet | Current IP, `""` when not connected |
| `run_script(name, code)`, `script_run(name, code)` | [`system.run(path, priority)`](modules/system/README.md) | Runs source code from a string. Always returns `true`, even when the script did not start |

## Removed functions

A module, a handle or the language does the same. A script that still calls one stops with an error: the name is not defined.

| Removed | Use instead |
| :--- | :--- |
| `file_write(path, data)` | [`storage.FILE()`](modules/storage/file.md): `open(path, "w")`, `write(data)`, `close()` |
| `get_json(json, key)`, `get_json_as_string / int / float / bool` | `from_json(json)` of the language: the whole text as a `dict`, then `d["key"]` |
| `http_get(url)`, `http_post(url, data [, type])` | [`network.HTTP()`](modules/network/http.md): `get(url)`, `post(url, body)`, attributes `code`, `payload`, `content_type` |
| `mqtt_update(...)` | [`network.mqtt_update_telemetry(...)`](modules/network/README.md#mqtt) |
| `mqtt_set_attribute(...)` | [`network.mqtt_update_client_attribute(...)`](modules/network/README.md#mqtt) |
| `mqtt_alarm(...)` | none: the MQTT convention has no alarm channel |
| `is_none(value)` | `value == null` |
