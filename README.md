# ESP32 LAN Scanner

A tiny ESP32 firmware that watches your local network. It periodically scans the
subnet with ARP, keeps a per‑MAC history (online/offline, first seen, last seen,
online duration), and serves everything as JSON over a small REST interface.

It is designed to feed the companion **[LAN Watch](#homey-integration)** app for
Homey Pro, but the JSON API is generic and works with anything that can do an
HTTP GET (Home Assistant, Node‑RED, a dashboard, a script, …).

![platform](https://img.shields.io/badge/platform-ESP32-blue)
![framework](https://img.shields.io/badge/framework-Arduino-teal)
![license](https://img.shields.io/badge/license-MIT-green)

## Features

- **ARP‑based discovery** — finds devices even when they don't answer ping, by
  reading the ESP32's own ARP table via lwIP. Non‑blocking state machine, so the
  web server stays responsive while scanning.
- **Per‑device history** — first seen, last seen, current online duration and
  cumulative online time, kept per MAC address.
- **Offline debounce** — a device is only marked offline after a few missed scans,
  to avoid flapping.
- **Persistent** — history is stored in LittleFS and survives reboots (writes are
  throttled to protect the flash).
- **NTP time** — timestamps in your local timezone (DST aware).
- **mDNS** — advertises itself as `<hostname>.local` and picks up mDNS names of
  other devices on the network.
- **Simple REST/JSON API** — `/devices`, `/online`, `/status`, `/scan`, plus a
  small HTML status page on `/`.
- **CORS enabled** — JSON endpoints send `Access-Control-Allow-Origin: *`.

## Hardware

Any ESP32 with Wi‑Fi works. Developed and tested on an **ESP32‑C6**, but it also
runs on a classic ESP32 dev module. The scanner must be on the **same subnet /
Wi‑Fi** as the devices you want to see.

## How it works

The ESP32 walks every host address in its subnet and sends ARP requests in small
batches (the ARP table holds ~10 entries, so the firmware sends, waits, reads, and
repeats). Any host that replies ends up in the ARP table with its MAC address;
that's what gets recorded. Because raw lwIP calls are used, they are wrapped in
`LOCK_TCPIP_CORE()` / `UNLOCK_TCPIP_CORE()` — required on the current
arduino‑esp32 core, otherwise the chip asserts and reboots.

Reverse‑DNS / friendly naming is intentionally left to the **client** (for example
the Homey app), which is better placed to query the router. The firmware does
expose any mDNS name it learns.

## Getting started (Arduino IDE)

1. Install the **ESP32 boards** (Boards Manager → "esp32" by Espressif). Core 3.x
   is recommended; an ESP32‑C6 requires core 3.x.
2. Install the **ArduinoJson** library (Library Manager → "ArduinoJson" by Benoit
   Blanchon, v7.x).
3. Open `esp32_lan_scanner/esp32_lan_scanner.ino`.
4. Fill in your Wi‑Fi details near the top of the file:
   ```cpp
   const char* WIFI_SSID     = "YOUR_WIFI_NAME";
   const char* WIFI_PASSWORD = "YOUR_WIFI_PASSWORD";
   const char* HOSTNAME      = "esp32-lanscanner";
   ```
   > ⚠️ Don't commit your real credentials. Keep them local, or split them into a
   > `secrets.h` (already in `.gitignore`).
5. Select your board (e.g. *ESP32C6 Dev Module*) and the correct port, then
   **Upload**.
6. Open the Serial Monitor at **115200 baud**. It prints the assigned IP. Browse to
   `http://<that-ip>/` to see the status page, or `http://<that-ip>/devices` for
   the JSON.

## Getting started (PlatformIO)

A `platformio.ini` is included for convenience.

```bash
pio run -e esp32dev            # classic ESP32 (mainline platform)
pio run -e esp32dev -t upload
```

For the **ESP32‑C6**, use the [pioarduino](https://github.com/pioarduino/platform-espressif32)
platform (mainline PlatformIO does not ship a recent enough arduino‑esp32 for the
C6). See the commented `esp32-c6` section in `platformio.ini`.

## Configuration

All settings live in the `CONFIG` block at the top of the sketch:

| Constant | Default | Meaning |
|---|---|---|
| `WIFI_SSID` / `WIFI_PASSWORD` | — | Your Wi‑Fi credentials |
| `HOSTNAME` | `esp32-lanscanner` | Wi‑Fi + mDNS hostname (`<hostname>.local`) |
| `TZ_INFO` | `CET-1CEST,...` | POSIX timezone string (default: NL, DST aware) |
| `NTP_SERVER_1/2` | `time.nl`, `pool.ntp.org` | NTP servers |
| `SCAN_INTERVAL_MS` | `60000` | Time between full subnet scans |
| `BATCH_SIZE` | `5` | ARP requests per batch (keep ≤ ARP table size) |
| `ARP_WAIT_MS` | `120` | Wait for ARP replies per batch |
| `OFFLINE_AFTER_MISSES` | `3` | Missed scans before a device is marked offline |
| `MAX_HOSTS` | `1024` | Safety cap for large subnets |
| `SAVE_MIN_INTERVAL_MS` | `300000` | Minimum time between flash writes |
| `knownNames` | empty | Optional MAC → friendly name map |

## REST API

| Method | Path | Description |
|---|---|---|
| GET | `/` | HTML status page |
| GET | `/devices` | Full device list (JSON) — **use this** |
| GET | `/online` | Only online devices (JSON) |
| GET | `/status` | Scanner status (JSON) |
| GET | `/scan` | Schedule an immediate scan |

Full field reference and example responses are in **[docs/API.md](docs/API.md)**.

```bash
curl http://esp32-lanscanner.local/devices
```

## Homey integration

This firmware is the data source for the **LAN Watch** Homey Pro app. In that app
you add the scanner as a device (paste `http://<scanner-ip>`), after which Homey
polls `/devices`, lets you validate trusted devices, and alerts you when an
unvalidated device appears online. The firmware needs no changes for this.

## Troubleshooting

- **Reboot loop with an assert about "lock TCPIP core"** — you're on a core that
  enforces TCPIP core locking; this firmware already wraps lwIP calls in
  `LOCK_TCPIP_CORE()`. Make sure you flashed *this* version and selected the right
  board.
- **Boot banner shows a different chip than expected** — double‑check the selected
  board matches your hardware (e.g. ESP32‑C6 vs classic ESP32).
- **No devices found** — confirm the ESP32 is on the same subnet as your devices,
  and that the network isn't isolating clients (guest/AP isolation).
- **Timestamps empty or wrong** — NTP hadn't synced yet; give it a moment, and
  check the device can reach the NTP servers.

## License

MIT — see [LICENSE](LICENSE).
