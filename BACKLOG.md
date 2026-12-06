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
- **`get_party` shows "level 3 (base 1)" before training** (2026-12-06). With 3,059 experience and level 1 the
  sheet's level came back as actual 3, base 1, although no level boost was active. Find out what
  `CharacterSheetValue` means for level there and whether the tool should print it differently.
- **Items on the ground and monsters of other maps** (2026-12-06, optional). `get_world_maps` lists the items placed
  in a map's chests (from its `.scene.yml`); placed world items, hand-placed monsters and what a unique monster
  carries are in the same files and are not read yet.
- **Mechanics lookups** (2026-12-06, optional). The guides' readers also wanted: the stat breakpoint table, each
  skill's rank effects (`skill_des.txt`), class hit and spell points per level, the party's reputation thresholds,
  shrine months and the calendar (moon phase, circus). None is exposed yet.
