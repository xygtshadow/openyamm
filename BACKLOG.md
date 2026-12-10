# Backlog

Things to do next time we work on the code. Add new items at the top with the date they came up; delete an item
when it is done (the commit is the record).

## MCP server (`game/mcp/`, `tools/MCP.md`)

- **Shrine months** (2026-12-09, optional). `lookup_mechanics` does not hold the monthly stat shrines: their table is
  in a world's own Lua (`worlds/mm6/events/common/mm6_common.lua`, `MM6.Shrines`), not in a table the engine loads.
  Reading it would need a per-world rule; until then the months are in `guides/mm6/playthrough-notes.md`.
