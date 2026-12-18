# AGENTS.md: RC_CAR (ESP-IDF)

This file is the single source of truth for AI coding agents working in this
repository. It follows Espressif's "AI Agent Coding for ESP-IDF" workshop
(https://developer.espressif.com/workshops/ai-agent-coding-for-esp-idf/assignment-2/).
Keep it in sync when the target SoC, ESP-IDF version or conventions change.

## Project facts

| Item | Value |
|---|---|
| Project root | this directory (top-level `CMakeLists.txt`, `project(RC_CAR)`) |
| ESP-IDF version | v6.1 (EIM install at `C:\esp\v6.1\esp-idf`) |
| Target SoC | `esp32s3` (see `sdkconfig.defaults`) |
| Board | ESP32-S3-DevKitC-1 N16R8: 16 MB flash, 8 MB octal PSRAM |
| Serial port | `COM10` (UART) — confirm with the user before every flash |
| Host OS | Windows 11, PowerShell 7 |
| Application component | `main/` (`main.c`, entry point `app_main`) |

When the version or target cannot be confirmed from the files above, say so
instead of guessing.

## Discover the project first

- Find the project root by the top-level `CMakeLists.txt` that calls `project(...)`.
- Read the README, CI config, `sdkconfig.defaults*`, `idf_component.yml`
  manifests and partition tables before choosing commands.
- Use `idf.py create-project <PROJECT_NAME>` to scaffold new projects instead of
  writing scaffold files by hand.

## Environment and documentation

- Prefer the EIM CLI when it is installed: `eim --version`, `eim list`,
  `eim select <ESP_IDF_VERSION>`, `eim run "idf.py <command>" <ESP_IDF_VERSION>`.
  Run `eim install -i <ESP_IDF_VERSION>` only when the user authorizes it and
  `eim wizard` only when they ask for an interactive install.
- On this machine only the EIM GUI is installed, so use the repository wrapper,
  which loads the v6.1 environment and then runs `idf.py`:

  ```powershell
  pwsh -NoProfile -File tools/idf.ps1 <idf.py arguments>
  ```

- Take `IDF_PATH` from `eim list` or `C:\Espressif\tools\eim_idf.json`. Never
  guess paths.
- Prefer `idf.py` over raw CMake or Ninja.
- Use documentation that matches v6.1 (the Espressif docs MCP server, or
  `https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32s3/`). Do not use
  "latest" docs for APIs that differ between versions.

## Standard commands

| Purpose | Command |
|---|---|
| Build | `pwsh -NoProfile -File tools/idf.ps1 build` |
| Reconfigure | `pwsh -NoProfile -File tools/idf.ps1 reconfigure` |
| Menuconfig (interactive, user only) | `idf.py menuconfig` in an ESP-IDF terminal |
| Flash | `pwsh -NoProfile -File tools/idf.ps1 -p COM10 flash` |
| Monitor | `pwsh -NoProfile -File tools/idf.ps1 -p COM10 monitor` |
| Flash and monitor | `pwsh -NoProfile -File tools/idf.ps1 -p COM10 flash monitor` |
| Size report | `pwsh -NoProfile -File tools/idf.ps1 size` |

`idf.py set-target <TARGET>` deletes `build/`, renames `sdkconfig` to
`sdkconfig.old` and reconfigures. Ask the user first, and don't run a
`fullclean` after it.

## Configuration and generated files

- Never edit `sdkconfig` directly (it is generated and git-ignored). Put defaults
  in `sdkconfig.defaults`, and per-target overrides in for example
  `sdkconfig.defaults.esp32s3`. A per-target file only applies if the base
  `sdkconfig.defaults` exists.
- `Kconfig` / `Kconfig.projbuild` define options, not values. After changing
  them, ask before running `reconfigure`.
- Never edit `build/`, `managed_components/` or `dependencies.lock` by hand.

## Components and code conventions

- Search the ESP Component Registry before writing a driver or library yourself.
- Add dependencies with `idf.py add-dependency "namespace/component^<VERSION>"`
  (add `--component=<NAME>` or `--path=<PATH>` when the dependency is not for
  `main`).
- Create local components with `idf.py create-component -C components <name>`.
  Put public headers in `include/` and declare `REQUIRES` / `PRIV_REQUIRES`.
- Keep the entry point `void app_main(void)`.
- Use `ESP_LOGI/W/E` with a per-file `TAG` instead of `printf`.
- Handle every `esp_err_t` explicitly (`ESP_ERROR_CHECK` only where a failure
  should stop the program).
- Use FreeRTOS tasks, queues and timers instead of busy loops, and don't block
  without yielding.

## Validation

- Match the checks to the change. Docs-only changes need no build. Firmware,
  Kconfig and manifest changes need a successful `build`.
- Run host tests before hardware tests when they exist.
- Do not flash just because a port is present. Before flashing, confirm the
  port, the target, and that the device may be overwritten. Never assume a port
  or baud rate.
- A green build is not the definition of done: check the acceptance criteria.
- Report the exact commands run, the ESP-IDF version, the target and the tests
  run. Name anything that was not validated.

## Safety and collaboration

- Keep changes narrow.
- Ask before `fullclean`, deleting files, `erase-flash`, any eFuse command or
  broad config regeneration.
- Do not commit build outputs or `managed_components/`.
- No secrets (Wi-Fi passwords, keys, tokens) in source. Use Kconfig options with
  empty defaults, or NVS.
- Check partition table and OTA implications before changing flash layout.
  Flash size is 16 MB; `partitions.csv` has two 4 MB OTA slots with app rollback.
  Changing the layout needs one full USB flash.

## Specialized guidance (skills)

Installed with `npx skills add` (sources pinned in `skills-lock.json`):

- `.claude/skills/esp-idf/SKILL.md`: build, flash, monitor, debugging, Component Registry.
- `.claude/skills/esp-idf-components/SKILL.md`: creating and packaging components.

Optional for migrations: `npx skills add pedrominatel/awesome-esp-ai@esp-idf-v6-migration`.

## Spec files (optional workflow)

For larger features, keep `docs/ARCHITECTURE.md`, `docs/PLAN.md` and
`docs/STEP.md`. Then ask: "Read docs/PLAN.md, docs/ARCHITECTURE.md and
docs/STEP.md, then implement accordingly."
