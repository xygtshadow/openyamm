#!/usr/bin/env python3
"""Waits for something to happen in the running game that the companion board should follow, prints it and exits.

    python3 -I tools/companion/watch.py [--port 39393] [--settle 15]

It polls the game's MCP server (tools/MCP.md) every two seconds and compares with what it saw first. When the map
changes, a quest is taken or ended, a member gains a level, can train, falls ill or drops, a hostile camp is wiped
out or the game closes, it keeps collecting for --settle seconds (things come in bursts), prints one line per event
and exits with 0. An assistant runs it in the background and is woken by its exit, rewrites board.json and starts it
again. Before the game is up it waits without a word.
"""
import argparse
import json
import sys
import time
import urllib.request

BAD = ("dead", "unconscious", "stone", "eradicated", "poison", "disease", "paralyz", "insane", "curse", "weak", "asleep",
       "afraid", "drunk", "zombie")


def call(port, tool, arguments=None):
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call",
                       "params": {"name": tool, "arguments": arguments or {}}}).encode()
    request = urllib.request.Request(f"http://127.0.0.1:{port}/mcp", body, {"Content-Type": "application/json"})
    with urllib.request.urlopen(request, timeout=10) as response:
        result = json.load(response).get("result", {})
    if result.get("isError"):
        return None
    for part in result.get("content", []):
        if part.get("type") == "text":
            try:
                return json.loads(part["text"])
            except ValueError:
                return None
    return None


def snapshot(port):
    overview = call(port, "get_overview")
    if not overview or "map" not in overview:
        return {"in_game": False}
    quests = call(port, "get_quests") or {}
    party = call(port, "get_party") or []
    monsters = call(port, "get_map_monsters") or {}
    members = {}
    for index, member in enumerate(overview.get("members", [])):
        sheet = party[index] if index < len(party) else {}
        members[member["name"]] = {
            "level": member.get("level"),
            "conditions": sorted(c for c in member.get("conditions", []) if any(b in c.lower() for b in BAD)),
            "down": str(member.get("hp", "1/1")).split("/")[0].strip() in ("0",) or str(member.get("hp", "")).startswith("-"),
            "can_train": bool(sheet.get("next_level_at")) and sheet.get("experience", 0) >= sheet["next_level_at"],
        }
    return {
        "in_game": True,
        "map": overview["map"].get("name"),
        "quests": sorted(q["text"] for tab in quests.get("journal_tabs", []) for q in tab.get("quests", [])),
        "members": members,
        "camps": len([c for c in monsters.get("hostile_camps", []) if c.get("count", 0) >= 3]),
        "hostile": monsters.get("hostile_alive", 0),
    }


def differences(old, new):
    if old["in_game"] != new["in_game"]:
        return ["a game was loaded: " + str(new.get("map"))] if new["in_game"] else ["the game went back to its menu"]
    if not new["in_game"]:
        return []
    events = []
    if old["map"] != new["map"]:
        events.append(f"map changed: {old['map']} -> {new['map']}")
    for text in new["quests"]:
        if text not in old["quests"]:
            events.append("quest taken: " + text)
    for text in old["quests"]:
        if text not in new["quests"]:
            events.append("quest ended: " + text)
    for name, now in new["members"].items():
        before = old["members"].get(name)
        if before is None:
            events.append("new member: " + name)
            continue
        if now["level"] != before["level"]:
            events.append(f"{name} is now level {now['level']}")
        if now["can_train"] and not before["can_train"]:
            events.append(f"{name} has the experience to train")
        for condition in now["conditions"]:
            if condition not in before["conditions"]:
                events.append(f"{name} is {condition}")
        if now["down"] and not before["down"]:
            events.append(f"{name} is down (0 hp)")
    if old["map"] == new["map"]:
        if new["camps"] < old["camps"]:
            events.append(f"a hostile camp was wiped out ({new['camps']} camps and {new['hostile']} hostile monsters left)")
        if old["hostile"] > 0 and new["hostile"] == 0:
            events.append("no hostile monsters are left on this map")
    return events


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=39393)
    parser.add_argument("--settle", type=float, default=15.0)
    options = parser.parse_args()

    base = None
    events = []
    first_event_time = None
    failures = 0

    while True:
        try:
            now = snapshot(options.port)
            failures = 0
        except (OSError, ValueError):
            now = None
            failures += 1

        if now is None:
            # The game answered before and has not for ten seconds: it closed.
            if base is not None and failures >= 5:
                print("\n".join(events + ["the game closed"]))
                return 0
        elif base is None:
            base = now
        else:
            fresh = differences(base, now)
            if fresh:
                events = [e for e in events if not e.startswith("a hostile camp")] + [e for e in fresh if e not in events]
                first_event_time = first_event_time or time.monotonic()
                # Keep comparing with the first state for members and quests, but follow the map and the camps.
                base = dict(base, in_game=now["in_game"], map=now.get("map"), camps=now.get("camps"),
                            hostile=now.get("hostile"), quests=now.get("quests", []), members=now.get("members", {}))

        if first_event_time is not None and time.monotonic() - first_event_time >= options.settle:
            print("\n".join(events))
            return 0

        time.sleep(2.0)


if __name__ == "__main__":
    sys.exit(main())
