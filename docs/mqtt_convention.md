# MQTT Convention (`mqtt_convention.md`)

The agreement between the devices (this framework) and the IoT System server app on the
company MQTT broker: which topic carries which kind of value, and the payload format.

---

## 1. Topic Form

```text
IOT-MONITOR/<MAC>/<CHANNEL>
```

| Part | Rule | Example |
|---|---|---|
| `IOT-MONITOR` | Fixed root of every topic | |
| `<MAC>` | Wi-Fi station MAC of the chip, 12 upper-case hex digits, no `:` | `2884851D5A74` |
| `<CHANNEL>` | One of the channels below; may have more levels (`ALARM/<code>`, `RPC/REQ/<id>`) | `DATA` |

The server handles a MAC only after a device with this MAC was created in the app; the
messages of other MACs are dropped.

---

## 2. Choosing a Channel

The question that decides: **who decides the value, and must the device still know it
after it was off?**

| What | Written by | Channel |
|---|---|---|
| A measurement whose history is needed (charts, reports, alarm rules) | the device | `DATA` |
| The **real** current state of the device (relay is on, set value in use, `rssi`) | the device only | `ATTR` |
| A **wanted** value set from outside, that the device must follow, also after a restart | server, app, third parties (the device only reads) | `SHAREDATTR` |
| An action done once, now (`reboot`, `start_cycle`, `reset_counter`) | the server | `RPC/REQ` -> `RPC/RES` |

Each channel has one writer side, so it is always clear which value is "asked" and which
is "really in use". After the device applies a `SHAREDATTR` value or an RPC, it reports
the result in `ATTR`; pages and other parties show `ATTR`, not the request.

`SHAREDATTR` and RPC both go to the device; the difference:

| | RPC | `SHAREDATTR` |
|---|---|---|
| Carries | an order: "do X" | a value: "key = Y" |
| Retained | no | yes |
| Device offline | message lost, the server reports an error at once | the device gets the value when it connects |
| Device restarts | not run again | the retained value is received and applied again |
| Received twice | done twice | no harm (`upper_sv = 60` twice is still 60) |
| Answer | `RPC/RES` with `ok` / `msg` | none: the result is seen in `ATTR` |

---

## 3. Payload Format (DATA, ATTR, SHAREDATTR)

One JSON object, UTF-8, flat (one level of keys):

```json
{"upper_pv": 60, "upper_mv": 42.2, "mode": "AUTO", "heater_on": true}
```

| Item | Rule |
|---|---|
| Key | 1..64 characters; case-sensitive (`upper_pv` and `Upper_PV` are two keys) |
| Value | number (integer or decimal), `true` / `false` (saved as 1 / 0), or text (at most 400 characters) |
| Not allowed | `null`, arrays `[...]`, nested objects `{...}`, `NaN` / `Infinity` |
| Time stamp | Not sent by the device: the server stamps the message when it receives it (the same time for every key of one message) |

A message with one value that breaks a rule is refused whole: none of its keys is saved.

---

## 4. Channels

### `STATUS`: online / offline

```text
IOT-MONITOR/2884851D5A74/STATUS    online
```

- Direction: device -> server. Retained. Plain text, not JSON.
- `online`: published by the device right after it connects.
- `offline`: the device's Will (given in CONNECT, retained), published by the broker
  when the device stops answering (about 1.5 x keepalive).
- Server: keeps online / offline of each device; on `offline` it also notes the time
  it learned it (last seen). Right after the server (re)subscribes, the broker sends
  the retained status of every device.

### `DATA`: telemetry (values to keep, with history)

```text
IOT-MONITOR/2884851D5A74/DATA    {"upper_pv": 60, "upper_sv": 60, "sole_pv": 53}
```

- Direction: device -> server. Not retained.
- For: the measurements of the machine, whose history is needed for charts, reports and
  alarm rules (temperatures, set values, counters...).
- Server: every message is saved: one row per key in `IOT_TELEMETRY`, with the time stamp.
  The latest value of each key is also kept for the live pages.
- Send only what must be kept: every key of every message is a row in the database.

### `ATTR`: client attributes (the real state of the device, no history)

```text
IOT-MONITOR/2884851D5A74/ATTR    {"rssi": -56, "freeHeap": 126068, "relay": true}
```

- Direction: device -> server. Written only by the device.
- For: values where only the current one matters: board health (`rssi`, `freeHeap`,
  `uptime`), IP, serial, and the real state after a `SHAREDATTR` value or an RPC was
  applied (`relay`, `upper_sv` in use...).
- What the board tells about itself (`ip`, `fw`, `board`, `reset_reason`...) goes here
  too: there is **no `INFO` channel** (decided 2026-12-10; the server drops `INFO`).
- Server: keeps the latest value of each key (`IOT_ATTRIBUTES`, scope `CLIENT`): a new
  message overwrites only the keys it holds, the other keys keep their value. So a
  message may hold **only the changed keys**.
- Retained: not needed by the server (it keeps the values itself). Only useful for a
  third party reading straight from the broker; then each message must hold all the
  attributes (a retained topic keeps only its last message).
- A key the device stops sending stays on the server until the device is deleted.

### `SHAREDATTR`: shared attributes (wanted values, set from outside)

```text
IOT-MONITOR/2884851D5A74/SHAREDATTR    {"upper_sv": 60, "mode": "AUTO"}
```

- Direction: server / app / third parties -> device. **The device only reads it**
  (subscribes), never publishes it.
- Retained, so the device gets the values when it connects and after every restart.
- Each message holds **all** the shared attributes of the device (a retained topic keeps
  only its last message). A party changing one key publishes the whole set with its key
  changed (it reads the retained message first). The last message wins.
- Device: on each message, apply every key it knows (ignore the others), then report the
  real values in `ATTR`.
- Server: subscribes it like the device and saves every message it receives, from
  any party (itself included: the web page's changes are published, then saved when
  they come back), in `IOT_ATTRIBUTES`, scope `SHARED`.

Example: the web page sets `upper_sv` to 60 while the Chamber has no power. The broker
keeps `{"upper_sv": 60, ...}`; when the Chamber starts, it subscribes, gets 60, applies
it, then publishes `ATTR {"upper_sv": 60}`.

### `RPC/REQ/<id>` and `RPC/RES/<id>`: commands

```text
IOT-MONITOR/2884851D5A74/RPC/REQ/17    {"method": "set_relay", "params": {"on": true}}
IOT-MONITOR/2884851D5A74/RPC/RES/17    {"ok": true, "msg": ""}
```

| Item | Rule |
|---|---|
| Request topic | `IOT-MONITOR/<MAC>/RPC/REQ/<id>`, server -> device, QoS 1, **not retained** (else the broker would send an old order again at each connect) |
| Response topic | `IOT-MONITOR/<MAC>/RPC/RES/<id>`, device -> server, QoS 1, not retained |
| `<id>` | Given by the server (an increasing integer). The device does not read it: it copies the part after `RPC/REQ/` to `RPC/RES/` |
| Device subscribes | `IOT-MONITOR/<MAC>/RPC/REQ/+` |
| Request payload | `{"method": "<name>", "params": {...}}`; `method` 1..64 characters, case-sensitive; `params` always an object (`{}` when none) |
| Response payload | `{"ok": true, "msg": ""}` or `{"ok": false, "msg": "<short reason>"}` |

Device rules:

1. Every request gets **exactly one** response, also an unknown method
   (`{"ok": false, "msg": "unknown method"}`). Standard `msg` on failure:
   `"unknown method"`, `"bad params"`, `"busy"`.
2. The response carries no data: on `ok = true` the server does not use `msg`. The new
   state goes to `ATTR`, where every party sees it.
3. Answer fast (under 1..2 s). A long action (a cycle, OTA...) answers `ok` as soon as
   it is accepted; its result is reported later in `ATTR` / `DATA`.
4. `reboot`: publish the response first, then restart.
5. Requests are not kept: one sent while the device is offline is lost (clean session).

Server rules (for the server app):

- Device `offline` (`STATUS`) -> error at once, no request sent.
- Waits at most N seconds (e.g. 10) per request -> "device did not answer"; a response
  arriving later is dropped (its id is no longer waited for).
- One-way or two-way is only whether the server waits: the device always answers.

Example of a full exchange:

```text
server -> .../RPC/REQ/17   {"method": "set_relay", "params": {"on": true}}
device -> .../RPC/RES/17   {"ok": true, "msg": ""}
device -> .../ATTR         {"relay": true}      <- the web button shows this value

server -> .../RPC/REQ/18   {"method": "format_disk", "params": {}}
device -> .../RPC/RES/18   {"ok": false, "msg": "unknown method"}
```

---

## 5. Not Decided Yet

Not described in this document until decided:

- `ALARM/<code>`: published by the framework (see
  `src/services/mqtt/mqtt_task.cpp`), not handled by the server app yet.
- The list of RPC methods and shared attribute keys: decided per device profile.
