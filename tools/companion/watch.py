#!/usr/bin/env python3
"""Waits for something to happen in the running game that the companion board should follow, prints it and exits.

    python3 -I tools/companion/watch.py [--port 39393] [--settle 15]

It polls the game's MCP server (tools/MCP.md) every two seconds and compares with what it saw first. When the map
changes, a quest is taken or ended, a member gains a level, can train, learns a skill or a mastery, falls ill or
drops, an item breaks, a hostile camp is wiped out, a shop restocks, a wanted hireling turns up, the party's gold
reaches a target, a step of the board is ticked or unticked on the page (by the player's click or by its done_when;
the page writes them to state.json beside this file) or the game closes, it keeps collecting for --settle seconds
(things come in bursts), prints one line per event and exits with 0.

What it watches for by name comes from board.json beside it: "watch": {"gold": [2000], "hirelings": ["Teacher"]};
without "hirelings" the professions of the board's hire panel are used. An assistant runs it in the background and is woken by its exit, rewrites board.json and starts it
again. Before the game is up it waits without a word.
"""
import argparse
import collections
import json
import os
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


def beside(name):
    """A JSON file beside this script, read afresh each time (the board and the page's state change while this runs)."""
    try:
        with open(os.path.join(os.path.dirname(os.path.abspath(__file__)), name), encoding="utf-8") as file:
            return json.load(file)
    except (OSError, ValueError):
        return None


def wishes():
    """The board's gold targets and wanted professions."""
    board = beside("board.json")
    if not isinstance(board, dict):
        return [], []
    watch = board.get("watch", {})
    wanted = watch.get("hirelings")
    if wanted is None:
        wanted = [wish.get("profession") for panel in board.get("panels", []) if panel.get("type") == "hire"
                  for wish in panel.get("want", [])]
    return sorted(watch.get("gold", [])), [name for name in wanted if name]


def steps_done():
    """The steps the page draws as done, by id; None while the page has written none (state.json)."""
    state = beside("state.json")
    if not isinstance(state, dict) or not isinstance(state.get("done"), list):
        return None
    return state["done"]


def board_steps():
    """The board's steps by id (the text for one without): the text to print, and whether the board itself says done."""
    board = beside("board.json")
    steps = {}
    for panel in (board or {}).get("panels", []) if isinstance(board, dict) else []:
        if panel.get("type") == "steps":
            for step in panel.get("items", []):
                steps[step.get("id") or step.get("text")] = (str(step.get("text", "")).replace("*", ""),
                                                             step.get("done") is True)
    return steps


def slow_snapshot(port):
    """The larger answers, asked for less often: skills, broken items, who is for hire, the shops' shelves."""
    party = call(port, "get_party") or []
    inventory = call(port, "get_inventory") or {}
    actors = call(port, "get_map_actors") or {}
    here = call(port, "get_map") or {}
    shops = call(port, "get_shops") or []
    skills = {member.get("name"): {skill: facts.get("mastery") for skill, facts in (member.get("skills") or {}).items()}
              for member in party}
    broken = set()
    for member in inventory.get("members", []):
        items = list((member.get("equipped") or {}).values()) + list(member.get("backpack") or [])
        broken.update(f"{member.get('name')}'s {item.get('name')}" for item in items if item.get("broken"))
    for_hire = {}
    for actor in actors.get("actors", []):
        if actor.get("hire_fee") and actor.get("profession"):
            for_hire.setdefault(actor["profession"], f"{actor.get('person')} ({actor['hire_fee']} gold)")
    for house in here.get("houses", []):
        for person in house.get("people", []):
            if person.get("hire_fee") and person.get("profession"):
                for_hire.setdefault(person["profession"], f"{person.get('name')} ({person['hire_fee']} gold, lives here)")
    shelves = {}
    for shop in shops:
        goods = collections.Counter(item.get("name") for key in ("stock", "spellbooks") for item in shop.get(key, []))
        if goods:
            shelves[shop.get("name")] = dict(goods)
    return {"skills": skills, "broken": sorted(broken), "for_hire": for_hire, "shelves": shelves}


def snapshot(port, slow=None):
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
        "gold": overview.get("gold", 0),
        "slow": slow,
        "steps": steps_done(),
    }


def slow_differences(old, new, map_changed):
    events = []
    _, wanted = wishes()
    for name, skills in new["skills"].items():
        before = old["skills"].get(name)
        if before is None:
            continue
        for skill, mastery in skills.items():
            if skill not in before:
                events.append(f"{name} learned {skill}")
            elif mastery != before[skill]:
                events.append(f"{name} is now {mastery} in {skill}")
    for item in new["broken"]:
        if item not in old["broken"]:
            events.append(f"{item} broke")
    for profession in wanted:
        # On a new map everyone is new; on the same one only those who were not there before.
        if profession in new["for_hire"] and (map_changed or profession not in old["for_hire"]):
            events.append(f"for hire here: {profession}, {new['for_hire'][profession]}")
    if not map_changed:
        for shop, goods in new["shelves"].items():
            before = old["shelves"].get(shop)
            if before is not None and any(count > before.get(item, 0) for item, count in goods.items()):
                events.append(f"{shop} has new stock")
    return events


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
    for target in wishes()[0]:
        if old["gold"] < target <= new["gold"]:
            events.append(f"the party has {new['gold']} gold (target {target})")
    if old.get("slow") and new.get("slow"):
        events += slow_differences(old["slow"], new["slow"], old["map"] != new["map"])
    if old.get("steps") is not None and new.get("steps") is not None:
        # Only steps the board still has: one taken off the board was not unticked, and one the board itself marks
        # done was not ticked by anyone.
        steps = board_steps()
        for step in new["steps"]:
            if step not in old["steps"] and step in steps and not steps[step][1]:
                events.append("step done on the page: " + steps[step][0])
        for step in old["steps"]:
            if step not in new["steps"] and step in steps:
                events.append("step unticked on the page: " + steps[step][0])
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
    polls = 0
    slow = None

    while True:
        try:
            # The larger answers every fifth poll (ten seconds); in between the last ones stand.
            if polls % 5 == 0:
                slow = slow_snapshot(options.port)
            polls += 1
            now = snapshot(options.port, slow)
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
            # The page wrote its steps for the first time: compare from there.
            if base.get("steps") is None and now.get("steps") is not None:
                base = dict(base, steps=now["steps"])
            fresh = differences(base, now)
            if fresh:
                events = [e for e in events if not e.startswith("a hostile camp")] + [e for e in fresh if e not in events]
                first_event_time = first_event_time or time.monotonic()
                # Keep comparing with the first state for members and quests, but follow the map and the camps.
                base = dict(base, in_game=now["in_game"], map=now.get("map"), camps=now.get("camps"),
                            hostile=now.get("hostile"), quests=now.get("quests", []), members=now.get("members", {}),
                            gold=now.get("gold", 0), slow=now.get("slow"), steps=now.get("steps"))

        if first_event_time is not None and time.monotonic() - first_event_time >= options.settle:
            print("\n".join(events))
            return 0

        time.sleep(2.0)


if __name__ == "__main__":
    sys.exit(main())
