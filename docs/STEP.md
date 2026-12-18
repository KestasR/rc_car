# STEP: current task — Phase 4, phone control and output test (driver NOT connected)

One focused task for the agent. Replace this file when the task is done.

> Phases 1–3 were verified on the board on 2026-12-18: 8 of 9 checks passed,
> the rollback test was skipped. The checklist is in git history (`git log docs/STEP.md`).

## Goal

Control the car from the phone and prove with a logic analyzer that all four
motor outputs behave correctly **before** the ABRDV05/L9110S driver is
connected. See [ARCHITECTURE.md](ARCHITECTURE.md#rc-control-phase-4-outputs-phase-5-motors-phase-6-battery)
for the protocol and safety rules.

## Task

1. **`components/drive`** (`idf.py create-component -C components drive`)
   - LEDC, 20 kHz, 10-bit, 4 channels on one timer. Pins from Kconfig
     (defaults GPIO 11 = LA, 12 = LB, 13 = RA, 14 = RB).
   - `drive_init()` sets all outputs low. `main` calls it before `net_prov_start()`.
   - API: `drive_init()`, `drive_set(throttle, steering)`, `drive_stop()`,
     `drive_test_set(ch, duty)`, `drive_get_outputs(out[4])`, `drive_set_mode(mode)`.
   - `drive_set` applies the mixer, the L9110S mapping, the invert flags and the
     max duty. Reversing passes through 0 (at least one PWM period with both inputs low).
   - The API only posts to a queue. One drive task owns LEDC and applies the commands.
   - Enforced in `drive`: never both inputs of one motor active.
2. **`components/failsafe`**
   - FreeRTOS software timer, timeout from Kconfig (500 ms).
   - `failsafe_feed()` on every valid command. On timeout → `drive_stop()` and
     the state is reported as `failsafe: true` until the next valid command.
   - Also stop on WebSocket close and when an OTA upload starts (`web_ui` calls
     `drive_stop()` before `ota_update_begin()`).
3. **`web_ui`**
   - `CONFIG_HTTPD_WS_SUPPORT=y` in `sdkconfig.defaults`.
   - `/ws` handler: auth as the first message (same password as the web UI),
     one controlling client, JSON messages as in ARCHITECTURE.md. Status
     about 5 Hz to all authenticated clients. Malformed or out-of-range
     command → ignore it and stop.
   - `/drive` page (embedded `www/drive.html`): password field, touch joystick,
     *Drive* / *Test* mode switch, test panel with 4 sliders (LA, LB, RA, RB,
     0–100 %) and a *Stop all* button, live readout of the 4 applied duties
     and the failsafe state. While a control is held the page sends every 50 ms.
   - Link to `/drive` from the status page.
4. **Kconfig** (`main/Kconfig.projbuild`, menu *RC_CAR → Drive*): motor pins,
   invert left / right, PWM frequency, max duty %, failsafe timeout ms.

## Acceptance (driver NOT connected, logic analyzer on GPIO 11–14, GND to board GND)

| # | Check | Expected | Result |
|---|---|---|---|
| 1 | `pwsh -NoProfile -File tools/idf.ps1 build` | Passes, no new warnings | Pass 2026-12-18: 0 compiler warnings; the 5 CMake warnings come from IDF's own `esp_wifi`/`wpa_supplicant`. App 0x13af10 bytes, 69 % of the slot free |
| 2 | Capture from reset: power-up, EN button, OTA restart | No pulses on 11–14 during boot; low from `drive_init()` on. Note any floating level → decide on 10 kΩ pull-downs | |
| 3 | Test panel: each channel at 0 / 25 / 50 / 100 % | 20 kHz ±1 %, duty within ±1 %, only the selected pin active | |
| 4 | Test panel: set LA, then LB (same for RA, RB) | Never both inputs of one motor active; the other drops to 0 | |
| 5 | Joystick full forward / full reverse | Forward: LA + RA PWM, LB/RB low. Reverse: the mirror | |
| 6 | Joystick half throttle + steering left / right | Left/right duty follow the mixer (scaled, ratio kept) | |
| 7 | Full forward → full reverse quickly | Both inputs of each motor low for ≥ 1 PWM period between directions | |
| 8 | Close the tab / phone Wi-Fi off / release and stop sending | All outputs low within 500 ms; page shows failsafe | |
| 9 | Second phone or browser connects while the first drives | Gets status, its commands are ignored | |
| 10 | Start an OTA upload while driving | Outputs low before the upload starts | |
| 11 | Wrong password on the drive page | Commands ignored, outputs stay low | |

## Notes for the hardware test

- Found on the board: in ESP-IDF v6.1 the HTTP server completes the WebSocket
  handshake itself and does **not** call the `/ws` handler for it (older
  examples rely on that call). `ws_drive.c` therefore registers a client on its
  first frame. Before this fix every login was silently dropped.
- Pinout and analyzer hookup: `/drive` → *Pinout*. Drawn from the GPIOs the
  firmware was built with; defaults LA/LB/RA/RB = J1-17…20, GND = J1-22.
- First flash of phase 4 can go over OTA (status page): the partition table is unchanged.
- `HTTPD_WS_SUPPORT` is forced on by the hidden Kconfig symbol `RC_WEB_WS`, so
  an existing `sdkconfig` needs no menuconfig run.
- Check 4: hold LA with one finger and press LB with another. The page keeps
  sending both, so the outputs alternate (each change with a 20 ms both-low
  gap), but LA and LB are never high at the same time.
- Check 8 ("release"): the page sends `t=0, s=0` once on release, then stops
  sending; the failsafe trips 500 ms later.
- The joystick is clamped to a circle: full steering at half throttle is reachable.

## Done when

All checks pass, or failures are written down here with captures/logs and
fixed. Then replace this file with phase 5: connect the driver and motors.
