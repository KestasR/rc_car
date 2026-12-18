# STEP: current task — verify phases 1–3 on the board

Phases 1–3 (BLE provisioning, OTA, status web UI) build cleanly but have not
run on hardware yet. Verify them before starting phase 4 (RC control).

## Preparation (user)

1. `idf.py menuconfig` → *RC_CAR*: set `RC_PROV_PASSWORD` and `RC_WEB_PASSWORD`
   (at least 8 characters each). They stay in the git-ignored `sdkconfig`.
2. Confirm port (COM10) and that the board may be overwritten. The new
   partition table needs one full USB flash:
   `pwsh -NoProfile -File tools/idf.ps1 -p COM10 flash monitor`

## Checks

| # | Check | Expected | Result |
|---|---|---|---|
| 1 | Boot log | 16 MB flash, 8 MB PSRAM, app version, QR code, `PROV_RCCAR_XXXXXX` | ✅ 2026-12-18 |
| 2 | Provision with *ESP BLE Provisioning* (scan QR, enter password, pick network) | Log: secure session, credentials received, IP address | ✅ 2026-12-18 (after username fix, `48ffdc7`) |
| 3 | Reset the board | Reconnects without the app | ✅ 2026-12-18 |
| 4 | Open `http://rc-car.local/` (or the IP) | Status page, values refresh every 2 s | ✅ 2026-12-18 |
| 5 | Wrong password on *Upload* / *Forget Wi-Fi* | "wrong password", nothing changes | ✅ 2026-12-18 |
| 6 | Change something visible (e.g. commit, so `git describe` changes), build, upload `build/RC_CAR.bin` | Restart, version changes, partition switches `ota_0` ↔ `ota_1`, state `valid` | ✅ 2026-12-18 (`7c53675` uploaded, pending → confirmed) |
| 7 | Upload a file that is not an RC_CAR image | Rejected right away, car keeps running | ✅ 2026-12-18 (rejected at header: magic 0x6d, 0 bytes written) |
| 8 | Upload an image that never confirms itself (e.g. Wi-Fi unreachable), then reset | Bootloader rolls back to the previous version | ⏭ skipped (confirm step verified in check 6) |
| 9 | Hold BOOT 3 s, or *Forget Wi-Fi* | Restarts into provisioning | ✅ 2026-12-18 |

## Done when

All checks pass, or failures are written down here with logs, and fixed.
Then replace this file with the first phase 4 task (drive component).
