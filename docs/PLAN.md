# PLAN: RC_CAR

What we are building and why. Update this file when goals or constraints change.

## Goal

A two-motor RC car controlled over Wi-Fi from an Android phone. The ESP32-S3
drives both motors through an L9110S driver board, steers by running the two
motors at different speeds (differential / tank steering), monitors the 2S
LiPo battery and stops safely when the link is lost.

Before any driving code, the car gets a maintainable base: Wi-Fi provisioning
from a phone, OTA updates, and a status web page.

## Phases

| # | Phase | Result |
|---|---|---|
| 0 | Repository and docs | Own git repo (`github.com/KestasR/rc_car`), specs up to date |
| 1 | Startup + BLE provisioning | Wi-Fi set up with the Android **ESP BLE Provisioning** app; car reconnects after reboot |
| 2 | OTA + rollback | `ota_update` component; a bad image rolls back automatically (partition table already added in phase 1) |
| 3 | Status web UI + OTA upload | `http://rc-car.local` shows status; upload a new `.bin` from the browser |
| 4 | Phone control + output test | `drive` and `failsafe` components; phone page with joystick and output test panel over WebSocket. Outputs checked with a logic analyzer, driver **not** connected |
| 5 | Driver and motors | Wire the ABRDV05, set motor direction (invert flags), tune max duty and reversing, first drive |
| 6 | Battery monitoring | Divider on GPIO 1, warn/cutoff, voltage shown on the phone |

Each phase is one `docs/STEP.md` task, one successful build and one commit.

## Hardware

| Part | Choice | Notes |
|---|---|---|
| Controller | ESP32-S3-DevKitC-1 **N16R8** | 16 MB quad flash, 8 MB octal PSRAM |
| Motors | 2 × DC motor (left, right) | brushed, one per side |
| Motor driver | ABRDV05 board, 2 × L9110S | one L9110S per motor, 2 inputs each (IA, IB), no enable pin |
| Steering | differential | no servo: turn by running left/right at different speeds |
| Power | 2S LiPo (7.4 V nominal, 8.4 V full, ~6.4 V empty) | within L9110S supply range (2.5–12 V) |
| Regulation | buck converters to 5 V and 3.3 V | ESP32 fed from the regulated rail, never from the battery directly; common ground with the driver |
| Battery sense | voltage divider to an ADC1 pin | proposed 100 kΩ / 33 kΩ: 8.4 V → 2.08 V at the pin |
| Remote | Android phone over Wi-Fi | |
| Buttons | on-board BOOT (GPIO0) | hold 3 s at runtime → forget Wi-Fi, provision again |

### L9110S control (per motor)

| IA | IB | Motor |
|---|---|---|
| PWM | L | forward, speed = duty |
| L | PWM | reverse, speed = duty |
| L | L | stop (coast) |
| H | H | stop (brake) |

Each motor needs 2 GPIOs, so the drive uses 4 GPIOs and 4 LEDC PWM channels.

**Pull-downs:** fit 10 kΩ from each of the 4 driver inputs to GND. The GPIOs
float while the ESP32 resets and boots, and a floating L9110S input can make a
motor twitch. Phase 4 measures the pins during reset with a logic analyzer to
confirm whether they are needed.
L9110S limits: about 800 mA continuous and 1.5 A peak per channel. Check the
motors' stall current against this.

## Fixed constraints

| Item | Value |
|---|---|
| Framework | ESP-IDF v6.1 |
| Target SoC | ESP32-S3 (`esp32s3`) |
| Language | C, entry point `void app_main(void)` |
| Secrets | None in source: Kconfig options with empty defaults, or NVS |
| Unusable GPIOs | 26–32 (flash), 33–37 (octal PSRAM on N16R8), 19–20 (USB), 43–44 (UART0 console) |
| Avoid | strapping pins 0 (except as the BOOT button), 3, 45, 46; on-board RGB LED pin (48 or 38, depending on board revision) |

## Decisions

- **Provisioning**: BLE, Android app *ESP BLE Provisioning*, Registry component
  `espressif/network_provisioning` (ESP-IDF v6 removed `wifi_provisioning`).
  Security 2 (SRP6a): username `wifiprov` (the app default), password from Kconfig.
- **Network**: the car joins only the provisioned network (home Wi-Fi or the
  phone's hotspot). Re-provision to switch. No SoftAP of its own.
- **OTA**: upload a `.bin` in the web UI, password-protected. Two OTA slots
  with app rollback. Pulling from GitHub Releases may come later.
- **Web UI**: `esp_http_server` with an embedded page, reachable through mDNS
  at `rc-car.local`. The same server later hosts the RC control WebSocket.
- **Phone control (phase 4)**: web page `/drive` with joystick and an output
  test panel in the phone's browser,
  WebSocket commands. No Android app of our own.
- **Failsafe timeout**: 500 ms without a command → stop.
- **PWM**: LEDC, 20 kHz (inaudible), 10-bit duty.
- **Pins** (set through Kconfig): GPIO 11/12 = left IA/IB, GPIO 13/14 =
  right IA/IB, GPIO 1 (ADC1_CH0) = battery sense. Battery sense must be on
  ADC1 (GPIO 1–10): ADC2 is unusable while Wi-Fi is on.
- **Battery thresholds**: warn at 7.0 V (3.5 V/cell), cutoff at 6.6 V
  (3.3 V/cell), filtered so motor load dips don't trigger it.

## Out of scope (for now)

- Pulling OTA images from GitHub Releases.
- Sensors, cameras, autonomous driving.

## Open questions

- [x] **WebSocket login**: reuse the web UI password (sent as the first message).
- [ ] **Hostname**: change `kestas_rc` to `kestas-rc`. Underscores are not valid in
      hostnames, and Android and some routers refuse to resolve them.
- [ ] **Motor direction**: is either motor mounted mirrored? (phase 5, set in Kconfig)
- [ ] **Speed limit / modes**, lights, horn? (phase 5)
- [ ] **Divider resistors**: 100 kΩ / 33 kΩ, or what is on hand? (phase 6)
