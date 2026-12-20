# Companion page

A page for a second screen that shows the running game: a map with live markers, the party, what to do next, and
any table of game data. The game serves it itself, beside its MCP server (`tools/MCP.md`):

```sh
OPENYAMM_MCP_PORT=39393 OPENYAMM_MCP_PAGES=tools/companion ./build/game/openyamm
# then open http://127.0.0.1:39393/ in a browser
```

The page decides nothing. It draws `board.json` (in this folder, read again every two seconds), which an assistant
following the game writes and rewrites. `watch.py` tells the assistant when to: it waits for a game event (new map,
quest taken or ended, level gained, a skill or mastery learned, a member ill or down, an item broken, a camp wiped
out, a shop restocked, a wanted hireling on the map, a gold target reached, a step ticked or unticked on the page,
the game closing), prints it and exits.
The targets are the board's: `"watch": {"gold": [2000], "hirelings": ["Teacher"]}` (without `hirelings`, the
professions of the board's `hire` panel).
`board.json` is the player's own state and is not part of the repository.

The page writes back one thing, so that the assistant sees what the player sees: `state.json` in this folder (the
game's server takes the page's `PUT`), rewritten whenever the list of done steps changes:

```json
{ "board": "any-name", "done": ["chest-4", "apples"], "by_hand": ["apples"], "next": "chest-1",
  "written": "2026-12-20T22:55:05.133Z" }
```

`done` holds the `id` (or the text, for a step without one) of every step drawn as done, whether by the board's
`done`, by its `done_when` or by the player's click; `by_hand` those the player clicked; `next` is the first step that
is not done. It is not part of the repository either.

An open page loads itself again when `index.html` changes, so an edit to the page needs no refresh.

## board.json

```json
{ "id": "any-name", "title": "tab title", "font_size": 17, "panels": [ ... ] }
```

`id` keeps the ticked steps apart from another board's (they are remembered in the browser, shared by its tabs, and
written to `state.json`). Every panel takes
`type` and an optional `title`. A panel that reads the game names an MCP tool; the page polls only the tools the board
uses (positions every second, the rest every few seconds).

Panels stack in one column. Panels that follow each other with the same `row` name sit side by side instead, each as
wide as its `width` share (default 1, so `0.55` and `0.45` split the row 55/45). A panel in a row with
`"keep_in_view": true` stays on screen while the rest of the row scrolls past: a map beside a long step list keeps
showing where the numbered pins are. In a window narrower than 800 pixels a row stacks again.

| type | fields |
| --- | --- |
| `status` | map, date, time, gold, food, facing, reputation. `"party": true` puts the `party` panel's members under that line, as one panel. |
| `note` | `text` (`**bold**`, `` `code` ``, lines starting with `- `), `tone`: `plan`, `warn`, `danger`, `good` |
| `party` | none: hit and spell point bars, conditions, skill points, who can train. A broken item a member wears or wields shows as a red tag; broken items in the pack are counted. A green `equip:` tag names an item in someone's pack that this member can use and that beats what they have in that slot (more armour, higher average damage, or an empty slot); hover for the reason. The shared New loot pouch is searched too, and an item that needs a skill nobody has is offered in gold to someone whose class can learn it (`learn Plate Armor, then equip: …`). Enchanted gear already worn is never offered for replacement. Under the party, each unidentified or broken item in a pack or the loot pouch gets a tag with the cheapest way to deal with it: free by the party's own skill, or a shop's price, and what it sells for as it is. |
| `steps` | `items`: `text`, `detail`, `at` (`x`, `y`, `map`, `label`: shown on the map as a numbered pin and as a direction), `done_when` (below), `done`, `id`, `sticky` (default true: once done, stays done). A click on a step ticks or unticks it by hand. `show_done` (on the panel): how many done steps stay in the list, the last ones; the others fold into one line that a click opens. Without it all stay. A step keeps its number, which is its pin on the map. |
| `map` | `height` (share of the window, default 0.45), `aspect` (height over width, default 1; the smaller of the two wins), `view`: `follow`, `all` or `{x, y, span}`; `span` (world units across when following); `show`: any of `camps`, `monsters`, `chests`, `exits`, `sites`, `barrels` (stat barrels and cauldrons that still hold something), `houses`, `steps`, `hire` (the people the `hire` panel wants), `loot` (items lying on the ground: green for herbs, pale blue and always named for anything else; a gold cross for each corpse that still holds something, with its worth when the view is close), `aggro` (a dashed ring around the party at each range at which a hostile monster that has not seen it would notice it; amber once one is inside); `peaceful: false` hides peaceful dots; `marks`: `{x, y, map, label, color, pin}`; `dim` (picture opacity). A dashed line with an arrowhead leads from the party to the first open step that has a place on this map (`"arrow": false` turns it off). A click switches between following and the whole map. |
| `table` | `tool`, `args`, `rows` (path to a list), `where`: `[{field, op, value}]`, `sort`: `{field, desc}`, `limit`, `columns`: `{label, field, num, color: "threat"}`, `empty`. A column field is a path, a template (`"{count} x {name}"`) or `@where` (direction and distance of the row's `x`, `y`). `@water` (the deep water on the driest route there and the hit points wading it costs; empty when the place can be walked to), `@guards` counts the hostile monsters that would notice the party at the row's `x`, `y` and `@guard_names` lists them. A step with `at` shows the same under its text (`"guards": false` turns that off). |
| `rest` | Says whether to rest (a member under `hp_low`, default 0.5, of health; a caster under `sp_low`, 0.3, of spell points; a bad condition; a day awake with dawn coming) and whether the game allows it where the party stands (no hostile monster within `block_range`, 5120). `food`: what a rest costs on this map (default 2). `text`, and `places`: `{label, x, y, map, note}` for inns and fountains. |
| `budget` | The party's gold against the board's top-level `"reserve": [{what, gold}]`: costs that are coming, covered in the order listed, and what is left free to spend. `text`. The `hire` panel counts only the free gold unless it sets `keep_gold`. |
| `hire` | Who to hire now. `want`: `{profession, why}` in order of preference; each one found on this map (a street NPC or a house resident with `hire_fee`) and not already following is listed with fee, share and where, as "Hire now" when the party can pay, otherwise with the gold it needs first: the fee on top of the board's `reserve` (or of `keep_gold`, when the panel sets it). `slots` (default 4), `limit`, `text`. The map's `hire` layer marks the same people (blue when affordable, grey with the gold needed when not) and draws a blue arrow to the first one the party can pay. |
| `tiles` | `items`: `{label, tool, args, path, unit, color}` or `{label, value}` |
| `quests` | `hide`: texts of quests to leave out |
| `html` | `html`: anything else |

A panel title may carry `aside`: text, or `{tool, path, unit}`.

Paths: `a.b`, `list[0]`, `list[key=value]` (first match), `list[*key=value]` and `list[*key!=value]` (all matches),
`list.field` (that field of every element), `list.length`. Operators in `where`: `=`, `!=`, `~` (contains), `>`,
`<`, `>=`, `<=`.

A step stays done once its `done_when` was met (`"sticky": false` follows the condition instead), with one exception:
a `quest_done` tick is taken back while the quest is in the journal, unless the player made the tick. While no game
is loaded (the menu, a loading screen) no condition is met.

`done_when` is one of: `{"chest_opened": 4}` or a list of chests, `{"quest_taken": "text"}`, `{"quest_done": "text"}`
(the quest is no longer in the journal), `{"has_item": "name"}`, `{"sold": "name"}` (nobody carries or wears it any more), `{"on_map": "name"}`, `{"level_at_least": 4}` (every
member), `{"gold_at_least": 2000}`, `{"cleared": {"x": 0, "y": 0, "radius": 2500}}` (no hostile monster there),
`{"tool": ..., "path": ..., "is" | "not" | "gte" | "lte": value}`, or `{"all": [...]}` / `{"any": [...]}`. Add
`"map": "name"` to a condition that only means something on one map.
