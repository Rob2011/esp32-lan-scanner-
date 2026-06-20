# Changelog

All notable changes to this project are documented here. The format is based on
[Keep a Changelog](https://keepachangelog.com/), and the project aims to follow
[Semantic Versioning](https://semver.org/).

## [1.0.0] - 2026-06-19

### Added
- ARP-based subnet scanning via lwIP with a non-blocking state machine.
- Per-MAC history: first seen, last seen, online-since, current and cumulative
  online duration.
- Offline debounce (`OFFLINE_AFTER_MISSES`).
- Persistent storage in LittleFS with throttled writes.
- NTP time with local timezone (DST aware).
- mDNS self-advertising (`<hostname>.local`) and mDNS name learning.
- REST/JSON API: `/devices`, `/online`, `/status`, `/scan`, and an HTML status
  page on `/`. CORS enabled on JSON endpoints.
- Optional `knownNames` MAC → friendly-name map.

### Notes
- lwIP calls are wrapped in `LOCK_TCPIP_CORE()` / `UNLOCK_TCPIP_CORE()`, required
  on the current arduino-esp32 core.
