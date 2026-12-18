# ARCHITECTURE: RC_CAR

How the firmware is structured. See [PLAN.md](PLAN.md) for hardware, phases
and decisions.

## System overview

```
Android phone                                    ESP32-S3 N16R8
┌──────────────────────────┐                    ┌──────────────────────────────────────────┐
│ ESP BLE Provisioning app │ ──BLE (once)─────▶ │ net_prov  ── Wi-Fi STA ──▶ router/hotspot │
│ browser: status / OTA    │ ◀──HTTP (LAN)────▶ │ web_ui ── ota_update ──▶ ota_0 / ota_1    │
│ browser: /drive (phase 4)│ ◀──WebSocket─────▶ │ web_ui ── drive_cmd ──▶ [queue] ──▶ drive │
└──────────────────────────┘                    │ failsafe ──STOP──▶ drive   battery ──▶ …  │
                                                └──────────────────── 4 × LEDC PWM ─────────┘
                                                                         │
                                                     ABRDV05 (2 × L9110S) ── 2S LiPo
```

## Components

```
RC_CAR/
├── main/                    app_main: startup log, start components in order
└── components/
    ├── net_prov/            phase 1: NVS, Wi-Fi STA, BLE provisioning, BOOT re-provision
    ├── ota_update/          phase 2: write and activate OTA images, rollback handling
    ├── web_ui/              phase 3: HTTP server, mDNS, status page, OTA upload; phase 4: /drive page + WebSocket (ws_drive.c)
    ├── drive/               phase 4: differential mixer + L9110S motor control (LEDC)
    ├── failsafe/            phase 4: stop the car when commands stop arriving
    └── battery/             phase 6: battery voltage, warn and cut off when low
```

Created with `idf.py create-component -C components <name>`, public headers in
`include/`, dependencies declared with `REQUIRES` / `PRIV_REQUIRES`.

| Component | Responsibility | Talks to |
|---|---|---|
| `main` | Log chip/flash/PSRAM/version, start components, mark the app valid when healthy | all |
| `net_prov` | NVS init, netif, event loop, Wi-Fi STA. Starts BLE provisioning if no credentials. Reconnects with backoff. BOOT long-press or API call → forget credentials and restart | event group (connected) |
| `ota_update` | `begin/write/finish/abort` around `esp_ota_*`, image header check, set boot partition, `mark_valid` | `app_update` |
| `web_ui` | HTTP server, mDNS `rc-car.local`, status page + JSON, OTA upload, re-provision endpoint, Basic auth on POSTs | `ota_update`, `net_prov` |
| `drive` | Only owner of the motor GPIOs. Mix throttle + steering into left/right, clamp, set L9110S inputs | hardware |
| `failsafe` | FreeRTOS timer reset by each valid command; timeout or disconnect → STOP | `drive` |
| `battery` | ADC1 oneshot + calibration, averaged; warn and cut off | `drive`, `web_ui` |

### Registry dependencies

| Component | Used by |
|---|---|
| `espressif/network_provisioning` | `net_prov` |
| `espressif/qrcode` | `net_prov` (provisioning QR code in the serial log) |
| `espressif/mdns` | `web_ui` |
| `espressif/cjson` | `web_ui` (WebSocket messages; cJSON left ESP-IDF core in v6) |

## Startup sequence

1. `main` logs chip, flash and PSRAM size, IDF and app version.
2. `net_prov_start()`: NVS → netif → event loop → Wi-Fi. If not provisioned,
   advertise BLE as `PROV_RCCAR_XXXX` (last MAC bytes) and print the QR code.
   When done, release the BLE memory.
3. Wait for an IP address (`net_prov_wait_connected()`).
4. `web_ui_start()`: HTTP server + mDNS.
5. `ota_update_mark_valid()`: confirms a freshly updated image. If the app
   crashes or resets before this, the bootloader rolls back to the previous slot.

## Provisioning (phase 1)

- Transport BLE (NimBLE), security 2 (SRP6a). Username `wifiprov` (the app default), password from
  Kconfig `RC_PROV_PASSWORD` (empty default; the build stops if it is empty).
  Salt and verifier are generated at runtime with `esp_srp_gen_salt_verifier()`.
- Wrong Wi-Fi credentials from the app → reset the provisioning state machine
  so the app can try again.
- Re-provision: hold BOOT (GPIO0) 3 s, or `POST /api/reprovision` →
  `network_prov_mgr_reset_wifi_provisioning()` and restart.

## Flash layout (`partitions.csv`, 16 MB)

Added in phase 1, because the app with BLE (~1.1 MB) no longer fits the
default 1 MB single-app partition.

| Name | Type | Offset | Size |
|---|---|---|---|
| nvs | data/nvs | 0x9000 | 24K |
| otadata | data/ota | 0xF000 | 8K |
| phy_init | data/phy | 0x11000 | 4K |
| ota_0 | app/ota_0 | 0x20000 | 4M |
| ota_1 | app/ota_1 | 0x420000 | 4M |
| (free) | | 0x820000 | ~7.9M, reserved for later (e.g. storage) |

`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE=y`. Changing this layout needs one
full USB flash.

## Web UI (phase 3)

| Endpoint | Purpose | Auth |
|---|---|---|
| `GET /` | Status page (embedded HTML/JS), polls `/api/status` every 2 s | none |
| `GET /api/status` | JSON: app/IDF version, build date, uptime, reset reason, running/next partition, OTA state, free internal and PSRAM heap, SSID, RSSI, IP | none |
| `POST /api/ota` | Raw `.bin` body, streamed in chunks into `ota_update`, then restart | Basic |
| `POST /api/reprovision` | Forget Wi-Fi and restart into provisioning | Basic |
| `GET /drive` | Phone control page (embedded): joystick, mode switch, output test panel, live output readout, pinout picture of the DevKitC-1 headers with live duty and logic analyzer hookup | none (page only) |
| `GET /ws` | WebSocket: drive/test commands in, output state out (phase 4) | first message |

Basic auth username `admin`, password from Kconfig `RC_WEB_PASSWORD` (empty
default; the build stops if it is empty).

## RC control (phase 4 outputs, phase 5 motors, phase 6 battery)

### Data

```c
typedef struct {
    int16_t throttle;   // -1000 (full reverse) .. +1000 (full forward)
    int16_t steering;   // -1000 (full left)    .. +1000 (full right)
} drive_cmd_t;
```

### WebSocket protocol (`/ws`, JSON text frames)

| Direction | Message | Meaning |
|---|---|---|
| phone → car | `{"auth":"<base64 admin:password>"}` | Must be first. Browsers can't set headers on a WebSocket, so the web password goes in the first message. Everything else is ignored until it is accepted |
| car → phone | `{"auth":true,"pins":{"LA":11,"LB":12,"RA":13,"RB":14}}` or `{"auth":false}` | Answer to the auth message. On success it carries the motor GPIOs (Kconfig) for the pinout picture |
| phone → car | `{"mode":"drive"\|"test"}` | Switch mode. Every switch stops all outputs first |
| phone → car | `{"stop":true}` | *Stop all* button: all outputs low |
| phone → car | `{"t":<-1000..1000>,"s":<-1000..1000>}` | Joystick (drive mode), sent about every 50 ms. Also feeds the failsafe |
| phone → car | `{"test":{"ch":"LA"\|"LB"\|"RA"\|"RB","duty":<0..1000>}}` | Test mode: set one output directly. Setting one input of a motor forces the other input of that motor to 0. Also feeds the failsafe |
| car → phone | `{"mode":…,"out":{"LA":d,"LB":d,"RA":d,"RB":d},"failsafe":bool,"control":bool}` | About 5 Hz: duty actually applied (0..1000), failsafe state, and whether this client is the one in control |
| car → phone | `{"vbat":<mV>,"state":"ok"\|"low"\|"cutoff"}` | About 1 Hz, phase 6 |

Only one client controls the car. A second authenticated client gets the
status messages but its commands are ignored until the first one disconnects;
then the next authenticated client to send a command takes control. Before
login a client can neither move nor stop the car. Malformed or out-of-range
commands from the controlling client stop all outputs.

Output names: `LA`/`LB` = left motor IA/IB, `RA`/`RB` = right motor IA/IB.

### Drive logic

1. Mixing: `left = throttle + steering`, `right = throttle - steering`; if
   either exceeds ±1000, scale both down by the same factor.
2. Per motor (L9110S, no enable pin): speed `> 0` → PWM on IA, IB low;
   `< 0` → IA low, PWM on IB; `0` → both low. Per-motor invert flag.
3. LEDC, 20 kHz, 10-bit, 4 channels on one timer. Max duty caps every output
   (drive and test mode). Test mode ignores the invert flags: it addresses pins.
4. Reversing (also in test mode): both inputs of that motor low for 20 ms
   before the other input turns on.

### Tasks

- The WebSocket handler only posts to the command queue. A motion command is
  only accepted if the failsafe timer could be restarted (`failsafe_feed()`).
- OTA upload: `web_ui` calls `failsafe_trip()` and waits (`drive_stop_wait()`)
  until the outputs are low before `ota_update_begin()`.
- `drive` blocks on the queue and is the only code touching motor outputs.
- `failsafe` is a FreeRTOS software timer posting STOP.
- `battery` is a low-priority periodic task (100 ms samples, ~1 s average).

### Safety rules

- All outputs low in `drive_init()`, before Wi-Fi starts, and on every error path.
- Test mode is covered by the failsafe exactly like drive mode.
- Never both inputs of one motor active (enforced in `drive`, not in the page).
- Stop on failsafe timeout, Wi-Fi disconnect, WebSocket close, malformed command,
  or the start of an OTA upload.
- Battery cutoff: stop and refuse commands until the voltage recovers above
  the warn level (hysteresis).
- Pass through zero (or ramp) when reversing at high duty.

## Configuration (Kconfig)

| Option | Default | Phase |
|---|---|---|
| `RC_PROV_PASSWORD` | empty (must be set) | 1 |
| `RC_WEB_PASSWORD` | empty (must be set) | 3 |
| `RC_HOSTNAME` | `rc-car` | 3 |
| Motor GPIOs (left IA/IB, right IA/IB) | 11, 12, 13, 14 | 4 |
| Invert left / right motor | n / n | 4 |
| PWM frequency | 20000 Hz | 4 |
| Max duty (%) | 100 | 4 |
| Failsafe timeout | 500 ms | 4 |
| `CONFIG_HTTPD_WS_SUPPORT` (sdkconfig.defaults) | y | 4 |
| Battery ADC GPIO (ADC1 only) | 1 | 6 |
| Divider R1 / R2 | 100000 / 33000 Ω | 6 |
| Battery warn / cutoff | 7000 / 6600 mV | 6 |

## Conventions

- `ESP_LOGI/W/E` with a per-file `TAG`; no `printf`.
- Handle every `esp_err_t`; `ESP_ERROR_CHECK` only where failure must stop the program.
- Pins, tunables and secrets come from Kconfig, not literals.
