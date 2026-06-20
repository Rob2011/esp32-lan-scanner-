# REST API

Base URL: `http://<scanner-ip>/` or `http://<hostname>.local/` (default hostname
`esp32-lanscanner`). All JSON endpoints send `Access-Control-Allow-Origin: *`.

---

## `GET /devices`

Full list of every device the scanner knows about, plus a `scanner` summary block.

### Example response

```json
{
  "scanner": {
    "ip": "192.168.8.50",
    "gateway": "192.168.8.1",
    "subnet": "255.255.255.0",
    "hostname": "esp32-lanscanner",
    "uptime_s": 4521,
    "last_scan": "2026-06-19T13:30:02",
    "time_synced": true,
    "device_count": 37,
    "online_count": 24
  },
  "devices": [
    {
      "mac": "A2:CE:FC:A3:B5:F9",
      "mdns": "iPhone",
      "name": "iPhone",
      "ip": "192.168.8.159",
      "online": true,
      "first_seen": "2026-05-01T09:12:33",
      "first_seen_epoch": 1746083553,
      "last_seen": "2026-06-19T13:30:02",
      "last_seen_epoch": 1750339802,
      "online_since": "2026-06-19T07:01:10",
      "online_duration_s": 23332,
      "online_duration": "6h 28m 52s",
      "total_online_s": 998877
    }
  ]
}
```

### `scanner` fields

| Field | Type | Description |
|---|---|---|
| `ip` | string | Scanner's own IP |
| `gateway` | string | Default gateway (useful for client‑side reverse‑DNS) |
| `subnet` | string | Subnet mask |
| `hostname` | string | Configured hostname |
| `uptime_s` | number | Seconds since boot |
| `last_scan` | string | ISO timestamp of the last completed scan |
| `time_synced` | bool | Whether NTP time is valid |
| `device_count` | number | Total known devices |
| `online_count` | number | Currently online devices |

### `devices[]` fields

| Field | Type | Description |
|---|---|---|
| `mac` | string | MAC address (uppercase, colon‑separated) — the stable key |
| `mdns` | string | mDNS name, if learned (may be empty) |
| `name` | string | `mdns` if present, otherwise a `knownNames` entry, else empty |
| `ip` | string | Last known IP |
| `online` | bool | Online state (after debounce) |
| `first_seen` | string | ISO timestamp first ever seen |
| `first_seen_epoch` | number | Same, as Unix epoch |
| `last_seen` | string | ISO timestamp last seen online |
| `last_seen_epoch` | number | Same, as Unix epoch |
| `online_since` | string | ISO timestamp the current online session started (empty if offline) |
| `online_duration_s` | number | Current session length in seconds |
| `online_duration` | string | Human‑readable current session length |
| `total_online_s` | number | Cumulative online time across sessions |

---

## `GET /online`

Identical shape to `/devices`, but the `devices` array only contains devices that
are currently online. The `scanner` block still reports totals for everything.

---

## `GET /status`

Lightweight scanner health, without the device list.

```json
{
  "ip": "192.168.8.50",
  "hostname": "esp32-lanscanner",
  "uptime_s": 4521,
  "last_scan": "2026-06-19T13:30:02",
  "scanning": false,
  "time_synced": true,
  "device_count": 37,
  "online_count": 24,
  "rssi": -57,
  "free_heap": 201044
}
```

---

## `GET /scan`

Schedules an immediate scan (the next loop iteration picks it up). Returns:

```json
{ "ok": true, "msg": "scan ingepland" }
```

---

## `GET /`

A small HTML status page with the current counts and links to the JSON endpoints.
Intended for quick manual checks in a browser.
