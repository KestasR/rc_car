# CLAUDE.md

@AGENTS.md

## Claude Code specifics

- Run every `idf.py` command through the wrapper: `pwsh -NoProfile -File tools/idf.ps1 <args>`.
  A plain `idf.py` fails because the shell has no ESP-IDF environment.
- `monitor` never exits on its own. When asked to observe runtime output, run it
  in the background and stop it when you have enough output. Don't run
  `menuconfig` (it is interactive): edit `sdkconfig.defaults` and ask the user to
  run menuconfig if needed.
- The `espressif-docs` MCP server (`.mcp.json`) provides version-matched
  Espressif documentation. Prefer it to web search for ESP-IDF APIs. The first
  time, the user must authenticate it with `/mcp` (GitHub login).
- Skills: `esp-idf` and `esp-idf-components` in `.claude/skills/`. Update them with
  `npx skills update -p`.
