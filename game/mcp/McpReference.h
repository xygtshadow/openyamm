#pragma once

#include "game/tables/MonsterTable.h"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace OpenYAMM::Game
{
class GameSession;
class ItemTable;
class McpServer;
struct MapAssetInfo;

// What one event of an event script does, as its statements say (read from the script's text, never run): the quest
// bits it sets and clears, what it gives, takes and asks for, whom it gives a new topic, and what it says. Branches are
// not followed: an event that pays only when the party has an item lists both the item (needsItems) and the pay.
struct McpScriptEventFacts
{
    struct TopicChange
    {
        uint32_t npcId = 0;
        uint32_t slot = 0;
        uint32_t eventId = 0;
    };

    struct NpcMove
    {
        uint32_t npcId = 0;
        uint32_t houseId = 0;
    };

    uint32_t id = 0;
    std::string title;
    std::vector<uint32_t> setsQBits;
    std::vector<uint32_t> clearsQBits;
    std::vector<uint32_t> testsQBits;
    std::vector<uint32_t> givesItems;
    std::vector<uint32_t> takesItems;
    std::vector<uint32_t> needsItems;
    std::vector<uint32_t> awards;
    std::vector<uint32_t> autonotes;
    std::vector<uint32_t> opensChests;
    int gold = 0;
    int goldCost = 0;
    int experience = 0;
    int skillPoints = 0;
    std::vector<TopicChange> topicChanges;
    std::vector<NpcMove> npcMoves;
    std::vector<std::string> statements;
    std::vector<std::string> messages;
};

// The events of a script's text by id: registerCall is the call that opens one ("RegisterGlobalEvent" for the global
// script, "RegisterEvent" for a map's).
std::map<uint32_t, McpScriptEventFacts> analyseMcpEventScript(const std::string &luaText, const std::string &registerCall);

// A monster as the lookup tools and the map tool describe it: level, hit points, armour class, attacks, spells, what
// its blows inflict, resistances, loot.
nlohmann::json mcpMonsterJson(
    const MonsterTable &monsters, const MonsterTable::MonsterStatsEntry &stats, const ItemTable *pItems);

// The world's lookup data, one key per lookup tool (McpProtocol.h):
//
//   world         the world id the lookups keep to unless asked for all
//   monsters      every monster with its numbers and the maps whose encounters name it
//   items         every item: kind, skill, dice or armour, value, rarity, description
//   npcs          every NPC with a house: where, and per topic what the event starts, asks for, gives and says
//   quests        every journal quest: who gives it, who ends it, what that takes and pays
//   maps          every map: its numbers (treasure, traps, respawn), encounters, edges, houses and their people, routes
//   potions       what brews what
//   enchantments  the standard and special item enchantments
//   hirelings     the professions followers have, with their weekly cost and what they do
//   spell_texts   each spell's description and what each mastery adds
//   mechanics     the rules: stat bonuses, experience per level, reputation, traps, each stat, skill and class
//   map_scripts   every scripted thing of every map of the world being played: what it says and its script
//
// Main thread. pMap is the loaded map's assets: its global event script is what the quest and topic facts come from.
// readMapScript gives, by a map's file name, its own script (GameDataLoader::readMapEventScriptText) or, with scene
// set, its scene file's text (<map>.scene.yml, where the chests' placed items are); without it the maps' scripts and
// chests are left out.
using McpMapScriptReader = std::function<std::optional<std::string>(const std::string &mapFileName, bool scene)>;
nlohmann::json buildMcpReference(
    const GameSession &session,
    const MapAssetInfo *pMap,
    const std::string &worldId,
    const McpMapScriptReader &readMapScript);

// Builds the lookup data and hands it to the server (McpServer::setReference).
void publishMcpReference(
    McpServer &server,
    const GameSession &session,
    const MapAssetInfo *pMap,
    const std::string &worldId,
    const McpMapScriptReader &readMapScript);
}
