# Backlog

Things to do next time we work on the code. Add new items at the top with the date they came up; delete an item
when it is done (the commit is the record).

## MCP server (`game/mcp/`, `tools/MCP.md`)

- **Start straight into a save** (2026-12-06, optional). `loadgame <name>` now loads from the main menu, but only
  with control on. A `--load <save>` launch option would let a read-only session start in the save. The plumbing is
  half there: `[startup] save_file` in settings.ini (`GameSettings::startupSaveFile`) already loads a save at start
  when `start_in_main_menu` is off. Mind that the game writes its settings back, so a launch option must not end up
  saved into settings.ini.
- **Dedicated save tools** (2026-12-06, optional). `list_saves` / `save_game` / `load_game` MCP tools over the
  `saves` / `savegame` / `loadgame` console commands, if `run_console_command` proves too hidden for assistants.
