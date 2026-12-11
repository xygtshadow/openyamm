#include "game/mcp/McpProtocol.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <string_view>

namespace OpenYAMM::Game
{
namespace
{
using Json = nlohmann::json;

constexpr int ParseError = -32700;
constexpr int InvalidRequest = -32600;
constexpr int MethodNotFound = -32601;
constexpr int InvalidParams = -32602;

// take_screenshot's default longest side: a 16:9 frame at it stays under the 1.15 megapixels an assistant's image input
// takes without scaling it down again.
constexpr int DefaultScreenshotSide = 1280;
constexpr int DefaultMapPictureSide = 1024;
constexpr int MinScreenshotSide = 256;
constexpr int MaxScreenshotSide = 3840;

// The protocol revisions this server answers as (it uses nothing that differs between them). A client asking for
// another one is offered the first.
constexpr std::array<std::string_view, 4> SupportedProtocolVersions = {
    "2025-06-18",
    "2025-11-25",
    "2025-03-26",
    "2024-11-05",
};

constexpr const char *ServerInstructionsIntro =
    "Live state of a running OpenYAMM game (the Might and Magic engine: MM6, MM7, MM8, MM9, World of Xeen, Hesper). "
    "Use it to follow the player's game and advise them. Call get_overview first (world, map, position, gold, a line "
    "per member). Then, by question: what to do next -> get_quests (open quests, story chapters) and get_notes; "
    "where something is on this map (temple, trainer's house, dungeon entrance, coach) -> get_map; a member's "
    "skills, what their class can reach and what each promotion adds -> get_party (member narrows it); where a skill "
    "or mastery is taught and who in the party is ready for it -> find_trainers; what this town's shops, guilds, "
    "taverns and training hall charge, and who sells a guild's membership -> get_shops; what mastery a spell needs "
    "and what it does -> get_spells; gear and items -> get_inventory; what a quest pays and who ends it -> "
    "lookup_quest; where a person is and what they offer -> find_npc; what is alive on this map and how dangerous "
    "-> get_map_monsters; this map's chests and their contents -> get_map_loot; what a door, lever, well or "
    "teleporter on this map does -> get_map_events. Outdoors a place that deep water cuts off from where the party "
    "stands has water_to_cross (world units of water on the driest route; absent when it can be walked to), "
    "wade_seconds at a run and wade_hp_percent (deep water takes a tenth of each member's hit points a second without "
    "Water Walk or flight): check it before sending the party anywhere. What a door, lever, well or "
    "teleporter on this map does -> get_map_events; a monster's or an item's numbers -> lookup_monster, "
    "lookup_item; other towns, their houses and coach routes -> get_world_maps; where a quest item comes from "
    "or what another map's levers do -> search_map_scripts; potion recipes, enchantments, "
    "hirelings -> lookup_potion, lookup_enchantment, lookup_hireling. The lookup tools read the game's own tables "
    "and scripts, so they hold for the ruleset being played where a 1998 walkthrough may not. "
    "the screen itself -> take_screenshot. Every call reads the game as it is at that moment, so call again rather "
    "than trusting an earlier answer. Maps are named by display name and by asset file (oute3.odm); quests carry "
    "their QBit id, which walkthroughs and the MMMerge data use too. Positions are map units: x grows east, y grows "
    "north, an outdoor map is 65536 units across. run_console_command runs the game's debug console "
    "(list_console_commands names its commands). ";
constexpr const char *ControlOnInstructions =
    "Control is ON in this game: console commands that change it (gold, items, teleports, maps, QBits, time, saves) "
    "run too. Use them only when the player asks; they mark the playthrough as assisted, as typing them would.";
constexpr const char *ControlOffInstructions =
    "Control is OFF in this game, so nothing here changes it: only console commands that read or show things run "
    "(loc, map, qbit dump, gold get, help). The player can allow the others with [mcp] allow_control = true in the "
    "game's settings.ini, or by starting the game with OPENYAMM_MCP_CONTROL=1.";

enum class ToolKind
{
    // Reads its key of the game's state.
    State,
    // Searches its key of the world's lookup data (McpReference.h).
    Reference,
    RunConsoleCommand,
    // Runs the console command its key names (saves, savegame, loadgame), with the save's name when it takes one.
    SaveCommand,
    ListConsoleCommands,
    TakeScreenshot,
    // The painted map of the party's map, through the same path as a screenshot.
    MapPicture,
};

struct ToolDefinition
{
    const char *pName;
    const char *pDescription;
    ToolKind kind;
    // State and Reference tools: the key the tool reads.
    const char *pStateKey;
    // JSON Schema of the arguments.
    const char *pInputSchema;
};

constexpr const char *NoArgumentsSchema = R"({"type":"object","properties":{},"additionalProperties":false})";
constexpr const char *SaveNameSchema = R"({
    "type":"object",
    "properties":{
        "name":{
            "type":"string",
            "description":"The save's file name without .oysav, such as save1: letters, digits, '_', '-' and '.'."
        }
    },
    "required":["name"],
    "additionalProperties":false
})";
constexpr const char *MemberArgumentSchema = R"({
    "type":"object",
    "properties":{
        "member":{
            "type":["string","integer"],
            "description":"One member: the position counted from 1 (1 or \"1\") or part of the name. Omit for all."
        }
    },
    "additionalProperties":false
})";

// The lookup tools' arguments.
constexpr const char *LookupSchema = R"({
    "type":"object",
    "properties":{
        "name":{
            "type":"string",
            "description":"Only entries whose name contains this (any case)."
        },
        "text":{
            "type":"string",
            "description":"Only entries that contain every one of these words anywhere (any case): a place, a quest item, an effect."
        },
        "all_worlds":{
            "type":"boolean",
            "description":"Also entries of the other mounted worlds (MM7, MM8...), not only the world being played."
        },
        "limit":{
            "type":"integer",
            "description":"Full entries are given for up to this many matches (default 12, at most 100); more come back as names only."
        }
    },
    "additionalProperties":false
})";
constexpr const char *TextArgumentSchema = R"({
    "type":"object",
    "properties":{
        "text":{
            "type":"string",
            "description":"Only entries that contain every one of these words (any case)."
        }
    },
    "additionalProperties":false
})";

constexpr std::array<ToolDefinition, 31> Tools = {{
    {
        "get_overview",
        "Where the party is and how it stands: world and ruleset, map (name and file), position (x grows east, y "
        "north; heading 0 is east, 90 north) and facing, the game's date and time, gold, bank gold, food, reputation "
        "on this map, active party spells, hired followers, and one line per member (class, level, hp, sp; "
        "conditions, can_train and unspent skill_points only when there are any). Start here.",
        ToolKind::State,
        "overview",
        NoArgumentsSchema,
    },
    {
        "get_party",
        "The members' character sheets and class progress: class, race, level, experience and the experience the "
        "next level needs (can_train_to_level when they can train now), skill and tech points, stats, armour class "
        "and resistances (\"30 (base 25)\" when items or spells change them), attack and damage, conditions, active "
        "spells on them, Lloyd's Beacons, known spells by school, awards (finished promotion and story quests). Per "
        "skill: level, mastery, class_max (the highest mastery the current class allows), promoted_max (when a "
        "promotion allows more) and next (what the next mastery needs). can_learn lists skills the class can learn "
        "but has not; promotions lists each class ahead with the skills it would raise and to what. Ask for one "
        "member to keep the answer short.",
        ToolKind::State,
        "party",
        MemberArgumentSchema,
    },
    {
        "get_inventory",
        "What the party carries: each member's equipped items by slot and backpack items, and the shared pouches "
        "(quest items, crafting, alchemy, loot). Items are named as the game shows them, so an unidentified item "
        "shows its unidentified name; an identified one also has its skill, its damage dice or armour, and its "
        "value in gold before any shop's price. sells_for: the most a shop on the party's map pays for the item and "
        "which shop, with Merchant skill and reputation counted (what shops charge: get_shops). identify_for on an "
        "unidentified item and repair_for on a broken one: the cheapest shop on the map that does it, and its price; party_can_identify / "
        "party_can_repair: whether the party's own skill (or a follower) does it for free, and identify_needs_skill / "
        "repair_needs_skill: the score that takes (skill level times 1, 2, 3 for Normal, Expert, Master; Grandmaster "
        "always).",
        ToolKind::State,
        "inventory",
        MemberArgumentSchema,
    },
    {
        "get_quests",
        "Story progress as the journal shows it: the Current Quests by tab, one per continent (Enroth, Antagarich, "
        "Jadame, Chedian, Xeen, as mounted) and a Shared tab, each quest with its QBit id; party_is_here marks the "
        "tab of the party's continent. story_chapters are the journal's Story pages reached on this continent, in "
        "order. Also the world's main objectives done, the stories finished (completion certificates), and "
        "optionally every QBit that is set (finished steps and hidden progress flags; long). Each open quest also "
        "says how it ends (ended_by: who to see and where, what they ask for, take and pay) and who gave it.",
        ToolKind::State,
        "quests",
        R"({
            "type":"object",
            "properties":{
                "include_qbits":{
                    "type":"boolean",
                    "description":"Also list every set QBit id, for checking progress against a walkthrough."
                }
            },
            "additionalProperties":false
        })",
    },
    {
        "get_notes",
        "The journal's notes: autonotes by category (potion recipes, fountains, obelisks, seers, trainers, "
        "miscellaneous) and the notes placed on maps.",
        ToolKind::State,
        "notes",
        NoArgumentsSchema,
    },
    {
        "get_map",
        "The map the party is on, with directions from the party (dir is a compass direction, dist map units; an "
        "outdoor map is 65536 across): houses (shops, guilds, temples, taverns, training halls, stables and boats "
        "with their routes, days and fare; opening hours; the people inside to talk to besides the owner, each with "
        "the topics their talk offers, such as a quest or a guild's membership, and their profession with hire_fee "
        "when they will join as a follower), "
        "entrances and exits (dungeons, castles, ways out), sites (fountains, wells, obelisks, shrines; their effect "
        "once the journal knows it), where each edge of an outdoor map leads, and the monsters the map is known for. "
        "Nearest first.",
        ToolKind::State,
        "map",
        NoArgumentsSchema,
    },
    {
        "get_shops",
        "What the houses of the party's map sell and what they charge this party now: the skills a shop or guild "
        "teaches (teaches, skill_price for each one), a training hall's training by member (the level their "
        "experience pays for there and the gold, and trains_to_level when the hall has a limit), a tavern's room and "
        "food, whether a guild serves members only, whether the party is one and, when not, who sells the membership "
        "and for how much (membership_from), and a shop's stock and a guild's spellbooks with prices, which are "
        "listed only while the party has seen them: enter the shop once after it restocks. Prices already count the "
        "party's Merchant skill and its reputation here. house narrows it to one house.",
        ToolKind::State,
        "shops",
        R"({
            "type":"object",
            "properties":{
                "house":{
                    "type":"string",
                    "description":"Only houses whose name or type contains this (any case), such as \"guild\"."
                }
            },
            "additionalProperties":false
        })",
    },
    {
        "get_spells",
        "The spells of each magic school in spellbook order: the mastery of the school a caster needs for the spell "
        "(needs), its spell point cost at that mastery, and the members who know it (known_by). For questions like "
        "when a member can cast Fly or Town Portal: compare needs with the masteries get_party says their class can "
        "reach. Name a school to keep the answer short; name a spell to also get its description, what each "
        "mastery adds, its damage and its recovery.",
        ToolKind::State,
        "spells",
        R"({
            "type":"object",
            "properties":{
                "school":{
                    "type":"string",
                    "description":"Only schools whose name contains this (any case), such as \"water\"."
                },
                "spell":{
                    "type":"string",
                    "description":"Only spells whose name contains this (any case), such as \"portal\"."
                }
            },
            "additionalProperties":false
        })",
    },
    {
        "find_trainers",
        "Where a skill is learned and raised, as the journal's trainer finder knows it: the nearest shops and guilds "
        "on the party's continent that sell the skill, and for Expert, Master and Grandmaster each trainer with the "
        "house, map, continent, price and nearness (this map, next map, one coach or boat ride), plus skill_level, the "
        "skill level the lesson needs. party gives each member's level, mastery, the highest mastery their class "
        "allows now and after a promotion, and what their next mastery needs. A trainer the party has not met has "
        "found false (the journal hides those; met_only true leaves them out and counts them); only the party's "
        "continent is listed unless all_continents is true.",
        ToolKind::State,
        "trainers",
        R"({
            "type":"object",
            "properties":{
                "skill":{
                    "type":"string",
                    "description":"The skill, such as \"Sword\" or \"Fire Magic\" (any case; part of a name will do)."
                },
                "mastery":{
                    "type":"string",
                    "enum":["Normal","Expert","Master","Grandmaster"],
                    "description":"Only this mastery; Normal means the shops that sell the skill."
                },
                "all_continents":{
                    "type":"boolean",
                    "description":"Also list the trainers of the other continents."
                },
                "met_only":{
                    "type":"boolean",
                    "description":"Leave out the trainers the party has not met, as the journal does."
                }
            },
            "required":["skill"],
            "additionalProperties":false
        })",
    },
    {
        "get_map_monsters",
        "The monsters and people alive on the party's map right now. kinds: by kind, nearest first: how many, how "
        "many are hostile, where the nearest is (dir, dist), and the kind's numbers (level, hp, ac, attacks, spells, "
        "what its blows inflict, resistances and immunities, loot). hostile_camps: the hostile monsters that stand "
        "together, nearest camp first: where its middle is, what is in it, its highest level and the experience it "
        "is worth. Also the experience of everything hostile and after how many days the map respawns. Use it to "
        "judge a fight before the party walks into it, to plan a sweep, and to pick the damage type the monsters "
        "do not resist.",
        ToolKind::State,
        "map_monsters",
        NoArgumentsSchema,
    },
    {
        "get_map_loot",
        "What can be picked up on the party's map: every chest with where it is (dir, dist), whether it is trapped "
        "and whether it was opened, and what is in it (what it will hold when opened; random items are rolled the "
        "way the game will roll them), the items lying on the ground, and corpses: the dead that still hold something, "
        "with where each lies and what its satchel is worth. traps: whether the party's "
        "best Disarm Traps opens this map's trapped chests safely (it is certain, not rolled), and if not what a "
        "trap does: its damage, its kind, whom it hits and each member's chance to avoid it. A full spoiler of the "
        "map's treasure.",
        ToolKind::State,
        "map_loot",
        NoArgumentsSchema,
    },
    {
        "get_map_layout",
        "For a client that draws the party's map: picture gives the world bounds the painted map lies over "
        "(get_map_picture is the image; flip_y means its top row is max_y), and on an indoor map lines gives every "
        "wall line of the automap as x1, y1, x2, y2, z and whether the party has seen it. The other map tools give "
        "each thing's x and y in the same frame.",
        ToolKind::State,
        "map_layout",
        NoArgumentsSchema,
    },
    {
        "get_map_actors",
        "For a client that draws the party's map: where the party stands and faces (heading in degrees counted "
        "counter-clockwise from east) and every living monster and person of the map with x, y, z, name, level, hp, "
        "whether it is hostile and whether it has seen the party. A hostile one has notice_range: how near the party "
        "may come before it notices (wider once it has). A peaceful one the party can talk to as a street NPC has "
        "person (their name) and profession, with hire_fee when they can be hired (lookup_hireling says what the "
        "profession does). Long on a town map: get_map_monsters sums it up.",
        ToolKind::State,
        "map_actors",
        NoArgumentsSchema,
    },
    {
        "get_map_picture",
        "The painted map of the party's map (the journal's map picture) as a JPEG, PNG if png is true, its longest "
        "side at most max_size pixels (default 1024). An indoor map drawn from lines has none: get_map_layout gives "
        "its lines. The game's window must be visible.",
        ToolKind::MapPicture,
        nullptr,
        R"({
            "type":"object",
            "properties":{
                "max_size":{
                    "type":"integer",
                    "minimum":256,
                    "maximum":3840,
                    "description":"Longest side in pixels (default 1024). The picture is never scaled up."
                },
                "png":{
                    "type":"boolean",
                    "description":"PNG instead of JPEG."
                }
            },
            "additionalProperties":false
        })",
    },
    {
        "get_map_events",
        "The scripted things of the party's map with where each is (dir, dist): doors and levers, wells, fountains "
        "and trees, teleporters, traps, pedestals, signs, chests. Each has its name, what it says, and its script as "
        "written (a few lines of Lua: the conditions it checks, what it gives, where it sends the party), which "
        "answers what a switch does, what a well gives and how often, which key a door wants, and what a puzzle's "
        "order is. Barrels, cauldrons, campfires and the like are listed too, without a script: kind, name and, while "
        "one still holds something, effect (\"+2 Might\", for whoever drinks). text narrows it (\"well\", \"key\", "
        "\"MoveToMap\", \"barrel\"). Houses' doors are in get_map.",
        ToolKind::State,
        "map_events",
        TextArgumentSchema,
    },
    {
        "lookup_monster",
        "Monsters of the game's tables by name: level, hp, ac, experience, attacks and their damage type, spells, "
        "what its blows inflict (poison, disease, stone, death, broken items...), resistances and immunities, "
        "whether it flies, its loot, and the outdoor maps it roams. text finds by anything else (\"immune\", "
        "\"stone\", a map's name). Name or text is needed: there are hundreds.",
        ToolKind::Reference,
        "monsters",
        LookupSchema,
    },
    {
        "lookup_item",
        "Items of the game's tables by name: kind, skill, damage dice or armour, value, rarity (artifact, relic), "
        "the enchantment a special item carries, and its description. text finds by anything else (\"artifact\", "
        "\"Weapon2\", a word of the description). Name or text is needed.",
        ToolKind::Reference,
        "items",
        LookupSchema,
    },
    {
        "find_npc",
        "People by name, with where they are (house and map) and every topic of their talk: what it says, the "
        "quest it starts or ends, what it asks for, takes and gives (gold, experience, items, awards), and the "
        "topic's script as written. Topics a script gives them later are marked later. text finds by anything "
        "else: a town (\"Ironfist\"), a quest item, a profession, a word they say. Name or text is needed.",
        ToolKind::Reference,
        "npcs",
        LookupSchema,
    },
    {
        "lookup_quest",
        "Journal quests by their text or QBit id (text takes the number too): who gives the quest and where, "
        "and every way it ends with who ends it, what they ask for, what they take and what they pay (gold, "
        "experience, items, awards) and say. The answer to what a quest pays and where to hand it in. get_quests "
        "lists the party's open quests with the same facts.",
        ToolKind::Reference,
        "quests",
        LookupSchema,
    },
    {
        "get_world_maps",
        "The world's maps. Without arguments: each map's name, file, kind and where its edges lead. With name or "
        "text: the full entries, with treasure level, trap difficulty and damage, respawn days, the monsters its "
        "encounters spawn, monsters_at_start (the monsters placed in the map and what its spawn points make when it "
        "is first entered or respawns: every tier with level and hp, how many groups of what size, the range of "
        "hostile levels and of the hostile count; use it to tell whether a dungeon is too hard yet), and its houses with their type, people, skills taught, training limit, hours and coach "
        "or boat routes (destination, days, weekdays). For planning a journey and finding which town has what.",
        ToolKind::Reference,
        "maps",
        LookupSchema,
    },
    {
        "lookup_mechanics",
        "The rules of the game. Without arguments: the names of everything it holds. With name or text: the stat "
        "bonus table (which stat values give which bonus), the experience each level needs, reputation, chest "
        "traps, which member's skill counts for Disarm, Identify, Repair and Merchant, monster spawn tiers, the "
        "calendar; every skill with what Normal, Expert, Master and Grandmaster add; every stat as the game "
        "describes it; every class with its hit and spell points per level and the stat its spell points come "
        "from. These are this game's rules (the ruleset being played), which differ from the 1998 game's in places.",
        ToolKind::Reference,
        "mechanics",
        LookupSchema,
    },
    {
        "search_map_scripts",
        "The scripted things of every map of the world being played, not only the one the party is on: doors, "
        "levers, chests, wells, teleporters, traps, with what each says and its script as written. name is the "
        "map (its name or file); text finds by anything in the script: an item's name (where a quest item or key "
        "comes from), \"MoveToMap\" (where a map's doors lead), a message, a lever's name. For reading a dungeon's "
        "puzzle before entering it. get_map_events has the party's own map with directions.",
        ToolKind::Reference,
        "map_scripts",
        LookupSchema,
    },
    {
        "lookup_potion",
        "Potion recipes of the active ruleset: what mixes into each potion and what it does. name is the potion, "
        "text an ingredient or an effect. Without arguments: every recipe.",
        ToolKind::Reference,
        "potions",
        LookupSchema,
    },
    {
        "lookup_enchantment",
        "Item enchantments: the standard ones (\"of Might\": the stat raised) and the special ones (\"of "
        "Carnage\", \"Vampiric\": what each does, its rarity class and what it adds to an item's value). Without "
        "arguments: all of them.",
        ToolKind::Reference,
        "enchantments",
        LookupSchema,
    },
    {
        "lookup_hireling",
        "The professions of people the party can hire (Merchant, Gate Master, Wind Master...): what each does and "
        "hire_fee, the gold paid once on hiring, with gold_share_percent, the share they keep from then on of gold "
        "the party loots (corpses, chests, the ground; not quest pay or sales). Without arguments: all of them. Who is for hire on the party's map: get_map_actors.",
        ToolKind::Reference,
        "hirelings",
        LookupSchema,
    },
    {
        "take_screenshot",
        "A picture of the game's screen as it is now, JPEG unless png is true, scaled down so that its longest side "
        "is at most max_size pixels. The game's window must be visible: a minimized window draws nothing.",
        ToolKind::TakeScreenshot,
        nullptr,
        R"({
            "type":"object",
            "properties":{
                "max_size":{
                    "type":"integer",
                    "minimum":256,
                    "maximum":3840,
                    "description":"Longest side in pixels (default 1280). The picture is never scaled up."
                },
                "png":{
                    "type":"boolean",
                    "description":"Lossless PNG, several times larger, for reading small text exactly."
                }
            },
            "additionalProperties":false
        })",
    },
    {
        "list_saves",
        "The saves folder, newest first: the name load_game takes, the save's own name, its map, the game's day and "
        "time of day, and when it was written. Works at the main menu too.",
        ToolKind::SaveCommand,
        "saves",
        NoArgumentsSchema,
    },
    {
        "save_game",
        "Writes a named save (saves/<name>.oysav) at once, without the save screen; a save of that name is "
        "overwritten. Needs control (OPENYAMM_MCP_CONTROL=1 or [mcp] allow_control). Does not mark the playthrough "
        "as assisted. Only when the player asks.",
        ToolKind::SaveCommand,
        "savegame",
        SaveNameSchema,
    },
    {
        "load_game",
        "Loads a save by the name list_saves gives, from the main menu too. What was not saved in the game being "
        "played is lost. Needs control. Only when the player asks.",
        ToolKind::SaveCommand,
        "loadgame",
        SaveNameSchema,
    },
    {
        "list_console_commands",
        "The game's debug console commands: name, usage, description, and whether the command only reads or shows "
        "things (read_only; read_only_with_some_arguments when some of its forms do, such as gold get or qbit "
        "dump). For run_console_command.",
        ToolKind::ListConsoleCommands,
        nullptr,
        NoArgumentsSchema,
    },
    {
        "run_console_command",
        "Runs one line of the game's debug console as if the player typed it (';' chains commands) and returns what "
        "it printed, or an error. The line also shows in the game's console log. The game's window must be visible.",
        ToolKind::RunConsoleCommand,
        nullptr,
        R"({
            "type":"object",
            "properties":{
                "command":{
                    "type":"string",
                    "description":"The console line, such as \"loc\", \"qbit dump active\" or \"gold add 1000\"."
                }
            },
            "required":["command"],
            "additionalProperties":false
        })",
    },
}};

constexpr const char *NotDrawingText =
    "The game's window is not drawing frames (it is minimized or hidden, or the game is busy, such as loading a map), "
    "so the game cannot run commands or take screenshots now: the game's window must be visible. Ask the player to "
    "bring it into view, or wait a moment, then try again. Nothing was run.";

Json errorResponse(const Json &id, int code, const std::string &message)
{
    return {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"error", {{"code", code}, {"message", message}}},
    };
}

Json resultResponse(const Json &id, Json result)
{
    return {
        {"jsonrpc", "2.0"},
        {"id", id},
        {"result", std::move(result)},
    };
}

Json toolTextResult(const std::string &text, bool isError)
{
    return {
        {"content", Json::array({{{"type", "text"}, {"text", text}}})},
        {"isError", isError},
    };
}

std::string encodeBase64(const std::vector<uint8_t> &bytes)
{
    constexpr const char *Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    encoded.reserve((bytes.size() + 2) / 3 * 4);

    for (size_t index = 0; index < bytes.size(); index += 3)
    {
        const size_t remaining = bytes.size() - index;
        const uint32_t chunk = uint32_t(bytes[index]) << 16
            | (remaining > 1 ? uint32_t(bytes[index + 1]) << 8 : 0u)
            | (remaining > 2 ? uint32_t(bytes[index + 2]) : 0u);
        encoded.push_back(Alphabet[(chunk >> 18) & 63u]);
        encoded.push_back(Alphabet[(chunk >> 12) & 63u]);
        encoded.push_back(remaining > 1 ? Alphabet[(chunk >> 6) & 63u] : '=');
        encoded.push_back(remaining > 2 ? Alphabet[chunk & 63u] : '=');
    }

    return encoded;
}

std::string lowerCopy(const std::string &value)
{
    std::string lowered = value;
    std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return lowered;
}

// A skill name to match on: lower case, without spaces ("bodybuilding" names Body Building).
std::string skillKey(const std::string &name)
{
    std::string key = lowerCopy(name);
    key.erase(std::remove(key.begin(), key.end(), ' '), key.end());
    return key;
}

// Whether a member entry (with "position" and "name") is the one the argument names.
bool memberMatches(const Json &member, const std::string &argument)
{
    const std::string wanted = lowerCopy(argument);
    const bool numeric = !wanted.empty() && std::all_of(wanted.begin(), wanted.end(), [](unsigned char character)
    {
        return std::isdigit(character) != 0;
    });

    if (numeric)
    {
        return member.value("position", 0) == std::atoi(wanted.c_str());
    }

    return lowerCopy(member.value("name", std::string())).find(wanted) != std::string::npos;
}

// Keeps only the named member in a member list; false when nobody matches.
bool filterMembers(Json &members, const std::string &argument)
{
    Json kept = Json::array();

    for (const Json &member : members)
    {
        if (memberMatches(member, argument))
        {
            kept.push_back(member);
        }
    }

    if (kept.empty())
    {
        return false;
    }

    members = std::move(kept);
    return true;
}

std::string stringArgument(const Json &arguments, const char *pName)
{
    return arguments.contains(pName) && arguments[pName].is_string() ? arguments[pName].get<std::string>() : "";
}

bool boolArgument(const Json &arguments, const char *pName)
{
    return arguments.contains(pName) && arguments[pName].is_boolean() && arguments[pName].get<bool>();
}

std::string joinedKeys(const Json &object)
{
    std::string text;

    for (Json::const_iterator it = object.begin(); it != object.end(); ++it)
    {
        text += (text.empty() ? "" : ", ") + it.key();
    }

    return text;
}

// find_trainers: one skill of the trainers state (McpGameState trainersJson), narrowed to the party's continent, the
// trainers the party has met and the mastery asked for. Empty with error set when the arguments name no one skill.
Json trainersAnswer(const Json &trainers, const Json &arguments, std::string &error)
{
    const Json::const_iterator skillsIt = trainers.find("skills");

    if (skillsIt == trainers.end() || !skillsIt->is_object() || skillsIt->empty())
    {
        error = "The game reported no skills.";
        return nullptr;
    }

    const Json &skills = *skillsIt;
    const std::string wanted = skillKey(stringArgument(arguments, "skill"));

    if (wanted.empty())
    {
        error = "Name the skill in \"skill\". Skills: " + joinedKeys(skills) + ".";
        return nullptr;
    }

    // The skill of that name, else the skills whose names contain it (case and spaces aside).
    std::vector<std::string> matches;

    for (Json::const_iterator it = skills.begin(); it != skills.end(); ++it)
    {
        if (skillKey(it.key()) == wanted)
        {
            matches = {it.key()};
            break;
        }

        if (skillKey(it.key()).find(wanted) != std::string::npos)
        {
            matches.push_back(it.key());
        }
    }

    if (matches.size() != 1)
    {
        std::string names;

        for (const std::string &match : matches)
        {
            names += (names.empty() ? "" : ", ") + match;
        }

        error = matches.empty()
            ? "No skill matches \"" + stringArgument(arguments, "skill") + "\". Skills: " + joinedKeys(skills) + "."
            : "\"" + stringArgument(arguments, "skill") + "\" matches several skills: " + names + ". Name one.";
        return nullptr;
    }

    constexpr std::array<const char *, 4> Masteries = {"Normal", "Expert", "Master", "Grandmaster"};
    std::string mastery = stringArgument(arguments, "mastery");

    if (!mastery.empty())
    {
        const auto known = std::find_if(Masteries.begin(), Masteries.end(), [&mastery](const char *pName)
        {
            return lowerCopy(pName) == lowerCopy(mastery);
        });

        if (known == Masteries.end())
        {
            error = "\"mastery\" is one of Normal, Expert, Master, Grandmaster.";
            return nullptr;
        }

        mastery = *known;
    }

    const Json &skill = skills[matches.front()];
    const std::string continent = trainers.value("continent", std::string());
    const bool allContinents = boolArgument(arguments, "all_continents");
    // Every trainer unless the caller wants the journal's view (user, 2026-12-11: the tools hide nothing).
    const bool includeUnfound = !boolArgument(arguments, "met_only");
    Json answer = {{"skill", matches.front()}};

    if (!continent.empty())
    {
        answer["party_continent"] = continent;
    }

    if (skill.contains("party"))
    {
        answer["party"] = skill["party"];
    }

    if (skill.contains("shops") && (mastery.empty() || mastery == "Normal"))
    {
        answer["shops"] = skill["shops"];
    }

    if (skill.contains("masteries_by_level") && mastery != "Normal")
    {
        answer["masteries_by_level"] = skill["masteries_by_level"];
    }

    size_t elsewhere = 0;
    size_t unfound = 0;

    for (const char *pMastery : {"Expert", "Master", "Grandmaster"})
    {
        if ((!mastery.empty() && mastery != pMastery) || !skill.contains(pMastery))
        {
            continue;
        }

        Json level = skill[pMastery];
        Json kept = Json::array();
        size_t unfoundHere = 0;

        for (Json trainer : level.value("trainers", Json::array()))
        {
            const std::string trainerContinent = trainer.value("continent", std::string());

            if (!allContinents && !continent.empty() && !trainerContinent.empty() && trainerContinent != continent)
            {
                ++elsewhere;
                continue;
            }

            if (!trainer.value("found", true))
            {
                if (!includeUnfound)
                {
                    ++unfoundHere;
                    continue;
                }
            }
            else
            {
                trainer.erase("found");
            }

            kept.push_back(std::move(trainer));
        }

        level["trainers"] = std::move(kept);

        if (unfoundHere > 0)
        {
            level["not_met_yet"] = unfoundHere;
            unfound += unfoundHere;
        }

        answer[pMastery] = std::move(level);
    }

    if (elsewhere > 0)
    {
        answer["trainers_on_other_continents"] = elsewhere;
    }

    if (unfound > 0)
    {
        answer["note"] = trainers.value("ledger", false)
            ? "Trainers the party has not met are left out, as the journal leaves them out."
            : "Trainers the party has not met are left out, as the journal leaves them out; the Ledger of Teachers, "
              "sold in the taverns of " + (continent.empty() ? std::string("the continent") : continent)
                + ", names them all.";
    }

    return answer;
}

// The line before a state the game did not make for this call.
std::string staleStateNote(const McpStateView &view)
{
    const std::string sinceFrame = std::to_string(std::lround(std::max(0.0, view.secondsSinceLastFrame)));
    const std::string notDrawing = "Note: the game's window is not drawing frames (it is minimized or hidden, or the "
                                   "game is busy, such as loading a map), so the game is paused";

    // The game publishes about once a second while a client is about.
    if (view.stateSecondsBeforeLastFrame <= 1.5)
    {
        return notDrawing + "; this is its state as of its last frame (to within a second), " + sinceFrame
            + " s ago.\n";
    }

    return notDrawing + "; this state is from " + std::to_string(std::lround(view.stateSecondsBeforeLastFrame))
        + " s before its last frame (" + sinceFrame + " s ago) and may be out of date.\n";
}

// The words of a text argument, lower case.
std::vector<std::string> wordsOf(const std::string &text)
{
    std::vector<std::string> words;
    std::string word;

    for (const char character : lowerCopy(text))
    {
        if (std::isspace(static_cast<unsigned char>(character)) != 0)
        {
            if (!word.empty())
            {
                words.push_back(std::move(word));
                word.clear();
            }
        }
        else
        {
            word.push_back(character);
        }
    }

    if (!word.empty())
    {
        words.push_back(std::move(word));
    }

    return words;
}

bool containsWords(const Json &entry, const std::vector<std::string> &words)
{
    if (words.empty())
    {
        return true;
    }

    const std::string text = lowerCopy(entry.dump(-1, ' ', false, Json::error_handler_t::replace));
    return std::all_of(words.begin(), words.end(), [&text](const std::string &word)
    {
        return text.find(word) != std::string::npos;
    });
}

// The field a lookup's name argument is matched on, by the reference key.
const char *lookupNameField(std::string_view key)
{
    if (key == "quests")
    {
        return "text";
    }

    if (key == "potions")
    {
        return "potion";
    }

    if (key == "hirelings")
    {
        return "profession";
    }

    if (key == "map_scripts")
    {
        return "map";
    }

    return "name";
}

// A lookup tool: the entries of its key of the lookup data that match the arguments, in full up to the limit and as
// names beyond it.
Json callReferenceTool(const ToolDefinition &tool, const Json &arguments, const McpGameHandlers &handlers)
{
    const std::shared_ptr<const Json> pReference = handlers.reference ? handlers.reference() : nullptr;

    if (pReference == nullptr)
    {
        return toolTextResult(
            "The game's tables are read once a game is loaded: the player is at the main menu or on a loading "
            "screen. Ask again once they are in the game.",
            false);
    }

    const std::string_view key = tool.pStateKey;
    const Json::const_iterator listIt = pReference->find(tool.pStateKey);

    if (listIt == pReference->end() || !listIt->is_array())
    {
        return toolTextResult(std::string("The game reported no ") + tool.pStateKey + ".", true);
    }

    const std::string name = lowerCopy(stringArgument(arguments, "name"));
    const std::vector<std::string> words = wordsOf(stringArgument(arguments, "text"));
    const bool allWorlds = boolArgument(arguments, "all_worlds");
    const std::string world = pReference->value("world", std::string());
    const char *pNameField = lookupNameField(key);
    const bool listsAll = key == "maps" || key == "potions" || key == "enchantments" || key == "hirelings"
        || key == "mechanics";
    size_t limit = 12;

    if (arguments.contains("limit") && arguments["limit"].is_number_integer())
    {
        limit = size_t(std::clamp<int64_t>(arguments["limit"].get<int64_t>(), 1, 100));
    }

    if (name.empty() && words.empty() && !listsAll)
    {
        return toolTextResult(
            "Give \"name\" (part of the name) or \"text\" (words found anywhere in the entry): there are "
                + std::to_string(listIt->size()) + " entries.",
            true);
    }

    std::vector<const Json *> matches;

    for (const Json &entry : *listIt)
    {
        if (!allWorlds && !world.empty())
        {
            const Json::const_iterator entryWorld = entry.find("world");

            if (entryWorld != entry.end() && entryWorld->is_string() && !entryWorld->get<std::string>().empty()
                && entryWorld->get<std::string>() != world)
            {
                continue;
            }

            const Json::const_iterator entryWorlds = entry.find("worlds");

            if (entryWorlds != entry.end() && entryWorlds->is_array() && !entryWorlds->empty()
                && std::find(entryWorlds->begin(), entryWorlds->end(), Json(world)) == entryWorlds->end())
            {
                continue;
            }
        }

        if (!name.empty())
        {
            const bool named = lowerCopy(entry.value(pNameField, std::string())).find(name) != std::string::npos
                || ((key == "maps" || key == "map_scripts")
                    && lowerCopy(entry.value("file", std::string())).find(name) != std::string::npos);

            if (!named)
            {
                continue;
            }
        }

        if (!containsWords(entry, words))
        {
            continue;
        }

        matches.push_back(&entry);
    }

    if (matches.empty())
    {
        return toolTextResult(
            std::string("Nothing matches") + (allWorlds || world.empty() ? "." : " in this world; all_worlds looks in "
                                                                                 "the others too."),
            false);
    }

    Json answer = Json::array();
    const bool everything = name.empty() && words.empty();

    // Every map at once is an atlas: names and edges. Too many matches of anything come back as names.
    if ((everything && key == "maps") || matches.size() > limit)
    {
        for (const Json *pEntry : matches)
        {
            if (key == "maps")
            {
                Json brief = {{"name", pEntry->value("name", std::string())}, {"file", pEntry->value("file", "")},
                    {"kind", pEntry->value("kind", "")}};

                if (pEntry->contains("edges"))
                {
                    brief["edges"] = (*pEntry)["edges"];
                }

                answer.push_back(std::move(brief));
            }
            else if (key == "quests")
            {
                answer.push_back(std::to_string(pEntry->value("qbit", 0)) + ": " + pEntry->value("text", ""));
            }
            else if (key == "map_scripts")
            {
                answer.push_back(pEntry->value("map", std::string()) + ": event "
                    + std::to_string(pEntry->value("event", 0)) + " " + pEntry->value("name", std::string()));
            }
            else
            {
                answer.push_back(pEntry->value(pNameField, std::string()));
            }
        }

        if (!(everything && key == "maps"))
        {
            answer = {{"matches", matches.size()},
                {"note", "More matches than the limit, so only names: narrow name or text, or raise limit."},
                {"names", std::move(answer)}};
        }
    }
    else
    {
        for (const Json *pEntry : matches)
        {
            answer.push_back(*pEntry);
        }
    }

    return toolTextResult(answer.dump(-1, ' ', false, Json::error_handler_t::replace), false);
}

Json callStateTool(const ToolDefinition &tool, const Json &arguments, const McpGameHandlers &handlers)
{
    if (!handlers.state)
    {
        return toolTextResult("This game does not report its state.", true);
    }

    if (handlers.noteStateKey)
    {
        handlers.noteStateKey(tool.pStateKey);
    }

    const McpStateView view = handlers.state();

    if (view.pState == nullptr)
    {
        return toolTextResult(
            "The game has not reported its state yet (it is still starting, or its window has not drawn a frame "
            "yet). Try again.",
            true);
    }

    const Json &state = *view.pState;

    if (!state.value("game_loaded", false))
    {
        return toolTextResult(
            "No game is loaded: the player is at the main menu or on a loading screen. Ask again once they are in "
            "the game.",
            false);
    }

    const Json::const_iterator sectionIt = state.find(tool.pStateKey);

    if (sectionIt == state.end())
    {
        // A key made only on request is missing from a state the game made before the request.
        return toolTextResult(
            view.fresh ? std::string("The game reported no ") + tool.pStateKey + " state."
                       : std::string("The game makes this answer only when asked, and its window is not drawing "
                                     "frames now (it is minimized or hidden, or a map is loading). Ask the player to "
                                     "bring it into view, or wait a moment, then try again."),
            true);
    }

    Json section = *sectionIt;
    const std::string_view toolName = tool.pName;
    std::string memberArgument = stringArgument(arguments, "member");

    // A position may come as a number. Anything else that is not text names nobody: not the whole party.
    if (arguments.contains("member") && !arguments["member"].is_string())
    {
        if (!arguments["member"].is_number_integer())
        {
            return toolTextResult(
                "\"member\" is a position counted from 1 or part of a name; leave it out for everyone.", true);
        }

        memberArgument = std::to_string(arguments["member"].get<int64_t>());
    }

    if (toolName == "find_trainers")
    {
        std::string error;
        section = trainersAnswer(section, arguments, error);

        if (!error.empty())
        {
            return toolTextResult(error, true);
        }
    }

    if (!memberArgument.empty())
    {
        Json *pMembers = nullptr;

        if (toolName == "get_party" && section.is_array())
        {
            pMembers = &section;
        }
        else if (toolName == "get_inventory" && section.contains("members"))
        {
            pMembers = &section["members"];
            // One member was asked for: the shared pouches are not theirs.
            section.erase("pouches");
        }

        if (pMembers != nullptr && !filterMembers(*pMembers, memberArgument))
        {
            return toolTextResult("No party member matches \"" + memberArgument + "\".", true);
        }
    }

    if (toolName == "get_shops")
    {
        const std::string wanted = lowerCopy(stringArgument(arguments, "house"));

        if (!wanted.empty() && section.is_array())
        {
            Json kept = Json::array();

            for (const Json &shop : section)
            {
                if (lowerCopy(shop.value("name", std::string())).find(wanted) != std::string::npos
                    || lowerCopy(shop.value("type", std::string())).find(wanted) != std::string::npos)
                {
                    kept.push_back(shop);
                }
            }

            if (kept.empty())
            {
                return toolTextResult(
                    "No house on this map that sells or teaches matches \"" + stringArgument(arguments, "house")
                        + "\".",
                    true);
            }

            section = std::move(kept);
        }
    }

    if (toolName == "get_spells" && section.is_object())
    {
        const std::string school = lowerCopy(stringArgument(arguments, "school"));
        const std::string spell = lowerCopy(stringArgument(arguments, "spell"));

        if (!school.empty() || !spell.empty())
        {
            Json kept = Json::object();

            for (Json::const_iterator it = section.begin(); it != section.end(); ++it)
            {
                if (!school.empty() && lowerCopy(it.key()).find(school) == std::string::npos)
                {
                    continue;
                }

                Json spells = Json::array();

                for (const Json &entry : it.value())
                {
                    if (spell.empty() || lowerCopy(entry.value("name", std::string())).find(spell) != std::string::npos)
                    {
                        spells.push_back(entry);
                    }
                }

                if (!spells.empty())
                {
                    kept[it.key()] = std::move(spells);
                }
            }

            if (kept.empty())
            {
                return toolTextResult("No spell matches. Schools: " + joinedKeys(section) + ".", true);
            }

            section = std::move(kept);
        }
    }

    if (toolName == "get_quests" && !arguments.value("include_qbits", false))
    {
        section.erase("set_qbits");
    }

    const std::shared_ptr<const Json> pReference = handlers.reference ? handlers.reference() : nullptr;

    // What the scripts say of each open quest: who gave it and how it ends.
    if (toolName == "get_quests" && pReference != nullptr && pReference->contains("quests")
        && section.contains("journal_tabs"))
    {
        for (Json &tab : section["journal_tabs"])
        {
            if (!tab.contains("quests"))
            {
                continue;
            }

            for (Json &quest : tab["quests"])
            {
                for (const Json &known : (*pReference)["quests"])
                {
                    if (known.value("qbit", 0) != quest.value("qbit", -1))
                    {
                        continue;
                    }

                    for (const char *pKey : {"given_by", "ended_by"})
                    {
                        if (known.contains(pKey))
                        {
                            quest[pKey] = known[pKey];
                        }
                    }

                    break;
                }
            }
        }
    }

    // A spell asked for by name comes with its texts.
    if (toolName == "get_spells" && pReference != nullptr && pReference->contains("spell_texts")
        && !stringArgument(arguments, "spell").empty() && section.is_object())
    {
        const Json &texts = (*pReference)["spell_texts"];

        for (Json::iterator school = section.begin(); school != section.end(); ++school)
        {
            for (Json &spell : school.value())
            {
                const Json::const_iterator text = texts.find(lowerCopy(spell.value("name", std::string())));

                if (text != texts.end())
                {
                    spell.update(*text);
                }
            }
        }
    }

    if (toolName == "get_map_events" && section.is_array())
    {
        const std::vector<std::string> words = wordsOf(stringArgument(arguments, "text"));
        Json kept = Json::array();

        for (const Json &event : section)
        {
            if (containsWords(event, words))
            {
                kept.push_back(event);
            }
        }

        section = std::move(kept);
    }

    // Compact: the reader is a model, and every space costs it.
    std::string text = section.dump(-1, ' ', false, Json::error_handler_t::replace);

    if (!view.fresh)
    {
        text = staleStateNote(view) + text;
    }

    return toolTextResult(text, false);
}

// A command tool's answer that is not its result.
std::optional<Json> commandProblem(const McpCommandResult &result)
{
    switch (result.status)
    {
    case McpCommandStatus::Done:
        return std::nullopt;
    case McpCommandStatus::Failed:
        return toolTextResult(result.text.empty() ? std::string("The command failed.") : result.text, true);
    case McpCommandStatus::NeedsControl:
        return toolTextResult(
            "Not run: \"" + result.text + "\" could change the game, and control is off in this game, so only "
            "console commands that read or show things run. The player can allow control with [mcp] allow_control "
            "= true in the game's settings.ini, or by starting the game with OPENYAMM_MCP_CONTROL=1.",
            true);
    case McpCommandStatus::NotDrawing:
        return toolTextResult(NotDrawingText, true);
    }

    return toolTextResult("The command failed.", true);
}

Json callTool(const ToolDefinition &tool, const Json &arguments, const McpGameHandlers &handlers)
{
    switch (tool.kind)
    {
    case ToolKind::State:
        return callStateTool(tool, arguments, handlers);
    case ToolKind::Reference:
        return callReferenceTool(tool, arguments, handlers);
    case ToolKind::ListConsoleCommands:
    {
        const std::shared_ptr<const Json> pCommands = handlers.consoleCommands ? handlers.consoleCommands() : nullptr;

        if (pCommands == nullptr)
        {
            return toolTextResult("The game's debug console is not ready yet. Try again.", true);
        }

        return toolTextResult(pCommands->dump(-1, ' ', false, Json::error_handler_t::replace), false);
    }
    case ToolKind::RunConsoleCommand:
    {
        const std::string line =
            arguments.contains("command") && arguments["command"].is_string() ? arguments["command"].get<std::string>()
                                                                              : std::string();

        if (line.find_first_not_of(" \t\r\n;") == std::string::npos)
        {
            return toolTextResult("Give the console line to run in \"command\".", true);
        }

        if (!handlers.runConsoleCommand)
        {
            return toolTextResult("This game does not run console commands.", true);
        }

        const McpCommandResult result = handlers.runConsoleCommand(line);

        if (std::optional<Json> problem = commandProblem(result))
        {
            return std::move(*problem);
        }

        return toolTextResult(result.text.empty() ? std::string("(no output)") : result.text, false);
    }
    case ToolKind::SaveCommand:
    {
        std::string line = tool.pStateKey;

        if (line != "saves")
        {
            const std::string name =
                arguments.contains("name") && arguments["name"].is_string() ? arguments["name"].get<std::string>()
                                                                            : std::string();
            // The name goes into a console line: nothing that would end the word or the command (' ', ';').
            const bool plain = !name.empty() && name != "." && name != ".."
                && std::all_of(name.begin(), name.end(), [](unsigned char character)
                {
                    return std::isalnum(character) || character == '_' || character == '-' || character == '.';
                });

            if (!plain)
            {
                return toolTextResult(
                    "Give the save's name in \"name\": letters, digits, '_', '-' and '.' only (list_saves names "
                    "them).", true);
            }

            line += " " + name;
        }

        if (!handlers.runConsoleCommand)
        {
            return toolTextResult("This game does not run console commands.", true);
        }

        const McpCommandResult result = handlers.runConsoleCommand(line);

        if (std::optional<Json> problem = commandProblem(result))
        {
            return std::move(*problem);
        }

        return toolTextResult(result.text.empty() ? std::string("(no output)") : result.text, false);
    }
    case ToolKind::TakeScreenshot:
    case ToolKind::MapPicture:
    {
        McpScreenshotRequest request;
        request.mapPicture = tool.kind == ToolKind::MapPicture;
        request.maxSide = request.mapPicture ? DefaultMapPictureSide : DefaultScreenshotSide;
        request.png = boolArgument(arguments, "png");

        if (arguments.contains("max_size") && arguments["max_size"].is_number())
        {
            const double requested = arguments["max_size"].get<double>();
            request.maxSide = int(std::clamp(requested, double(MinScreenshotSide), double(MaxScreenshotSide)));
        }

        if (!handlers.takeScreenshot)
        {
            return toolTextResult("This game does not take screenshots.", true);
        }

        const McpCommandResult result = handlers.takeScreenshot(request);

        if (std::optional<Json> problem = commandProblem(result))
        {
            return std::move(*problem);
        }

        if (result.image.empty())
        {
            return toolTextResult(
                request.mapPicture ? "This map has no painted picture (get_map_layout gives an indoor map's lines)."
                                   : "The game took no picture.",
                true);
        }

        Json content = Json::array();

        if (!result.text.empty())
        {
            content.push_back({{"type", "text"}, {"text", result.text}});
        }

        content.push_back({
            {"type", "image"},
            {"data", encodeBase64(result.image)},
            {"mimeType", result.imageMimeType.empty() ? std::string("image/png") : result.imageMimeType},
        });
        return {{"content", std::move(content)}, {"isError", false}};
    }
    }

    return toolTextResult("Unknown tool.", true);
}

Json toolList(bool controlAllowed)
{
    Json tools = Json::array();

    for (const ToolDefinition &tool : Tools)
    {
        std::string description = tool.pDescription;
        // The console line changes the game only when control is on.
        const bool changesSaves = tool.kind == ToolKind::SaveCommand && std::string_view(tool.pStateKey) != "saves";
        const bool readOnly = (tool.kind != ToolKind::RunConsoleCommand && !changesSaves) || !controlAllowed;
        Json annotations = {{"readOnlyHint", readOnly}, {"openWorldHint", false}};

        if (tool.kind == ToolKind::RunConsoleCommand)
        {
            description += controlAllowed
                ? " Control is ON in this game: commands that change it (gold add, item give, tp, goto, qbit set) "
                  "run too, and mark the playthrough as assisted; savegame and loadgame run without that mark, as "
                  "the game's own menus do (saves lists what there is to load, and loadgame works from the main "
                  "menu). Use them only when the player asks."
                : " Control is OFF in this game: only commands that read or show things run (loc, map, help, qbit "
                  "dump, gold get); one that would change the game is refused. The player can allow control with "
                  "[mcp] allow_control = true in settings.ini or OPENYAMM_MCP_CONTROL=1.";

            if (!readOnly)
            {
                annotations["destructiveHint"] = true;
                annotations["idempotentHint"] = false;
            }
        }

        if (changesSaves)
        {
            description += controlAllowed ? " Control is ON in this game."
                                          : " Control is OFF in this game: this tool is refused until the player "
                                            "allows control.";

            if (!readOnly)
            {
                annotations["destructiveHint"] = true;
            }
        }

        tools.push_back({
            {"name", tool.pName},
            {"description", std::move(description)},
            {"inputSchema", Json::parse(tool.pInputSchema)},
            {"annotations", std::move(annotations)},
        });
    }

    return tools;
}

// One request or notification; nullopt for a notification.
std::optional<Json> handleOne(const Json &message, const McpGameHandlers &handlers)
{
    if (!message.is_object() || !message.contains("method") || !message["method"].is_string())
    {
        // A response to a request of ours: we send none, so there is nothing to do with it.
        if (message.is_object() && !message.contains("method") && message.contains("id"))
        {
            return std::nullopt;
        }

        return errorResponse(nullptr, InvalidRequest, "Not a JSON-RPC request.");
    }

    const std::string method = message["method"].get<std::string>();

    if (!message.contains("id"))
    {
        return std::nullopt;
    }

    const Json &id = message["id"];
    const Json params =
        message.contains("params") && message["params"].is_object() ? message["params"] : Json::object();

    if (method == "initialize")
    {
        const std::string requested = params.value("protocolVersion", std::string());
        const bool supported = std::find(SupportedProtocolVersions.begin(), SupportedProtocolVersions.end(), requested)
            != SupportedProtocolVersions.end();

        return resultResponse(id, {
            {"protocolVersion", supported ? requested : std::string(SupportedProtocolVersions[0])},
            {"capabilities", {{"tools", {{"listChanged", false}}}}},
            {"serverInfo", {{"name", "openyamm"}, {"title", "OpenYAMM game"}, {"version", "2"}}},
            {"instructions",
                std::string(ServerInstructionsIntro)
                    + (handlers.controlAllowed ? ControlOnInstructions : ControlOffInstructions)},
        });
    }

    if (method == "ping")
    {
        return resultResponse(id, Json::object());
    }

    if (method == "tools/list")
    {
        return resultResponse(id, {{"tools", toolList(handlers.controlAllowed)}});
    }

    if (method == "tools/call")
    {
        const std::string name = params.value("name", std::string());
        const Json arguments =
            params.contains("arguments") && params["arguments"].is_object() ? params["arguments"] : Json::object();

        for (const ToolDefinition &tool : Tools)
        {
            if (name == tool.pName)
            {
                return resultResponse(id, callTool(tool, arguments, handlers));
            }
        }

        return errorResponse(id, InvalidParams, "Unknown tool: " + name);
    }

    return errorResponse(id, MethodNotFound, "Method not found: " + method);
}
}

std::optional<std::string> handleMcpMessage(const std::string &body, const McpGameHandlers &handlers)
{
    const Json message = Json::parse(body, nullptr, false);

    if (message.is_discarded())
    {
        return errorResponse(nullptr, ParseError, "Invalid JSON.").dump();
    }

    if (message.is_array())
    {
        if (message.empty())
        {
            return errorResponse(nullptr, InvalidRequest, "Empty batch.").dump();
        }

        Json responses = Json::array();

        for (const Json &entry : message)
        {
            if (std::optional<Json> response = handleOne(entry, handlers))
            {
                responses.push_back(std::move(*response));
            }
        }

        if (responses.empty())
        {
            return std::nullopt;
        }

        return responses.dump(-1, ' ', false, Json::error_handler_t::replace);
    }

    const std::optional<Json> response = handleOne(message, handlers);

    if (!response)
    {
        return std::nullopt;
    }

    return response->dump(-1, ' ', false, Json::error_handler_t::replace);
}
}
