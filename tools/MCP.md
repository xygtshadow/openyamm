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
OPENYAMM_MCP_PORT=39393 ./build/game/openyamm --load save1    # starts in saves/save1.oysav, without control
```

`--load <save>` takes a name of the saves folder or a path to an `.oysav` file and loads it as soon as the main menu
has drawn; it is not written to `settings.ini`.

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
| `get_inventory` | `member` | Equipped items by slot, backpack, shared pouches. An identified item also has its skill, damage dice or armour, and value. `sells_for`: the best price a shop on the party's map pays for it (`gold`, `at`: the shop), with the party's Merchant skill and reputation counted; absent when no shop here buys it. `identify_for` on an unidentified item and `repair_for` on a broken one: the cheapest shop on the map that does it and its price; `party_can_identify` / `party_can_repair`: whether the party's best skill or a follower does it for free (who is selected does not matter), and `identify_needs_skill` / `repair_needs_skill`: the score it takes. What shops charge is in `get_shops`. |
| `get_quests` | `include_qbits` | Current quests by journal tab (with QBit ids), each with who gave it and how it ends (who to see, what they ask for and pay), story chapters reached, objectives and stories finished; optionally every set QBit. |
| `get_notes` | none | Autonotes by category and map notes. |
| `get_map` | none | The current map, nearest first with compass direction and distance (outdoors also `water_to_cross`, `wade_seconds` and `wade_hp_percent` on any place that deep water cuts off from where the party stands, here and in the other map tools: the water on the driest route in world units, the time to run it, and the share of each member's hit points it costs without Water Walk or flight; a cell under a bridge or dock counts as dry, steep slopes are not judged): houses (hours, people to talk to with the topics each offers, coach and boat routes), entrances and exits, fountains/wells/obelisks/shrines, edges, its monsters. |
| `get_shops` | `house` (part of a name or type) | The map's houses that sell or teach, with this party's prices: skills taught and their price, training by member (level reached, gold) and the hall's level limit, a tavern's room and food, whether a guild is members only and who sells the membership, and every shop's stock and guild's spellbooks: as seen, or (`stock_not_seen_yet`) rolled ahead as the shop will have them when next entered. |
| `get_spells` | `school`, `spell` (parts of names) | Each magic school's spells: the mastery needed, the spell point cost, who knows it; with `spell` also its description, what each mastery adds, damage and recovery. |
| `find_trainers` | `skill` (required), `mastery`, `all_continents`, `met_only` | Shops that sell the skill and the Expert/Master/Grandmaster trainers with map, price, nearness and the skill level needed, plus how far each member is. A trainer you have not met has `found: false`; `met_only` leaves those out, as the journal does. |
| `get_map_monsters` | none | What is alive on the map. `kinds`: by kind, nearest first: how many, how many hostile, where the nearest is, and the kind's numbers (level, hp, ac, attacks, spells, what its blows inflict, resistances, loot). `hostile_camps`: the hostile monsters that stand together, nearest first: where, what is in each, its highest level and its experience. Also the experience of everything hostile and the map's respawn days. |
| `get_map_loot` | none | Every chest of the map with where it is, whether it is trapped or opened, and what it holds or will hold (random items rolled as the game will roll them), the items on the ground, `corpses` (the dead that still hold something: name, where, and the worth of the gold and items in the satchel), and `traps`: whether the party's best Disarm Traps opens the map's trapped chests safely (certain, not rolled) and, if not, a trap's damage, kind and each member's chance to avoid it. |
| `get_map_layout` | none | For drawing the map: the world bounds the painted map lies over, and on an indoor map every wall line of the automap (x1, y1, x2, y2, z, seen). |
| `get_map_actors` | none | For drawing the map: where the party stands and faces, and every living monster and person with x, y, z, name, level, hp, hostile and, for a hostile one, `notice_range` (how near the party may come before it notices). A street NPC has `person`, `profession` and, when for hire, `hire_fee`. |
| `get_map_picture` | `max_size` (default 1024), `png` | The painted map of the party's map as a JPEG; an indoor map drawn from lines has none. |
| `get_map_events` | `text` | The map's scripted things besides house doors (levers, wells, fountains, teleporters, traps, chests) with where each is, what it says and its script as written. Also its barrels, cauldrons, campfires and the like (`kind`, `name`, `effect`); one with nothing left has no `effect`. |
| `lookup_monster` | `name`, `text`, `all_worlds`, `limit` | Monsters of the game's tables with their numbers and the outdoor maps they roam. |
| `lookup_item` | same | Items: kind, skill, dice or armour, value, rarity, description, and where one is found (`found`: the chest it is placed in, the script or person that hands it out). |
| `find_npc` | same | People: where they are, and per topic what it says, the quest it starts or ends, what it asks for, takes and gives, and its script. |
| `lookup_quest` | same | Journal quests: who gives each and every way it ends, with who, what they ask for and what they pay. |
| `get_world_maps` | same | Without arguments an atlas (name, file, edges); with `name` or `text` full entries: treasure level, traps, respawn, encounters, `monsters_at_start` (the monsters placed in the map and what its spawn points make: tiers with level and hp, groups and their size, the range of hostile levels and count), where doors lead, the items placed in its chests, what its placed monsters carry (`carried_by_monsters`), the items lying in it (`items_on_the_ground`), houses with people, skills, hours and coach or boat routes. |
| `search_map_scripts` | same (`name` is the map) | The scripted things of every map of the world being played, with their scripts. |
| `lookup_potion` | same | What mixes into each potion and what it does. |
| `lookup_enchantment` | same | Standard and special item enchantments. |
| `lookup_hireling` | same | Hireling professions: what each does and costs. |
| `lookup_mechanics` | same | The rules: the stat bonus table, experience per level, reputation, chest traps, which member's skill counts, spawn tiers, the calendar; every skill with what each rank adds; every stat; every class with hit and spell points per level. Without arguments, the names. |
| `take_screenshot` | `max_size` (256-3840, default 1280), `png` | The screen as a JPEG (PNG on request). |
| `list_console_commands` | none | The debug console's commands and which only read. |
| `run_console_command` | `command` | One debug console line, as if typed; its output. |
| `list_saves` | none | The saves folder, newest first (the `saves` console command). |
| `save_game` | `name` | Writes `saves/<name>.oysav` (`savegame`). Needs control. |
| `load_game` | `name` | Loads that save, from the main menu too (`loadgame`). Needs control. |

Typical sizes (text of the answer) on a level-50 five-member MAW party: overview 0.8 KB, one member's sheet 3 KB (all
five 15 KB), inventory 16 KB (one member 1.3 KB), quests 0.4 KB, map 0.5-6 KB, `find_trainers` about 1 KB, a
1280x720 JPEG screenshot 70-175 KB. `get_shops` is about 4 KB for a town with one shop's stock seen, and
`get_spells` 7 KB for every school (0.7 KB for one).

`get_overview` and `get_party` give a member's trained level; the character sheet's green level, the one the
experience would train to, is `can_train_to_level`.

The lookup tools (`lookup_*`, `find_npc`, `get_world_maps`, `search_map_scripts`) read the game's own tables and
event scripts, never the party, so they tell everything: they are spoilers by design. `name` matches the entry's
name, `text` takes words that must all appear anywhere in the entry, and both keep to the world being played unless
`all_worlds` is set. Up to `limit` matches (12) come back in full, more as names only. What a script does is read
from its text without running it and without following its branches: an event that pays only when the party has an
item lists both the item (`needs`) and the pay (`gives`), and the `script` field shows the conditions.

## A page beside the game

`OPENYAMM_MCP_PAGES=<folder>` makes the server also serve that folder's files at `/`, so that a page in a browser can
read the game through the same port (the server answers a browser only from this machine's own origin).
`tools/companion` is such a page: a board an assistant composes, with a live map (`tools/companion/README.md`). The
map tools give every place's `x` and `y` beside its direction and distance for it.

A page can leave one note for whoever reads the folder: `PUT /state.json` with a JSON body of at most 64 KB writes
`state.json` there (and `GET /state.json` serves it like any other file). The companion page keeps its list of done
steps in it. No other file can be written.

## Control

Without control (the default) `run_console_command` runs only commands that read or show things (`loc`, `map`,
`qbit dump`, `gold get`, ...; `list_console_commands` marks them) and refuses a line with any other command before
running any of it. With control on, every command runs, and like typed console commands they mark the playthrough as
assisted. Co-op's console rules apply as they do to the console.

Saving and loading need control but leave no mark, as they do nothing the game's menus do not: `savegame <name>`
writes `saves/<name>.oysav`, `loadgame <name>` loads it (from the main menu too, where the state tools still answer
that no game is loaded), and `saves`, which only reads, lists the folder newest first with each save's name, map,
game day and time, and when it was written. `list_saves`, `save_game` and `load_game` are the same three commands
as tools; a save's name there is letters, digits, `_`, `-` and `.`.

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

- `game/mcp/McpServer.*`: cpp-httplib on its own listen thread plus eight worker threads. They never touch the game.
  A worker stays with a kept-alive connection while its client keeps sending, so each open companion page holds one;
  a connection quiet for a second lets its worker go. A state tool call raises a request and waits up to a second;
  `GameApplication::updateMcpServer` (main thread, once a frame, also for undrawn frames) sees it in `beginFrame`,
  builds the state and calls `publishState`. While a client
  has called in the last ten minutes the game also publishes about once a second unasked (a build takes about 2.5 ms),
  so a call to a game that stopped drawing still gets the last frame's state. Console lines and screenshots are queued
  commands (`takeCommands`) the main thread answers; one not taken within two seconds is answered as "not drawing".
  Screenshots are scaled and encoded (JPEG through FFmpeg, else PNG) on the waiting call's thread.
- `game/mcp/McpGameState.*`: builds the state, one JSON key per state tool (`overview`, `party`, `inventory`, `quests`,
  `notes`, `map`, `shops`, `spells`, `trainers`). House prices come from `buildHouseServiceReport`
  (`game/gameplay/HouseInteraction.*`), which prices as the house's own menu does.
- `game/mcp/McpProtocol.*`: JSON-RPC and MCP (initialize, ping, tools/list, tools/call), the tool list with its
  descriptions and the server instructions, and the arguments' filtering. No game or network code.
- `game/mcp/McpReference.*`: the lookup data, built once per world, ruleset and language (about 45 ms) and handed
  over with `McpServer::setReference`: the tables as JSON, the global script and every map's script of the world read
  as text (`analyseMcpEventScript`), and the items placed in chests read from the maps' `.scene.yml`. A lookup tool
  is a `ToolKind::Reference` definition with its key; the search is in `callReferenceTool`.
- A state key that is costly to make (`map_loot` rolls every chest: 20 ms) is made only for a call that asked:
  `callStateTool` notes its key (`noteStateKey`), `takeWantedStateKeys` gives the keys to `buildMcpGameState`.
- Adding a state tool: put its key into `buildMcpGameState`, add a `ToolDefinition` to `Tools` in `McpProtocol.cpp`
  (description, `ToolKind::State`, the key, the argument schema), narrow its answer by its arguments in
  `McpProtocol.cpp` if it has any, and extend `tests/McpProtocolTests.cpp` (it checks the tool list too).
- Tests: `./build/tests/openyamm_unit_tests --test-case='*Mcp*'`. Live: run the game with `OPENYAMM_MCP_PORT` and call
  it with `tools/mcp_call.sh get_overview` (`tools/mcp_call.sh get_party '{"member":2}'`; `--image shot.jpg
  take_screenshot` saves the picture), or by hand with `curl -s -X POST http://127.0.0.1:39393/mcp -H 'Content-Type: application/json' --data-binary
  '{"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"get_overview","arguments":{}}}'`.
