# MCP game server

The game can run a small MCP (Model Context Protocol) server, so that an assistant such as Claude Code can read your
running game: party, skills, inventory, quests, the map you are on, where trainers are, and the screen. Ask it "what
should I do next?", "who can teach Master Sword near here?" or "where is the temple?" and it answers from your game.

## Turning it on

It is off by default. Turn it on in `settings.ini` (read from the folder the game starts in):

```ini
[mcp]
enabled = true
port = 39393
allow_control = false
```

`port` is 1024-65535 (default 39393). `allow_control = true` lets the assistant run console commands that change the
game (see Control).

Or for one run, without touching `settings.ini`, set environment variables:

```sh
OPENYAMM_MCP_PORT=39393 ./build/game/openyamm --world mm6     # turns the server on, on that port
OPENYAMM_MCP_CONTROL=1 OPENYAMM_MCP_PORT=39393 ./build/game/openyamm   # and allows control (1/true/yes/on)
```

In a checkout the repo root's `settings.ini` is tracked by git, so the environment variables keep your tree clean.
`OPENYAMM_MCP_PORT` outside 1024-65535 falls back to 39393. The game prints
`MCP game server: http://127.0.0.1:39393/mcp (control ...)` when it is listening, or why it could not start (another
game on the port: pick another one).

## Connecting Claude Code

The repo root has a `.mcp.json` that points at `http://127.0.0.1:39393/mcp`. Start Claude Code in the repo and approve
the `openyamm` server when asked; it is used from then on. Anywhere else, add it once:

```sh
claude mcp add --transport http openyamm http://127.0.0.1:39393/mcp
```

Start the game first: if Claude Code started while the game was not running, reconnect the server with `/mcp`. At the
main menu the tools answer that no game is loaded.

## Tools

Most answers are compact JSON with empty and default fields left out; arguments narrow them.

| Tool | Arguments | What it answers |
| --- | --- | --- |
| `get_overview` | none | World, ruleset, map, position and facing, date, gold, food, reputation, party spells, followers, a line per member. Start here. |
| `get_party` | `member` (position counted from 1, as a number or text, or part of a name) | Character sheets: level, experience to the next level and whether they can train, skill points, stats, resistances, every skill with its mastery, the class's cap now and after promotion and what the next mastery needs, learnable skills, promotions ahead, spells, buffs, Lloyd's Beacons, awards. |
| `get_inventory` | `member` | Equipped items by slot, backpack, shared pouches. An identified item also has its skill, damage dice or armour, and value. |
| `get_quests` | `include_qbits` | Current quests by journal tab (with QBit ids), story chapters reached, objectives and stories finished; optionally every set QBit. |
| `get_notes` | none | Autonotes by category and map notes. |
| `get_map` | none | The current map, nearest first with compass direction and distance: houses (hours, people to talk to with the topics each offers, coach and boat routes), entrances and exits, fountains/wells/obelisks/shrines, edges, its monsters. |
| `get_shops` | `house` (part of a name or type) | The map's houses that sell or teach, with this party's prices: skills taught and their price, training by member (level reached, gold) and the hall's level limit, a tavern's room and food, whether a guild is members only and who sells the membership, and the stock and spellbooks of shops the party has been in since they restocked. |
| `get_spells` | `school`, `spell` (parts of names) | Each magic school's spells: the mastery needed, the spell point cost, who knows it. |
| `find_trainers` | `skill` (required), `mastery`, `all_continents`, `include_unfound` | Shops that sell the skill and the Expert/Master/Grandmaster trainers with map, price, nearness and the skill level needed, plus how far each member is. Trainers you have not met stay hidden, as in the journal, unless `include_unfound`. |
| `take_screenshot` | `max_size` (256-3840, default 1280), `png` | The screen as a JPEG (PNG on request). |
| `list_console_commands` | none | The debug console's commands and which only read. |
| `run_console_command` | `command` | One debug console line, as if typed; its output. |

Typical sizes (text of the answer) on a level-50 five-member MAW party: overview 0.8 KB, one member's sheet 3 KB (all
five 15 KB), inventory 16 KB (one member 1.3 KB), quests 0.4 KB, map 0.5-6 KB, `find_trainers` about 1 KB, a
1280x720 JPEG screenshot 70-175 KB. `get_shops` is about 4 KB for a town with one shop's stock seen, and
`get_spells` 7 KB for every school (0.7 KB for one).

## Control

Without control (the default) `run_console_command` runs only commands that read or show things (`loc`, `map`,
`qbit dump`, `gold get`, ...; `list_console_commands` marks them) and refuses a line with any other command before
running any of it. With control on, every command runs, and like typed console commands they mark the playthrough as
assisted. Co-op's console rules apply as they do to the console.

Saving and loading need control but leave no mark, as they do nothing the game's menus do not: `savegame <name>`
writes `saves/<name>.oysav`, `loadgame <name>` loads it (from the main menu too, where the state tools still answer
that no game is loaded), and `saves`, which only reads, lists the folder newest first with each save's name, map,
game day and time, and when it was written.

## Limits and gotchas

- Listens on 127.0.0.1 only, with no authentication: any program on your machine can read the game (and, with
  control on, change it). Requests from a browser page are refused unless their Origin is localhost.
- The game answers from its main loop. When its window draws no frames (minimized or hidden, or a sleeping display with
  vsync on) the game stands still: state tools answer with the state of the last frame and say so, and
  `run_console_command` and `take_screenshot` are refused until the window is visible again. A loading map does the
  same briefly.
- `tools/run_game.sh` starts the game minimized: pass `--visible` and `--set video.vsync=false` for an MCP session.
- Names are the game's (its language); positions are map units, x east, y north, an outdoor map 65536 across.
- Desktop builds only: the CMake option `OPENYAMM_MCP_SERVER` is on by default except on Android, iOS and the web
  build. Without FFmpeg's `mjpeg` encoder (`cmake/Ffmpeg.cmake` enables it with the option) screenshots fall back to
  PNG.

## How it works (developers)

- `game/mcp/McpServer.*`: cpp-httplib on its own listen thread plus two worker threads. They never touch the game. A
  state tool call raises a request and waits up to a second; `GameApplication::updateMcpServer` (main thread, once a
  frame, also for undrawn frames) sees it in `beginFrame`, builds the state and calls `publishState`. While a client
  has called in the last ten minutes the game also publishes about once a second unasked (a build takes about 2.5 ms),
  so a call to a game that stopped drawing still gets the last frame's state. Console lines and screenshots are queued
  commands (`takeCommands`) the main thread answers; one not taken within two seconds is answered as "not drawing".
  Screenshots are scaled and encoded (JPEG through FFmpeg, else PNG) on the waiting call's thread.
- `game/mcp/McpGameState.*`: builds the state, one JSON key per state tool (`overview`, `party`, `inventory`, `quests`,
  `notes`, `map`, `shops`, `spells`, `trainers`). House prices come from `buildHouseServiceReport`
  (`game/gameplay/HouseInteraction.*`), which prices as the house's own menu does.
- `game/mcp/McpProtocol.*`: JSON-RPC and MCP (initialize, ping, tools/list, tools/call), the tool list with its
  descriptions and the server instructions, and the arguments' filtering. No game or network code.
- Adding a state tool: put its key into `buildMcpGameState`, add a `ToolDefinition` to `Tools` in `McpProtocol.cpp`
  (description, `ToolKind::State`, the key, the argument schema), narrow its answer by its arguments in
  `McpProtocol.cpp` if it has any, and extend `tests/McpProtocolTests.cpp` (it checks the tool list too).
- Tests: `./build/tests/openyamm_unit_tests --test-case='*Mcp*'`. Live: run the game with `OPENYAMM_MCP_PORT` and call
  it with `tools/mcp_call.sh get_overview` (`tools/mcp_call.sh get_party '{"member":2}'`; `--image shot.jpg
  take_screenshot` saves the picture), or by hand with `curl -s -X POST http://127.0.0.1:39393/mcp -H 'Content-Type: application/json' --data-binary
  '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_overview","arguments":{}}}'`.
