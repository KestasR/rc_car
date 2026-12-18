# RC_CAR

Firmware for a two-motor, Wi-Fi controlled RC car on an ESP32-S3-DevKitC-1
(N16R8), built with ESP-IDF v6.1.

- Wi-Fi setup with the Android **ESP BLE Provisioning** app
- OTA updates and a status page at `http://rc-car.local`
- Differential steering through an L9110S driver (in progress)

See [docs/PLAN.md](docs/PLAN.md) for goals and phases and
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) for the design.

## Build

```powershell
pwsh -NoProfile -File tools/idf.ps1 build
pwsh -NoProfile -File tools/idf.ps1 -p COM10 flash monitor
```

Set the provisioning and web passwords in `idf.py menuconfig` → *RC_CAR*
before building; they are not stored in the repository.
