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
- **Shop stock the party has not seen** (2026-12-06, optional). `get_shops` lists a shop's stock only after the
  party has been inside since the last restock, because generating it is the shop screen's job
  (`HouseServiceRuntime::ensureStock` changes the campaign). Listing unseen stock would also be a spoiler; leave it
  unless the player asks.
- **`get_party` shows "level 3 (base 1)" before training** (2026-12-06). With 3,059 experience and level 1 the
  sheet's level came back as actual 3, base 1, although no level boost was active. Find out what
  `CharacterSheetValue` means for level there and whether the tool should print it differently.
- **Quest rewards** (2026-12-06, optional). The tools do not say what a quest pays; the assistant had to find the
  5,000 gold for Sulman's letter in a guide. See whether the event scripts allow reading a reward without running
  them.
