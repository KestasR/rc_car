# STEP: current task — Phase 1, startup and BLE provisioning

One focused task for the agent. Replace this file when the task is done.

## Task

1. Add Registry dependencies to `main`:
   `espressif/network_provisioning^1.1.0` and `espressif/qrcode`.
2. `sdkconfig.defaults`: enable Bluetooth with NimBLE and protocomm security 2.
3. `main/Kconfig.projbuild`: `RC_PROV_PASSWORD` (string, empty default). The
   build must stop with a clear message if it is empty.
4. Create `components/net_prov` with `net_prov_start()` and
   `net_prov_wait_connected(TickType_t)`, as described in
   [ARCHITECTURE.md](ARCHITECTURE.md#provisioning-phase-1):
   NVS init (erase/retry), netif, event loop, Wi-Fi STA, BLE provisioning with
   security 2, device name `PROV_RCCAR_XXXX`, QR code in the log, reconnect with
   backoff, BOOT (GPIO0) 3 s long-press → forget credentials and restart.
5. `main/main.c`: per-file `TAG`; log chip model, cores, flash size, PSRAM size,
   IDF version and app version; start `net_prov`; log the IP when connected.

## Acceptance criteria

- `pwsh -NoProfile -File tools/idf.ps1 build` succeeds with no new warnings.
- No secrets in source; no `printf`; every `esp_err_t` is handled.
- On hardware (only after the user confirms port and device): the log shows
  16 MB flash and 8 MB PSRAM and a QR code; the ESP BLE Provisioning app
  provisions the car; after a reboot it reconnects without the app; BOOT held
  3 s starts provisioning again.
