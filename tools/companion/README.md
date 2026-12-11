# Companion page

A page for a second screen that shows the running game: a map with live markers, the party, what to do next, and
any table of game data. The game serves it itself, beside its MCP server (`tools/MCP.md`):

```sh
OPENYAMM_MCP_PORT=39393 OPENYAMM_MCP_PAGES=tools/companion ./build/game/openyamm
# then open http://127.0.0.1:39393/ in a browser
```

The page decides nothing. It draws `board.json` (in this folder, read again every two seconds), which an assistant
following the game writes and rewrites. `watch.py` tells the assistant when to: it waits for a game event (new map,
quest taken or ended, level gained, a member ill or down, a camp wiped out, the game closing), prints it and exits.
`board.json` is the player's own state and is not part of the repository.

## board.json

```json
{ "id": "any-name", "title": "tab title", "font_size": 17, "panels": [ ... ] }
```

`id` keeps the ticked steps apart from another board's (they are remembered in the browser). Every panel takes
`type` and an optional `title`. A panel that reads the game names an MCP tool; the page polls only the tools the board
uses (positions every second, the rest every few seconds).

| type | fields |
| --- | --- |
| `status` | none: map, date, time, gold, food, facing, reputation |
| `note` | `text` (`**bold**`, `` `code` ``, lines starting with `- `), `tone`: `plan`, `warn`, `danger`, `good` |
| `party` | none: hit and spell point bars, conditions, skill points, who can train |
| `steps` | `items`: `text`, `detail`, `at` (`x`, `y`, `map`, `label`: shown on the map as a numbered pin and as a direction), `done_when` (below), `done`, `id`, `sticky` (default true: once done, stays done) |
| `map` | `height` (share of the window, default 0.45), `view`: `follow`, `all` or `{x, y, span}`; `span` (world units across when following); `show`: any of `camps`, `monsters`, `chests`, `exits`, `sites`, `barrels` (stat barrels and cauldrons that still hold something), `houses`, `steps`, `aggro` (a dashed ring around the party at each range at which a hostile monster that has not seen it would notice it; amber once one is inside); `peaceful: false` hides peaceful dots; `marks`: `{x, y, map, label, color, pin}`; `dim` (picture opacity). A click switches between following and the whole map. |
| `table` | `tool`, `args`, `rows` (path to a list), `where`: `[{field, op, value}]`, `sort`: `{field, desc}`, `limit`, `columns`: `{label, field, num, color: "threat"}`, `empty`. A column field is a path, a template (`"{count} x {name}"`) or `@where` (direction and distance of the row's `x`, `y`). `@guards` counts the hostile monsters that would notice the party at the row's `x`, `y` and `@guard_names` lists them. A step with `at` shows the same under its text (`"guards": false` turns that off). |
| `tiles` | `items`: `{label, tool, args, path, unit, color}` or `{label, value}` |
| `quests` | `hide`: texts of quests to leave out |
| `html` | `html`: anything else |

A panel title may carry `aside`: text, or `{tool, path, unit}`.

Paths: `a.b`, `list[0]`, `list[key=value]` (first match), `list[*key=value]` and `list[*key!=value]` (all matches),
`list.field` (that field of every element), `list.length`. Operators in `where`: `=`, `!=`, `~` (contains), `>`,
`<`, `>=`, `<=`.

`done_when` is one of: `{"chest_opened": 4}` or a list of chests, `{"quest_taken": "text"}`, `{"quest_done": "text"}`
(the quest is no longer in the journal), `{"has_item": "name"}`, `{"on_map": "name"}`, `{"level_at_least": 4}` (every
member), `{"gold_at_least": 2000}`, `{"cleared": {"x": 0, "y": 0, "radius": 2500}}` (no hostile monster there),
`{"tool": ..., "path": ..., "is" | "not" | "gte" | "lte": value}`, or `{"all": [...]}` / `{"any": [...]}`. Add
`"map": "name"` to a condition that only means something on one map.
