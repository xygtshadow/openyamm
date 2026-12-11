#include "game/mcp/McpReference.h"

#include "game/mcp/McpServer.h"

#include "engine/Localization.h"
#include "game/app/GameSession.h"
#include "game/data/GameDataRepository.h"
#include "game/events/ScriptedEventProgram.h"
#include "game/items/ItemEnchantTables.h"
#include "game/maps/MapAssetLoader.h"
#include "game/party/SkillData.h"
#include "game/tables/AwardTable.h"
#include "game/tables/HouseTable.h"
#include "game/tables/ItemTable.h"
#include "game/tables/JournalQuestTable.h"
#include "game/tables/MapStats.h"
#include "game/tables/MergedBaseTables.h"
#include "game/tables/NpcDialogTable.h"
#include "game/tables/PotionMixingTable.h"
#include "game/tables/SpellTable.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <limits>
#include <cctype>
#include <cstdlib>
#include <set>
#include <string_view>

namespace OpenYAMM::Game
{
namespace
{
using Json = nlohmann::json;

// A topic's script and each of its messages are cut to these lengths: the reader wants the gist of many, not all of one.
constexpr size_t MaxScriptLength = 1800;
constexpr size_t MaxMessageLength = 700;
constexpr size_t MaxMessagesPerEvent = 4;

constexpr std::array<std::pair<MonsterKind, const char *>, 8> MonsterKindNames = {{
    {MonsterKind::Undead, "undead"},
    {MonsterKind::Dragon, "dragon"},
    {MonsterKind::Swimmer, "swimmer"},
    {MonsterKind::Immobile, "immobile"},
    {MonsterKind::Ogre, "ogre"},
    {MonsterKind::Elemental, "elemental"},
    {MonsterKind::Titan, "titan"},
    {MonsterKind::Demon, "demon"},
}};

constexpr std::array<const char *, 23> SpecialAttackNames = {
    "",
    "curse",
    "weakness",
    "sleep",
    "fear",
    "drunk",
    "insanity",
    "poison (weak)",
    "poison (medium)",
    "poison (severe)",
    "disease (weak)",
    "disease (medium)",
    "disease (severe)",
    "paralysis",
    "unconsciousness",
    "death",
    "stone",
    "eradication",
    "breaks an item",
    "breaks armour",
    "breaks a weapon",
    "aging",
    "drains spell points",
};

constexpr std::array<const char *, 28> LootKindNames = {
    "",         "item",   "weapon", "armour", "misc item", "gem",   "ring",    "amulet", "boots", "gauntlets",
    "cloak",    "wand",   "ore",    "scroll", "sword",     "dagger", "axe",     "spear",  "chain", "leather",
    "plate",    "mace",   "club",   "staff",  "bow",       "shield", "helm",    "belt",
};

std::string lowerCopy(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string trimmedCopy(const std::string &value)
{
    const size_t first = value.find_first_not_of(" \t\r\n");

    if (first == std::string::npos)
    {
        return {};
    }

    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string shortened(const std::string &text, size_t length)
{
    return text.size() <= length ? text : text.substr(0, length) + "...";
}

std::string damageText(const MonsterTable::MonsterStatsEntry::DamageProfile &damage)
{
    std::string text;

    if (damage.diceRolls > 0 && damage.diceSides > 0)
    {
        text = std::to_string(damage.diceRolls) + "d" + std::to_string(damage.diceSides);
    }

    if (damage.bonus != 0 || text.empty())
    {
        text += (text.empty() || damage.bonus < 0 ? "" : "+") + std::to_string(damage.bonus);
    }

    return text;
}

void addUnique(std::vector<uint32_t> &values, uint32_t value)
{
    if (std::find(values.begin(), values.end(), value) == values.end())
    {
        values.push_back(value);
    }
}

// The integers of a statement, in order, up to its comment.
std::vector<long> statementNumbers(std::string_view statement)
{
    std::vector<long> numbers;
    const size_t comment = statement.find("--");
    const std::string_view code = statement.substr(0, comment);
    bool inString = false;

    for (size_t index = 0; index < code.size(); ++index)
    {
        const char character = code[index];

        if (character == '"' && (index == 0 || code[index - 1] != '\\'))
        {
            inString = !inString;
            continue;
        }

        if (inString || std::isdigit(static_cast<unsigned char>(character)) == 0)
        {
            continue;
        }

        // A digit inside a name (Players.Member0) is no argument.
        if (index > 0 && (std::isalpha(static_cast<unsigned char>(code[index - 1])) != 0 || code[index - 1] == '_'))
        {
            while (index + 1 < code.size() && std::isalnum(static_cast<unsigned char>(code[index + 1])) != 0)
            {
                ++index;
            }

            continue;
        }

        const bool negative = index > 0 && code[index - 1] == '-';
        long value = 0;

        while (index < code.size() && std::isdigit(static_cast<unsigned char>(code[index])) != 0)
        {
            value = value * 10 + (code[index] - '0');
            ++index;
        }

        --index;
        numbers.push_back(negative ? -value : value);
    }

    return numbers;
}

// The first string literal of a statement, its escapes resolved and line breaks made spaces.
std::string statementString(std::string_view statement)
{
    const size_t first = statement.find('"');

    if (first == std::string_view::npos)
    {
        return {};
    }

    std::string text;

    for (size_t index = first + 1; index < statement.size(); ++index)
    {
        const char character = statement[index];

        if (character == '\\' && index + 1 < statement.size())
        {
            const char escaped = statement[index + 1];
            text.push_back(escaped == 'n' ? ' ' : escaped);
            ++index;
            continue;
        }

        if (character == '"')
        {
            break;
        }

        text.push_back(character);
    }

    return trimmedCopy(text);
}

// The monsters a scene file's text (<map>.scene.yml) starts a map with: the actors placed in it by monster id
// (`actors:` entries, monster_info_id) with what they carry, the items lying in it, and its spawn points for monsters by index (`spawns:` entries of type_id 3).
// Every such point makes one group of the size the map's encounter gives. Index 1 to 3: that encounter, each monster's
// tier rolled by the encounter's difficulty; 4 to 12: all of one tier, encounter (index - 4) % 3 + 1, tier
// (index - 4) / 3 (SpawnPreview.cpp, OutdoorWorldRuntime and IndoorWorldRuntime's spawn loops).
struct SceneMonsters
{
    std::map<int, size_t> placed;
    std::map<int, size_t> spawnPoints;
    // What placed monsters carry: the monster's id and the item's (`carried_item_id`).
    std::vector<std::pair<int, uint32_t>> carried;
    // The items lying in the map by item id (`sprite_objects:` entries; raw_containing_item_hex starts with the
    // item's id, little endian).
    std::map<uint32_t, size_t> groundItems;
};

SceneMonsters sceneMonsters(const std::string &sceneText)
{
    constexpr int ActorSpawnTypeId = 3;
    SceneMonsters result;
    bool inSpawns = false;
    int spawnTypeId = 0;
    int actorMonsterId = 0;
    size_t lineStart = 0;

    while (lineStart < sceneText.size())
    {
        size_t lineEnd = sceneText.find('\n', lineStart);

        if (lineEnd == std::string::npos)
        {
            lineEnd = sceneText.size();
        }

        const std::string rawLine = sceneText.substr(lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;

        if (rawLine.empty())
        {
            continue;
        }

        if (rawLine.front() != ' ')
        {
            inSpawns = rawLine.starts_with("spawns:");
            continue;
        }

        const std::string line = trimmedCopy(rawLine);

        if (line.starts_with("monster_info_id:"))
        {
            actorMonsterId = std::atoi(line.c_str() + 16);

            if (actorMonsterId > 0)
            {
                ++result.placed[actorMonsterId];
            }
        }
        else if (line.starts_with("carried_item_id:"))
        {
            const int itemId = std::atoi(line.c_str() + 16);

            if (itemId > 0 && actorMonsterId > 0)
            {
                result.carried.emplace_back(actorMonsterId, uint32_t(itemId));
            }
        }
        else if (line.starts_with("raw_containing_item_hex:"))
        {
            const size_t open = line.find('"');

            if (open != std::string::npos && line.size() >= open + 9)
            {
                // Four bytes, little endian: "E2060000" is item 0x06E2.
                uint32_t itemId = 0;

                for (size_t byte = 0; byte < 4; ++byte)
                {
                    itemId |= uint32_t(std::strtoul(line.substr(open + 1 + byte * 2, 2).c_str(), nullptr, 16))
                        << (byte * 8);
                }

                if (itemId > 0 && itemId < 0x80000000u)
                {
                    ++result.groundItems[itemId];
                }
            }
        }
        else if (inSpawns && line.starts_with("type_id:"))
        {
            spawnTypeId = std::atoi(line.c_str() + 8);
        }
        else if (inSpawns && line.starts_with("index:") && spawnTypeId == ActorSpawnTypeId)
        {
            ++result.spawnPoints[std::atoi(line.c_str() + 6)];
        }
    }

    return result;
}

// The chests of a scene file's text (<map>.scene.yml `chests:` entries with chest_index and raw_items_hex): what each
// 36-byte item record places, by chest. A record starts with its item id, little endian: above zero a placed item,
// below zero a random one of that treasure level (ChestRuntime buildMaterializedChestView).
std::map<uint32_t, std::vector<int32_t>> sceneChestItems(const std::string &sceneText)
{
    constexpr size_t RecordHexLength = 36 * 2;
    std::map<uint32_t, std::vector<int32_t>> chests;
    std::optional<uint32_t> chest;
    size_t lineStart = 0;

    while (lineStart < sceneText.size())
    {
        size_t lineEnd = sceneText.find('\n', lineStart);

        if (lineEnd == std::string::npos)
        {
            lineEnd = sceneText.size();
        }

        const std::string line = trimmedCopy(sceneText.substr(lineStart, lineEnd - lineStart));
        lineStart = lineEnd + 1;

        if (line.starts_with("- chest_index:"))
        {
            chest = uint32_t(std::max(0l, std::atol(line.c_str() + 14)));
            continue;
        }

        if (!chest || !line.starts_with("raw_items_hex:"))
        {
            continue;
        }

        const size_t open = line.find('"');
        const size_t close = line.rfind('"');

        if (open == std::string::npos || close <= open)
        {
            chest.reset();
            continue;
        }

        const std::string_view hex(line.data() + open + 1, close - open - 1);
        std::vector<int32_t> &items = chests[*chest];

        for (size_t offset = 0; offset + RecordHexLength <= hex.size(); offset += RecordHexLength)
        {
            uint32_t value = 0;

            for (size_t byte = 0; byte < 4; ++byte)
            {
                const std::string pair(hex.substr(offset + byte * 2, 2));
                value |= uint32_t(std::strtoul(pair.c_str(), nullptr, 16)) << (byte * 8);
            }

            if (value != 0)
            {
                items.push_back(int32_t(value));
            }
        }

        chest.reset();
    }

    return chests;
}

Json resistanceJson(const MonsterTable::MonsterStatsEntry &stats)
{
    const std::array<std::pair<const char *, int>, 10> resistances = {{
        {"fire", stats.fireResistance},
        {"air", stats.airResistance},
        {"water", stats.waterResistance},
        {"earth", stats.earthResistance},
        {"mind", stats.mindResistance},
        {"spirit", stats.spiritResistance},
        {"body", stats.bodyResistance},
        {"light", stats.lightResistance},
        {"dark", stats.darkResistance},
        {"physical", stats.physicalResistance},
    }};
    Json json = Json::object();

    for (const auto &[name, value] : resistances)
    {
        if (value >= 200)
        {
            json[name] = "immune";
        }
        else if (value != 0)
        {
            json[name] = value;
        }
    }

    return json;
}

std::string itemName(const ItemTable &items, uint32_t itemId)
{
    const ItemDefinition *pItem = items.get(itemId);
    return pItem != nullptr && !pItem->name.empty() ? trimmedCopy(Engine::localize(pItem->name))
                                                    : "item " + std::to_string(itemId);
}

Json itemNamesJson(const ItemTable &items, const std::vector<uint32_t> &itemIds)
{
    Json names = Json::array();

    for (uint32_t itemId : itemIds)
    {
        names.push_back(itemName(items, itemId));
    }

    return names;
}

// The reference's sources, gathered once.
struct ReferenceContext
{
    const GameDataRepository &data;
    std::map<uint32_t, McpScriptEventFacts> events;
    // Journal quest texts and award texts by id.
    std::map<uint32_t, std::string> questTexts;
    std::map<uint32_t, std::string> awardTexts;
    // The NPCs that offer an event as a topic, from the start or once a script gives it to them.
    std::map<uint32_t, std::set<uint32_t>> npcsByEvent;
    std::map<uint32_t, std::set<uint32_t>> startTopicsByNpc;
    // Houses a script moves an NPC to.
    std::map<uint32_t, std::set<uint32_t>> movedHousesByNpc;
    // The maps' own scripts by map file (lower case), for the world being played.
    std::map<std::string, std::map<uint32_t, McpScriptEventFacts>> mapEvents;
    // The items placed in each map's chests, by map file (lower case) and chest: an item id, or minus the treasure
    // level of a random item.
    std::map<std::string, std::map<uint32_t, std::vector<int32_t>>> mapChests;
    // The monsters each map starts with, by map file (lower case).
    std::map<std::string, SceneMonsters> mapMonsters;
    // Where scripts hand an item out: "Goblinwatch: Chest" for a map's event, "Janice: Goblinwatch" for a topic.
    std::map<uint32_t, std::vector<std::string>> itemSources;
};

std::string mapNameOfHouse(const ReferenceContext &context, const HouseEntry &house)
{
    const MapStatsEntry *pMap = context.data.mapStats().findById(house.mapId);
    return pMap != nullptr ? trimmedCopy(Engine::localize(pMap->name)) : std::string();
}

// "Town Hall, New Sorpigal": the house and its map.
std::string houseText(const ReferenceContext &context, uint32_t houseId)
{
    const HouseEntry *pHouse = context.data.houseTable().get(houseId);

    if (pHouse == nullptr)
    {
        return {};
    }

    const std::string map = mapNameOfHouse(context, *pHouse);
    std::string name = trimmedCopy(Engine::localize(pHouse->name));

    if (name.empty())
    {
        name = pHouse->type;
    }

    return map.empty() ? name : name + ", " + map;
}

std::string npcName(const ReferenceContext &context, uint32_t npcId)
{
    const NpcEntry *pNpc = context.data.npcDialogTable().getNpc(npcId);
    return pNpc != nullptr && !pNpc->name.empty() ? trimmedCopy(Engine::localize(pNpc->name))
                                                  : "NPC " + std::to_string(npcId);
}

// Where an NPC is: its house, else the houses scripts move it to.
Json npcPlacesJson(const ReferenceContext &context, uint32_t npcId)
{
    Json places = Json::array();
    const NpcEntry *pNpc = context.data.npcDialogTable().getNpc(npcId);

    if (pNpc != nullptr && pNpc->houseId != 0)
    {
        const std::string text = houseText(context, pNpc->houseId);

        if (!text.empty())
        {
            places.push_back(text);
        }
    }

    const auto moved = context.movedHousesByNpc.find(npcId);

    if (moved != context.movedHousesByNpc.end())
    {
        for (uint32_t houseId : moved->second)
        {
            const std::string text = houseText(context, houseId);

            if (!text.empty() && std::find(places.begin(), places.end(), text) == places.end())
            {
                places.push_back(text + " (a script moves them here)");
            }
        }
    }

    return places;
}

std::string questText(const ReferenceContext &context, uint32_t qbit)
{
    const auto found = context.questTexts.find(qbit);
    return found != context.questTexts.end() ? found->second : std::string();
}

std::string eventTitle(const ReferenceContext &context, uint32_t eventId)
{
    if (const std::optional<NpcDialogTable::ResolvedTopic> topic = context.data.npcDialogTable().getTopicById(eventId))
    {
        const std::string title = trimmedCopy(Engine::localize(topic->topic));

        if (!title.empty())
        {
            return title;
        }
    }

    const auto found = context.events.find(eventId);
    return found != context.events.end() ? found->second.title : std::string();
}

// What an event gives, as a reward object; null when it gives nothing.
Json rewardJson(const ReferenceContext &context, const McpScriptEventFacts &facts)
{
    Json reward = Json::object();

    if (facts.gold > 0)
    {
        reward["gold"] = facts.gold;
    }

    if (facts.experience > 0)
    {
        reward["experience"] = facts.experience;
    }

    if (facts.skillPoints > 0)
    {
        reward["skill_points"] = facts.skillPoints;
    }

    if (!facts.givesItems.empty())
    {
        reward["items"] = itemNamesJson(context.data.itemTable(), facts.givesItems);
    }

    if (!facts.awards.empty())
    {
        Json awards = Json::array();

        for (uint32_t award : facts.awards)
        {
            const auto found = context.awardTexts.find(award);
            awards.push_back(found != context.awardTexts.end() ? found->second : "award " + std::to_string(award));
        }

        reward["awards"] = std::move(awards);
    }

    return reward.empty() ? Json(nullptr) : reward;
}

// An event as a topic or a quest step reads: what it starts and ends, asks for, takes, costs, gives and says.
Json eventJson(const ReferenceContext &context, const McpScriptEventFacts &facts, bool withScript)
{
    Json json = Json::object();
    Json starts = Json::array();
    Json ends = Json::array();

    for (uint32_t qbit : facts.setsQBits)
    {
        const std::string text = questText(context, qbit);

        if (!text.empty())
        {
            starts.push_back(text);
        }
    }

    for (uint32_t qbit : facts.clearsQBits)
    {
        const std::string text = questText(context, qbit);

        if (!text.empty())
        {
            ends.push_back(text);
        }
    }

    if (!starts.empty())
    {
        json["starts_quest"] = std::move(starts);
    }

    if (!ends.empty())
    {
        json["ends_quest"] = std::move(ends);
    }

    if (!facts.needsItems.empty())
    {
        json["needs"] = itemNamesJson(context.data.itemTable(), facts.needsItems);
    }

    if (!facts.takesItems.empty())
    {
        json["takes"] = itemNamesJson(context.data.itemTable(), facts.takesItems);
    }

    if (facts.goldCost > 0)
    {
        json["costs_gold"] = facts.goldCost;
    }

    Json reward = rewardJson(context, facts);

    if (!reward.is_null())
    {
        json["gives"] = std::move(reward);
    }

    if (!facts.messages.empty())
    {
        json["says"] = facts.messages;
    }

    if (withScript && !facts.statements.empty())
    {
        std::string script;

        for (const std::string &statement : facts.statements)
        {
            // The messages are in "says".
            if (statement.starts_with("evt.SetMessage("))
            {
                continue;
            }

            script += (script.empty() ? "" : "\n") + statement;
        }

        if (!script.empty())
        {
            json["script"] = shortened(script, MaxScriptLength);
        }
    }

    return json;
}

Json monstersJson(const ReferenceContext &context)
{
    const MonsterTable &monsters = context.data.monsterTable();
    // The maps whose encounters name a monster's picture base ("Goblin" for "Goblin A").
    std::map<std::string, std::vector<std::string>> mapsByBase;
    std::map<std::string, std::set<std::string>> worldsByBase;

    for (const MapStatsEntry &map : context.data.mapEntries())
    {
        for (const MapEncounterInfo *pEncounter : {&map.encounter1, &map.encounter2, &map.encounter3})
        {
            const std::string base =
                lowerCopy(pEncounter->pictureName.empty() ? pEncounter->monsterName : pEncounter->pictureName);

            if (base.empty() || base == "0")
            {
                continue;
            }

            if (!map.worldId.empty())
            {
                worldsByBase[base].insert(map.worldId);
            }

            std::vector<std::string> &names = mapsByBase[base];
            const std::string name = trimmedCopy(Engine::localize(map.name));

            if (std::find(names.begin(), names.end(), name) == names.end())
            {
                names.push_back(name);
            }
        }
    }

    std::vector<int> ids;

    for (const auto &[id, stats] : monsters.statsEntries())
    {
        ids.push_back(id);
    }

    std::sort(ids.begin(), ids.end());
    Json list = Json::array();

    for (int id : ids)
    {
        const MonsterTable::MonsterStatsEntry &stats = monsters.statsEntries().at(id);

        if (trimmedCopy(stats.name).empty())
        {
            continue;
        }

        Json json = mcpMonsterJson(monsters, stats, &context.data.itemTable());
        std::string base = lowerCopy(trimmedCopy(stats.pictureName));

        // "goblin a" is the tier A of the encounter "goblin".
        if (base.size() > 2 && base[base.size() - 2] == ' ')
        {
            base.resize(base.size() - 2);
        }

        const auto maps = mapsByBase.find(base);

        if (maps != mapsByBase.end())
        {
            json["roams"] = maps->second;
        }

        // Monsters of the same name live in several worlds: one that roams only another world's maps is that world's.
        if (const auto worlds = worldsByBase.find(base); worlds != worldsByBase.end())
        {
            json["worlds"] = worlds->second;
        }

        list.push_back(std::move(json));
    }

    return list;
}

Json itemsJson(const ReferenceContext &context)
{
    constexpr std::array<const char *, 4> RarityNames = {"", "artifact", "relic", "special"};
    Json list = Json::array();

    for (const ItemDefinition &item : context.data.itemTable().entries())
    {
        const std::string name = trimmedCopy(Engine::localize(item.name));

        // "artifact 544": a table's unused row.
        const bool placeholder = name.starts_with("artifact ") && name.size() > 9
            && std::isdigit(static_cast<unsigned char>(name[9])) != 0;

        if (item.itemId == 0 || name.empty() || placeholder)
        {
            continue;
        }

        Json json = {{"id", item.itemId}, {"name", name}};
        const std::string &kind = item.equipStat;
        const int bonus = std::atoi(item.mod2.c_str());

        if (!kind.empty())
        {
            json["kind"] = kind;
        }

        if (!item.skillGroup.empty() && item.skillGroup != "Misc")
        {
            json["skill"] = item.skillGroup;
        }

        if (kind.starts_with("Weapon") || kind == "Missile")
        {
            if (item.mod1.find('d') != std::string::npos)
            {
                json["damage"] = item.mod1 + (bonus > 0 ? "+" + std::to_string(bonus) : std::string());
            }
        }
        else if (kind == "Armor" || kind == "Shield" || kind == "Helm" || kind == "Belt" || kind == "Cloak"
            || kind == "Gauntlets" || kind == "Boots")
        {
            const int armor = std::atoi(item.mod1.c_str()) + bonus;

            if (armor > 0)
            {
                json["armor"] = armor;
            }
        }
        else
        {
            if (!item.mod1.empty() && item.mod1 != "0")
            {
                json["mod1"] = item.mod1;
            }

            if (!item.mod2.empty() && item.mod2 != "0")
            {
                json["mod2"] = item.mod2;
            }
        }

        if (item.value > 0)
        {
            json["value"] = item.value;
        }

        if (item.rarity != ItemRarity::Common)
        {
            json["rarity"] = RarityNames[size_t(item.rarity)];
        }

        if (!item.varAText.empty() && item.varAText != "0")
        {
            json["enchantment"] = item.varAText;
        }

        if (item.identifyRepairDifficulty > 0)
        {
            json["identify_repair_difficulty"] = item.identifyRepairDifficulty;
        }

        const std::string notes = trimmedCopy(Engine::localizeKnown(item.notes));

        if (!notes.empty())
        {
            json["notes"] = notes;
        }

        if (!item.worldIds.empty())
        {
            json["worlds"] = item.worldIds;
        }

        if (const auto sources = context.itemSources.find(item.itemId); sources != context.itemSources.end())
        {
            json["found"] = sources->second;
        }

        list.push_back(std::move(json));
    }

    return list;
}

Json npcsJson(const ReferenceContext &context)
{
    const NpcDialogTable &npcs = context.data.npcDialogTable();
    const MergedNpcProfessionTable &professions = context.data.mergedNpcProfessionTable();
    std::vector<NpcEntry> entries = npcs.entries();
    std::sort(entries.begin(), entries.end(), [](const NpcEntry &left, const NpcEntry &right)
    {
        return left.id < right.id;
    });
    Json list = Json::array();

    for (const NpcEntry &npc : entries)
    {
        const std::string name = trimmedCopy(Engine::localize(npc.name));

        if (name.empty())
        {
            continue;
        }

        Json json = {{"id", npc.id}, {"name", name}};

        if (const MergedNpcProfessionEntry *pProfession = professions.get(npc.professionId))
        {
            if (!pProfession->profession.empty())
            {
                json["profession"] = Engine::localize(pProfession->profession);
            }
        }

        Json places = npcPlacesJson(context, npc.id);

        if (!places.empty())
        {
            json["at"] = std::move(places);
        }

        if (const HouseEntry *pHouse = context.data.houseTable().get(npc.houseId))
        {
            if (!pHouse->worldId.empty())
            {
                json["world"] = pHouse->worldId;
            }
        }

        // The topics it starts with, then those scripts give it later.
        std::vector<std::pair<uint32_t, bool>> topicIds;

        for (uint32_t topicId : npc.topicIds)
        {
            if (topicId != 0)
            {
                topicIds.emplace_back(topicId, false);
            }
        }

        for (const auto &[eventId, owners] : context.npcsByEvent)
        {
            const bool starts = std::find(npc.topicIds.begin(), npc.topicIds.end(), eventId) != npc.topicIds.end();

            if (owners.contains(npc.id) && !starts)
            {
                topicIds.emplace_back(eventId, true);
            }
        }

        Json topics = Json::array();

        for (const auto &[topicId, later] : topicIds)
        {
            const std::string title = eventTitle(context, topicId);
            const auto facts = context.events.find(topicId);
            Json topic = facts != context.events.end() ? eventJson(context, facts->second, true) : Json::object();

            if (title.empty() && topic.empty())
            {
                continue;
            }

            if (!title.empty())
            {
                topic["topic"] = title;
            }

            topic["event"] = topicId;

            if (later)
            {
                topic["later"] = true;
            }

            // A topic without a script says its table text.
            if (!topic.contains("says"))
            {
                if (const std::optional<NpcDialogTable::ResolvedTopic> resolved = npcs.getTopicById(topicId))
                {
                    const std::string text = trimmedCopy(Engine::localizeKnown(resolved->text));

                    if (!text.empty())
                    {
                        topic["says"] = Json::array({shortened(text, MaxMessageLength)});
                    }
                }
            }

            topics.push_back(std::move(topic));
        }

        if (!topics.empty())
        {
            json["topics"] = std::move(topics);
        }

        // Somebody nowhere with nothing to say is a table's filler row.
        if (!json.contains("at") && !json.contains("topics"))
        {
            continue;
        }

        list.push_back(std::move(json));
    }

    return list;
}

// Who offers an event, with where they are and the topic's name.
Json eventOwnersJson(const ReferenceContext &context, uint32_t eventId)
{
    Json owners = Json::array();
    const auto found = context.npcsByEvent.find(eventId);

    if (found == context.npcsByEvent.end())
    {
        return owners;
    }

    for (uint32_t npcId : found->second)
    {
        Json owner = {{"npc", npcName(context, npcId)}};
        Json places = npcPlacesJson(context, npcId);

        if (!places.empty())
        {
            owner["at"] = std::move(places);
        }

        owners.push_back(std::move(owner));
    }

    return owners;
}

Json questsJson(const ReferenceContext &context)
{
    Json list = Json::array();

    for (const JournalQuestEntry &quest : context.data.journalQuestTable().entries())
    {
        const std::string text = questText(context, quest.qbitId);

        if (text.empty())
        {
            continue;
        }

        Json json = {{"qbit", quest.qbitId}, {"text", text}};

        if (!quest.owner.empty())
        {
            json["journal_tab"] = quest.owner;
        }

        Json givenBy = Json::array();
        Json steps = Json::array();

        for (const auto &[eventId, facts] : context.events)
        {
            const bool sets = std::find(facts.setsQBits.begin(), facts.setsQBits.end(), quest.qbitId)
                != facts.setsQBits.end();
            const bool clears = std::find(facts.clearsQBits.begin(), facts.clearsQBits.end(), quest.qbitId)
                != facts.clearsQBits.end();

            if (!sets && !clears)
            {
                continue;
            }

            Json step = eventJson(context, facts, false);
            step.erase(sets ? "starts_quest" : "ends_quest");
            const std::string title = eventTitle(context, eventId);

            if (!title.empty())
            {
                step["topic"] = title;
            }

            step["event"] = eventId;
            Json owners = eventOwnersJson(context, eventId);

            if (!owners.empty())
            {
                step["who"] = std::move(owners);
            }

            // An event that sets it gives the quest; one that clears it ends it or moves it on.
            (sets ? givenBy : steps).push_back(std::move(step));
        }

        if (!givenBy.empty())
        {
            json["given_by"] = std::move(givenBy);
        }

        if (!steps.empty())
        {
            json["ended_by"] = std::move(steps);
        }

        list.push_back(std::move(json));
    }

    return list;
}

std::string weekdaysText(const std::array<bool, 7> &days)
{
    constexpr std::array<const char *, 7> Names = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};

    if (std::all_of(days.begin(), days.end(), [](bool day) { return day; }))
    {
        return "daily";
    }

    std::string text;

    for (size_t day = 0; day < days.size(); ++day)
    {
        if (days[day])
        {
            text += (text.empty() ? "" : " ") + std::string(Names[day]);
        }
    }

    return text;
}

Json mapsJson(const ReferenceContext &context)
{
    const MapStats &mapStats = context.data.mapStats();
    const NpcDialogTable &npcs = context.data.npcDialogTable();
    std::map<uint32_t, std::vector<const HouseEntry *>> housesByMap;

    for (const auto &[houseId, house] : context.data.houseTable().entries())
    {
        housesByMap[house.mapId].push_back(&house);
    }

    const auto mapName = [&mapStats](const std::string &fileName)
    {
        const MapStatsEntry *pMap = mapStats.findByFileName(fileName);
        return pMap != nullptr ? trimmedCopy(Engine::localize(pMap->name)) : fileName;
    };
    Json list = Json::array();

    for (const MapStatsEntry &map : context.data.mapEntries())
    {
        const std::string name = trimmedCopy(Engine::localize(map.name));

        if (name.empty() || map.fileName.empty())
        {
            continue;
        }

        Json json = {
            {"name", name},
            {"file", map.fileName},
            {"world", map.worldId},
            {"kind", lowerCopy(map.fileName).ends_with(".odm") ? "outdoor" : "indoor"},
            {"treasure_level", map.treasureLevel},
        };

        if (map.disarmDifficulty > 0)
        {
            // A trap is disarmed when the best Disarm Traps value is at least twice this (ChestRuntime).
            json["trap_difficulty"] = map.disarmDifficulty;
            json["trap_damage"] = std::to_string(map.trapDamageD20DiceCount) + "d20";
        }

        if (map.perceptionDifficulty > 0)
        {
            json["perception_difficulty"] = map.perceptionDifficulty;
        }

        if (map.respawnIntervalDays > 0)
        {
            json["respawn_days"] = map.respawnIntervalDays;
        }

        if (map.noTeleport)
        {
            json["no_teleport"] = true;
        }

        Json encounters = Json::array();

        for (const MapEncounterInfo *pEncounter : {&map.encounter1, &map.encounter2, &map.encounter3})
        {
            const std::string base = pEncounter->pictureName.empty() ? pEncounter->monsterName
                                                                     : pEncounter->pictureName;

            if (base.empty() || base == "0")
            {
                continue;
            }

            Json encounter = {{"monster", base}};

            if (pEncounter->difficulty > 0)
            {
                encounter["difficulty"] = pEncounter->difficulty;
            }

            if (pEncounter->maxCount > 0)
            {
                encounter["count"] =
                    std::to_string(pEncounter->minCount) + "-" + std::to_string(pEncounter->maxCount);
            }

            encounters.push_back(std::move(encounter));
        }

        if (!encounters.empty())
        {
            json["encounters"] = std::move(encounters);
        }

        if (const auto found = context.mapMonsters.find(lowerCopy(map.fileName)); found != context.mapMonsters.end())
        {
            // What the map starts with: its placed monsters and what its spawn points make. Tier chances by an
            // encounter's difficulty are IndoorWorldRuntime's IndoorEncounterDifficultyTierWeights.
            constexpr std::array<std::array<int, 3>, 6> TierPercents = {{
                {{100, 0, 0}}, {{90, 8, 2}}, {{70, 20, 10}}, {{50, 30, 20}}, {{30, 40, 30}}, {{10, 50, 40}},
            }};
            const MonsterTable &monsterTable = context.data.monsterTable();
            const SceneMonsters &sceneMonsterCounts = found->second;
            const std::array<const MapEncounterInfo *, 3> slots = {&map.encounter1, &map.encounter2, &map.encounter3};
            Json start = Json::array();
            int lowestLevel = std::numeric_limits<int>::max();
            int highestLevel = 0;
            size_t fewest = 0;
            size_t most = 0;
            int hostileExperienceLow = 0;

            const auto noteLevel = [&lowestLevel, &highestLevel](int level)
            {
                lowestLevel = std::min(lowestLevel, level);
                highestLevel = std::max(highestLevel, level);
            };

            for (const auto &[monsterId, count] : sceneMonsterCounts.placed)
            {
                const MonsterTable::MonsterStatsEntry *pStats = monsterTable.findStatsById(int16_t(monsterId));

                if (pStats == nullptr)
                {
                    continue;
                }

                // Townsfolk are placed too: they say nothing of how hard a map is.
                const bool peaceful = !monsterTable.isHostileToParty(int16_t(monsterId));
                start.push_back({
                    {"monster", pStats->name},
                    {"level", pStats->level},
                    {"hp", pStats->hitPoints},
                    {"placed", count},
                });

                if (peaceful)
                {
                    start.back()["peaceful"] = true;
                    continue;
                }

                noteLevel(pStats->level);
                fewest += count;
                most += count;
                hostileExperienceLow += pStats->experience * int(count);
            }

            for (size_t slot = 0; slot < slots.size(); ++slot)
            {
                const MapEncounterInfo &encounter = *slots[slot];
                const std::string base =
                    encounter.pictureName.empty() ? encounter.monsterName : encounter.pictureName;
                const auto pointsOf = [&sceneMonsterCounts](int index) -> size_t
                {
                    const auto points = sceneMonsterCounts.spawnPoints.find(index);
                    return points == sceneMonsterCounts.spawnPoints.end() ? 0 : points->second;
                };
                const size_t groups = pointsOf(int(slot) + 1);
                const std::array<size_t, 3> fixed = {
                    pointsOf(4 + int(slot)), pointsOf(7 + int(slot)), pointsOf(10 + int(slot))};

                if (base.empty() || base == "0" || groups + fixed[0] + fixed[1] + fixed[2] == 0)
                {
                    continue;
                }

                const std::array<int, 3> &percents = TierPercents[size_t(std::clamp(encounter.difficulty, 0, 5))];
                const int groupLow = std::max(0, std::min(encounter.minCount, encounter.maxCount));
                const int groupHigh = std::max(0, std::max(encounter.minCount, encounter.maxCount));
                Json tiers = Json::array();

                for (size_t tier = 0; tier < 3; ++tier)
                {
                    const MonsterTable::MonsterStatsEntry *pStats =
                        monsterTable.findStatsByPictureName(base + " " + std::string(1, char('A' + tier)));

                    if (pStats == nullptr || (fixed[tier] == 0 && (groups == 0 || percents[tier] == 0)))
                    {
                        continue;
                    }

                    Json tierJson = {{"monster", pStats->name}, {"level", pStats->level}, {"hp", pStats->hitPoints}};

                    if (groups > 0 && percents[tier] > 0)
                    {
                        tierJson["percent_of_mixed_groups"] = percents[tier];
                    }

                    if (fixed[tier] > 0)
                    {
                        tierJson["groups_of_this_tier_only"] = fixed[tier];
                    }

                    noteLevel(pStats->level);
                    tiers.push_back(std::move(tierJson));
                }

                const size_t allGroups = groups + fixed[0] + fixed[1] + fixed[2];
                Json spawned = {
                    {"encounter", base},
                    {"tiers", std::move(tiers)},
                    {"groups", allGroups},
                    {"group_size", std::to_string(groupLow) + "-" + std::to_string(groupHigh)},
                };

                if (groups > 0)
                {
                    spawned["groups_of_mixed_tiers"] = groups;
                }

                fewest += allGroups * size_t(groupLow);
                most += allGroups * size_t(groupHigh);
                start.push_back(std::move(spawned));
            }

            if (!start.empty())
            {
                Json monstersAtStart = {{"list", std::move(start)}};

                if (highestLevel > 0)
                {
                    monstersAtStart["hostile_levels"] =
                        std::to_string(lowestLevel) + "-" + std::to_string(highestLevel);
                    monstersAtStart["hostile_count"] = fewest == most
                        ? std::to_string(most) : std::to_string(fewest) + "-" + std::to_string(most);
                }

                if (hostileExperienceLow > 0)
                {
                    monstersAtStart["placed_hostile_experience"] = hostileExperienceLow;
                }

                json["monsters_at_start"] = std::move(monstersAtStart);
            }
        }

        if (const auto found = context.mapMonsters.find(lowerCopy(map.fileName)); found != context.mapMonsters.end())
        {
            Json carried = Json::array();

            for (const auto &[monsterId, itemId] : found->second.carried)
            {
                const MonsterTable::MonsterStatsEntry *pStats =
                    context.data.monsterTable().findStatsById(int16_t(monsterId));
                carried.push_back((pStats != nullptr ? pStats->name : "monster " + std::to_string(monsterId)) + ": "
                    + itemName(context.data.itemTable(), itemId));
            }

            if (!carried.empty())
            {
                json["carried_by_monsters"] = std::move(carried);
            }

            Json ground = Json::object();

            for (const auto &[itemId, count] : found->second.groundItems)
            {
                const std::string name = itemName(context.data.itemTable(), itemId);
                ground[name] = ground.value(name, size_t(0)) + count;
            }

            if (!ground.empty())
            {
                json["items_on_the_ground"] = std::move(ground);
            }
        }

        Json edges = Json::array();
        const std::array<std::pair<const char *, const std::optional<MapEdgeTransition> *>, 4> sides = {{
            {"north", &map.northTransition},
            {"south", &map.southTransition},
            {"east", &map.eastTransition},
            {"west", &map.westTransition},
        }};

        for (const auto &[side, pTransition] : sides)
        {
            if (pTransition->has_value())
            {
                Json edge = {{"side", side}, {"to", mapName((*pTransition)->destinationMapFileName)}};

                if ((*pTransition)->travelDays > 0)
                {
                    edge["days"] = (*pTransition)->travelDays;
                }

                edges.push_back(std::move(edge));
            }
        }

        if (!edges.empty())
        {
            json["edges"] = std::move(edges);
        }

        if (const auto events = context.mapEvents.find(lowerCopy(map.fileName)); events != context.mapEvents.end())
        {
            std::set<std::string> targets;

            for (const auto &[eventId, facts] : events->second)
            {
                for (const std::string &statement : facts.statements)
                {
                    const std::string target = statement.find("evt.MoveToMap(") != std::string::npos
                        ? statementString(statement) : std::string();

                    if (!target.empty() && target != "0" && lowerCopy(target) != lowerCopy(map.fileName))
                    {
                        targets.insert(mapName(target));
                    }
                }
            }

            if (!targets.empty())
            {
                json["doors_lead_to"] = targets;
            }
        }

        if (const auto chests = context.mapChests.find(lowerCopy(map.fileName)); chests != context.mapChests.end())
        {
            // Which event opens a chest names it ("Crate", "Rock").
            std::map<uint32_t, std::string> chestNames;

            if (const auto events = context.mapEvents.find(lowerCopy(map.fileName)); events != context.mapEvents.end())
            {
                for (const auto &[eventId, facts] : events->second)
                {
                    for (uint32_t chestId : facts.opensChests)
                    {
                        if (!facts.title.empty())
                        {
                            chestNames[chestId] = facts.title;
                        }
                    }
                }
            }

            Json chestsJson = Json::array();

            for (const auto &[chestId, items] : chests->second)
            {
                Json placed = Json::array();
                std::map<int, int> randomByLevel;

                for (int32_t item : items)
                {
                    if (item > 0)
                    {
                        placed.push_back(itemName(context.data.itemTable(), uint32_t(item)));
                    }
                    else
                    {
                        ++randomByLevel[-item];
                    }
                }

                if (placed.empty() && randomByLevel.empty())
                {
                    continue;
                }

                Json chest = {{"chest", chestId}};

                if (const auto named = chestNames.find(chestId); named != chestNames.end())
                {
                    chest["name"] = named->second;
                }

                if (!placed.empty())
                {
                    chest["items"] = std::move(placed);
                }

                if (!randomByLevel.empty())
                {
                    std::string random;

                    for (const auto &[level, count] : randomByLevel)
                    {
                        random += (random.empty() ? "" : ", ") + std::to_string(count) + " of level "
                            + std::to_string(level);
                    }

                    chest["random_items"] = random;
                }

                chestsJson.push_back(std::move(chest));
            }

            if (!chestsJson.empty())
            {
                json["chests"] = std::move(chestsJson);
            }
        }

        const auto houses = housesByMap.find(uint32_t(map.id));

        if (houses != housesByMap.end())
        {
            std::vector<const HouseEntry *> sorted = houses->second;
            std::sort(sorted.begin(), sorted.end(), [](const HouseEntry *pLeft, const HouseEntry *pRight)
            {
                return pLeft->id < pRight->id;
            });
            Json housesJson = Json::array();

            for (const HouseEntry *pHouse : sorted)
            {
                Json people = Json::array();

                for (uint32_t npcId : npcs.getNpcIdsForHouse(pHouse->id))
                {
                    const std::string person = npcName(context, npcId);

                    if (std::find(people.begin(), people.end(), person) == people.end())
                    {
                        people.push_back(person);
                    }
                }

                // A home is worth naming for the people in it.
                if (pHouse->type == "House" && people.empty())
                {
                    continue;
                }

                Json house = Json::object();
                const std::string houseName = trimmedCopy(Engine::localize(pHouse->name));

                if (!houseName.empty() && houseName != pHouse->type)
                {
                    house["name"] = houseName;
                }

                if (!pHouse->type.empty())
                {
                    house["type"] = pHouse->type;
                }

                if (!people.empty())
                {
                    house["people"] = std::move(people);
                }

                if (!pHouse->offeredSkills.empty())
                {
                    Json skills = Json::array();

                    for (const std::string &skill : pHouse->offeredSkills)
                    {
                        skills.push_back(displaySkillName(skill));
                    }

                    house["teaches"] = std::move(skills);
                }

                if (pHouse->trainingMaxLevel > 0)
                {
                    house["trains_to_level"] = pHouse->trainingMaxLevel;
                }

                if (pHouse->openHour != pHouse->closeHour)
                {
                    house["hours"] = std::to_string(pHouse->openHour) + "-" + std::to_string(pHouse->closeHour);
                }

                if (!pHouse->transportRoutes.empty())
                {
                    Json routes = Json::array();

                    for (const HouseEntry::TransportRoute &route : pHouse->transportRoutes)
                    {
                        Json routeJson = {
                            {"to", route.destinationName.empty() ? mapName(route.mapFileName)
                                                                : trimmedCopy(Engine::localize(route.destinationName))},
                            {"days", route.travelDays},
                            {"leaves", weekdaysText(route.daysAvailable)},
                        };

                        if (route.requiredQBit != 0)
                        {
                            routeJson["needs_qbit"] = route.requiredQBit;
                        }

                        routes.push_back(std::move(routeJson));
                    }

                    house["routes"] = std::move(routes);
                }

                housesJson.push_back(std::move(house));
            }

            if (!housesJson.empty())
            {
                json["houses"] = std::move(housesJson);
            }
        }

        list.push_back(std::move(json));
    }

    return list;
}

Json potionsJson(const ReferenceContext &context)
{
    const ItemTable &items = context.data.itemTable();
    const PotionMixingTable &mixing = context.data.potionMixingTable();
    std::map<uint32_t, std::set<std::string>> recipesByResult;

    for (const auto &[heldId, targetId] : mixing.brewingPairs())
    {
        const std::optional<PotionMixingTable::PotionCombination> combination =
            mixing.potionCombination(heldId, targetId);

        if (!combination || combination->noMix || combination->resultItemId == 0)
        {
            continue;
        }

        // A + B and B + A are one recipe.
        std::string first = itemName(items, heldId);
        std::string second = itemName(items, targetId);

        if (second < first)
        {
            std::swap(first, second);
        }

        recipesByResult[combination->resultItemId].insert(first + " + " + second);
    }

    Json list = Json::array();

    for (const auto &[resultId, recipes] : recipesByResult)
    {
        Json json = {{"potion", itemName(items, resultId)}, {"mix", recipes}};

        if (const ItemDefinition *pItem = items.get(resultId))
        {
            const std::string notes = trimmedCopy(Engine::localizeKnown(pItem->notes));

            if (!notes.empty())
            {
                json["does"] = notes;
            }
        }

        list.push_back(std::move(json));
    }

    return list;
}

Json enchantmentsJson(const ReferenceContext &context)
{
    Json list = Json::array();

    for (const StandardItemEnchantEntry &entry : context.data.standardItemEnchantTable().entries())
    {
        if (entry.suffix.empty() && entry.statName.empty())
        {
            continue;
        }

        list.push_back({{"name", Engine::localize(entry.suffix)}, {"type", "standard"}, {"raises", entry.statName}});
    }

    for (const SpecialItemEnchantEntry &entry : context.data.specialItemEnchantTable().entries())
    {
        const std::string name = entry.suffix.empty() ? entry.name : entry.suffix;

        if (name.empty())
        {
            continue;
        }

        Json json = {{"name", Engine::localize(name)}, {"type", "special"}};
        const std::string description = trimmedCopy(Engine::localizeKnown(entry.description));

        if (!description.empty())
        {
            json["does"] = description;
        }

        if (entry.rarityLevel != 0)
        {
            json["rarity"] = std::string(1, entry.rarityLevel);
        }

        if (entry.priceModifier.amount != 0)
        {
            json["value"] = (entry.priceModifier.multiplicative ? "x" : "+")
                + std::to_string(entry.priceModifier.amount);
        }

        list.push_back(std::move(json));
    }

    return list;
}

// The rules of the game an adviser needs and no table of the other lookups holds: each stat and skill as the game
// describes it, the classes' hit and spell points, and the engine's own numbers (stat bonuses, experience per level,
// reputation, traps, which member's skill counts).
Json mechanicsJson(const ReferenceContext &context, const GameSession &session)
{
    Json list = Json::array();
    const CharacterInspectTable &inspect = context.data.characterInspectTable();
    const auto text = [](const std::string &value)
    {
        return trimmedCopy(Engine::localizeKnown(value));
    };

    // Stat bonuses: GameMechanics::primaryStatBonus, one row per step of the table.
    {
        Json rows = Json::array();
        int value = 0;

        while (true)
        {
            const std::optional<int> next = GameMechanics::nextPrimaryStatBonusValue(value);
            rows.push_back({
                {"stat", next ? std::to_string(value) + "-" + std::to_string(*next - 1) : std::to_string(value) + "+"},
                {"bonus", GameMechanics::primaryStatBonus(value)},
            });

            if (!next || *next <= value)
            {
                break;
            }

            value = *next;
        }

        list.push_back({
            {"name", "Stat bonus table"},
            {"kind", "rule"},
            {"text", "The bonus a primary stat's value gives (Might to melee damage, Accuracy to hit, Speed to armour "
                     "class and recovery, Endurance to hit points, Intellect or Personality to spell points, Luck to "
                     "resisting). Raising a stat matters only when it reaches the next row."},
            {"table", std::move(rows)},
        });
    }

    // Experience: what each level needs in all, by the rules of the game being played.
    {
        const ExperienceRules &experience = session.partyState().has_value()
            ? session.partyState()->rules().experience : standardExperienceRules();
        Json rows = Json::array();

        for (uint32_t level = 1; level <= 30; ++level)
        {
            rows.push_back({{"level", level + 1}, {"experience", experience.experienceForNextLevel(level)}});
        }

        list.push_back({
            {"name", "Experience and levels"},
            {"kind", "rule"},
            {"text", "The experience a member needs in all before a training hall will train the level. A kill's "
                     "experience is divided equally among the members able to receive it"
                     + std::string(experience.learningGrantsExperience()
                         ? "; Learning then adds its per cent to that member's share."
                         : "; Learning adds nothing under these rules.")
                     + " A level also needs the training hall's fee and its limit (get_shops, get_world_maps)."},
            {"table", std::move(rows)},
        });
    }

    list.push_back({
        {"name", "Reputation"},
        {"kind", "rule"},
        {"text", "The party's reputation is a number; lower is better. -25 and below Saintly, -24 to -6 Friendly, -5 "
                 "to 5 Neutral, 6 to 24 Unfriendly, 25 and above Notorious. At 25 the guards turn hostile. Hired "
                 "followers add their share. get_overview gives the present word."},
    });
    list.push_back({
        {"name", "Party-wide skills"},
        {"kind", "rule"},
        {"text", "Disarm Traps, Identify Item, Repair Item, Merchant, Identify Monster, Perception and Alchemy use "
                 "the best value among the members able to act, whoever is selected: one member needs each. Disarm "
                 "Traps value is skill plus item bonus, times 1 Normal, 2 Expert, 3 Master, 5 Grandmaster in the "
                 "formula though a Grandmaster never fails."},
    });
    list.push_back({
        {"name", "Chest traps"},
        {"kind", "rule"},
        {"text", "A trapped chest is disarmed, with no roll, when the party's best Disarm Traps value is at least "
                 "twice the map's trap difficulty (get_world_maps trap_difficulty; get_map_loot traps for this map). "
                 "Otherwise it goes off: 5 + Nd20 (N is the map's trap_damage) of fire, air, water or body to every "
                 "member near the chest, less resistance; each member avoids it when a roll below the best "
                 "Perception + 20 comes out above 20."},
    });
    list.push_back({
        {"name", "Calendar"},
        {"kind", "rule"},
        {"text", "A week is 7 days, a month 28 days (4 weeks), a year 12 months (336 days). The game starts on 1 "
                 "January 1168. Coaches and boats run on fixed weekdays (get_world_maps routes); shops restock on "
                 "their own period (get_shops); a map respawns after its respawn_days (get_world_maps)."},
    });
    list.push_back({
        {"name", "Monster spawns"},
        {"kind", "rule"},
        {"text", "A map's spawn point makes one group of the size its encounter gives. A mixed group rolls each "
                 "monster's tier by the encounter's difficulty: difficulty 1 gives 90% of the weakest tier, 8% the "
                 "middle, 2% the strongest; 2: 70/20/10; 3: 50/30/20; 4: 30/40/30; 5: 10/50/40. "
                 "get_world_maps monsters_at_start counts them per map."},
    });

    for (const auto &[key, stat] : inspect.stats())
    {
        if (!stat.name.empty() && !stat.description.empty())
        {
            list.push_back({{"name", text(stat.name)}, {"kind", "stat"}, {"text", text(stat.description)}});
        }
    }

    for (const auto &[key, skill] : inspect.skills())
    {
        if (skill.name.empty())
        {
            continue;
        }

        Json json = {{"name", text(skill.name)}, {"kind", "skill"}, {"text", text(skill.description)}};
        const std::array<std::pair<const char *, const std::string *>, 4> ranks = {{
            {"normal", &skill.normalDescription},
            {"expert", &skill.expertDescription},
            {"master", &skill.masterDescription},
            {"grandmaster", &skill.grandmasterDescription},
        }};

        for (const auto &[rank, pText] : ranks)
        {
            if (!trimmedCopy(*pText).empty())
            {
                json[rank] = text(*pText);
            }
        }

        list.push_back(std::move(json));
    }

    for (const auto &[key, entry] : context.data.classMultiplierTable().entries())
    {
        Json json = {
            {"name", entry.displayName.empty() ? entry.className : text(entry.displayName)},
            {"kind", "class"},
            {"base_hp", entry.baseHealth},
            {"hp_per_level", entry.healthPerLevel},
            {"promotion_step", entry.promotionStep},
        };

        if (entry.manaMode != ClassManaMode::None)
        {
            json["base_sp"] = entry.baseMana;
            json["sp_per_level"] = entry.manaPerLevel;
            json["sp_stat"] = entry.manaMode == ClassManaMode::Intellect ? "Intellect"
                : entry.manaMode == ClassManaMode::Personality ? "Personality"
                : entry.manaMode == ClassManaMode::Mixed ? "Intellect and Personality" : "level only";
        }

        if (const ClassInspectEntry *pClass = inspect.getClass(entry.className))
        {
            json["text"] = text(pClass->description);
        }

        list.push_back(std::move(json));
    }

    return list;
}

Json hirelingsJson(const ReferenceContext &context)
{
    const NpcDialogTable &npcs = context.data.npcDialogTable();
    Json list = Json::array();

    for (const MergedNpcProfessionEntry &entry : context.data.mergedNpcProfessionTable().entries())
    {
        if (entry.profession.empty())
        {
            continue;
        }

        Json json = {{"profession", Engine::localize(entry.profession)}};

        if (entry.weeklyCost > 0)
        {
            // Paid once on hiring; from then on the hireling keeps a hundredth of it as a percentage of looted gold.
            json["hire_fee"] = entry.weeklyCost;
            json["gold_share_percent"] = entry.weeklyCost / 100u;
        }

        for (uint32_t textId : {entry.descriptionTextId, entry.joinTextId})
        {
            const std::optional<std::string> text = textId != 0 ? npcs.getText(textId) : std::nullopt;

            if (text && !trimmedCopy(*text).empty())
            {
                // The table's codes the hire dialog fills in: %01 the person's name, %17 their share of gold found.
                std::string line = trimmedCopy(Engine::localizeKnown(*text));

                for (const auto &[code, value] : std::initializer_list<std::pair<std::string, std::string>>{
                         {"%01", "The " + Engine::localize(entry.profession)},
                         {"%17", std::to_string(entry.weeklyCost / 100u)}})
                {
                    for (size_t at = line.find(code); at != std::string::npos; at = line.find(code, at + value.size()))
                    {
                        line.replace(at, code.size(), value);
                    }
                }

                json[textId == entry.descriptionTextId ? "does" : "says"] = shortened(line, MaxMessageLength);
            }
        }

        list.push_back(std::move(json));
    }

    return list;
}

Json mapScriptsJson(const ReferenceContext &context)
{
    Json list = Json::array();

    for (const MapStatsEntry &map : context.data.mapEntries())
    {
        const auto events = context.mapEvents.find(lowerCopy(map.fileName));

        if (events == context.mapEvents.end())
        {
            continue;
        }

        const std::string mapName = trimmedCopy(Engine::localize(map.name));

        for (const auto &[eventId, facts] : events->second)
        {
            // A house's door says nothing the house list does not.
            const bool door = facts.statements.size() == 1 && facts.statements.front().starts_with("evt.EnterHouse(");

            if (door || facts.statements.empty())
            {
                continue;
            }

            Json json = {{"map", mapName}, {"file", map.fileName}, {"event", eventId}};

            if (!facts.title.empty())
            {
                json["name"] = facts.title;
            }

            if (!facts.messages.empty())
            {
                json["says"] = facts.messages;
            }

            std::string script;

            for (const std::string &statement : facts.statements)
            {
                script += (script.empty() ? "" : "\n") + statement;
            }

            json["script"] = shortened(script, MaxScriptLength);
            list.push_back(std::move(json));
        }
    }

    return list;
}

Json spellTextsJson(const ReferenceContext &context)
{
    Json texts = Json::object();

    for (const SpellEntry &spell : context.data.spellTable().entries())
    {
        const std::string name = trimmedCopy(Engine::localize(spell.name));

        if (name.empty())
        {
            continue;
        }

        Json json = Json::object();
        const std::array<std::pair<const char *, const std::string *>, 5> parts = {{
            {"description", &spell.description},
            {"normal", &spell.normalText},
            {"expert", &spell.expertText},
            {"master", &spell.masterText},
            {"grandmaster", &spell.grandmasterText},
        }};

        for (const auto &[key, pText] : parts)
        {
            const std::string text = trimmedCopy(Engine::localizeKnown(*pText));

            if (!text.empty())
            {
                json[key] = text;
            }
        }

        if (spell.damageBase > 0 || spell.damageDiceSides > 0)
        {
            json["damage"] = std::to_string(spell.damageBase) + " + "
                + (spell.damageDiceMin == spell.damageDiceSides
                        ? std::to_string(spell.damageDiceSides)
                        : std::to_string(spell.damageDiceMin) + "-" + std::to_string(spell.damageDiceSides))
                + " per skill point";
        }

        const std::array<int, 4> recovery = {spell.normalRecoveryTicks, spell.expertRecoveryTicks,
            spell.masterRecoveryTicks, spell.grandmasterRecoveryTicks};
        json["recovery"] = recovery;

        if (!json.empty())
        {
            texts[lowerCopy(name)] = std::move(json);
        }
    }

    return texts;
}
}

std::map<uint32_t, McpScriptEventFacts> analyseMcpEventScript(const std::string &luaText, const std::string &registerCall)
{
    std::map<uint32_t, McpScriptEventFacts> events;
    McpScriptEventFacts *pEvent = nullptr;
    const std::string opening = registerCall + "(";
    size_t lineStart = 0;

    while (lineStart < luaText.size())
    {
        size_t lineEnd = luaText.find('\n', lineStart);

        if (lineEnd == std::string::npos)
        {
            lineEnd = luaText.size();
        }

        const std::string_view rawLine(luaText.data() + lineStart, lineEnd - lineStart);
        lineStart = lineEnd + 1;
        const std::string statement = trimmedCopy(std::string(rawLine));

        if (rawLine.starts_with(opening))
        {
            const std::vector<long> numbers = statementNumbers(rawLine);

            // A one-line registration (a hint without a body) is no event to read.
            if (numbers.empty() || !statement.ends_with("function()"))
            {
                pEvent = nullptr;
                continue;
            }

            pEvent = &events[uint32_t(numbers.front())];
            pEvent->id = uint32_t(numbers.front());
            pEvent->title = statementString(rawLine);
            continue;
        }

        // An event ends at the unindented "end": nested blocks are indented.
        if (rawLine.starts_with("end"))
        {
            pEvent = nullptr;
            continue;
        }

        if (pEvent == nullptr || statement.empty())
        {
            continue;
        }

        pEvent->statements.push_back(statement);
        const std::vector<long> numbers = statementNumbers(statement);
        const auto first = [&numbers]() { return numbers.empty() ? 0u : uint32_t(std::max(0l, numbers.front())); };

        if (statement.find("IsQBitSet(QBit(") != std::string::npos)
        {
            addUnique(pEvent->testsQBits, first());
        }

        if (statement.find("HasItem(") != std::string::npos)
        {
            addUnique(pEvent->needsItems, first());
        }

        if (statement.starts_with("SetQBit(QBit("))
        {
            addUnique(pEvent->setsQBits, first());
        }
        else if (statement.starts_with("ClearQBit(QBit("))
        {
            addUnique(pEvent->clearsQBits, first());
        }
        else if (statement.starts_with("AddValue(Gold,"))
        {
            pEvent->gold += int(first());
        }
        else if (statement.starts_with("SubtractValue(Gold,"))
        {
            pEvent->goldCost = std::max(pEvent->goldCost, int(first()));
        }
        else if (statement.starts_with("AddValue(Experience,"))
        {
            pEvent->experience += int(first());
        }
        else if (statement.starts_with("AddValue(SkillPoints,"))
        {
            pEvent->skillPoints += int(first());
        }
        else if (statement.starts_with("AddValue(InventoryItem("))
        {
            addUnique(pEvent->givesItems, first());
        }
        else if (statement.starts_with("RemoveItem(") || statement.starts_with("evt.RemoveItems("))
        {
            addUnique(pEvent->takesItems, first());
        }
        else if (statement.starts_with("SetAward(Award("))
        {
            addUnique(pEvent->awards, first());
        }
        else if (statement.starts_with("SetAutonote("))
        {
            addUnique(pEvent->autonotes, first());
        }
        else if (statement.starts_with("evt.OpenChest("))
        {
            addUnique(pEvent->opensChests, first());
        }
        else if (statement.starts_with("evt.SetNPCTopic(") && numbers.size() >= 3)
        {
            pEvent->topicChanges.push_back({uint32_t(numbers[0]), uint32_t(numbers[1]), uint32_t(numbers[2])});
        }
        else if (statement.starts_with("evt.MoveNPC(") && numbers.size() >= 2)
        {
            pEvent->npcMoves.push_back({uint32_t(numbers[0]), uint32_t(numbers[1])});
        }
        else if (statement.starts_with("evt.SetMessage(") || statement.starts_with("evt.StatusText("))
        {
            const std::string message = shortened(statementString(statement), MaxMessageLength);

            if (!message.empty() && pEvent->messages.size() < MaxMessagesPerEvent
                && std::find(pEvent->messages.begin(), pEvent->messages.end(), message) == pEvent->messages.end())
            {
                pEvent->messages.push_back(message);
            }
        }
    }

    return events;
}

nlohmann::json mcpMonsterJson(
    const MonsterTable &monsters, const MonsterTable::MonsterStatsEntry &stats, const ItemTable *pItems)
{
    Json json = {
        {"id", stats.id},
        {"name", trimmedCopy(Engine::localize(stats.name))},
        {"level", stats.level},
        {"hp", stats.hitPoints},
        {"ac", stats.armorClass},
        {"experience", stats.experience},
    };
    const auto attackText = [](const std::string &type, const MonsterTable::MonsterStatsEntry::DamageProfile &damage,
                                bool missile, const std::string &missileType)
    {
        std::string text = damageText(damage) + (type.empty() ? "" : " " + lowerCopy(type));

        if (missile)
        {
            text += " (ranged" + (missileType.empty() ? std::string() : ": " + lowerCopy(missileType)) + ")";
        }

        return text;
    };
    json["attack"] = attackText(stats.attack1Type, stats.attack1Damage, stats.attack1HasMissile,
        stats.attack1MissileType);

    if (stats.attack2Chance > 0)
    {
        json["attack_2"] = attackText(stats.attack2Type, stats.attack2Damage, stats.attack2HasMissile,
            stats.attack2MissileType) + ", " + std::to_string(stats.attack2Chance) + "% of attacks";
    }

    const auto spellText = [](const std::string &name, SkillMastery mastery, uint32_t level, int chance)
    {
        return name + " (" + masteryDisplayName(mastery) + " " + std::to_string(level) + "), "
            + std::to_string(chance) + "% of attacks";
    };

    if (stats.hasSpell1)
    {
        json["spell"] = spellText(stats.spell1Name, stats.spell1SkillMastery, stats.spell1SkillLevel,
            stats.spell1UseChance);
    }

    if (stats.hasSpell2)
    {
        json["spell_2"] = spellText(stats.spell2Name, stats.spell2SkillMastery, stats.spell2SkillLevel,
            stats.spell2UseChance);
    }

    if (stats.specialAttackKind != MonsterSpecialAttackKind::None
        && size_t(stats.specialAttackKind) < SpecialAttackNames.size())
    {
        json["blows_inflict"] = std::string(SpecialAttackNames[size_t(stats.specialAttackKind)])
            + (stats.specialAttackLevel > 1 ? " x" + std::to_string(stats.specialAttackLevel) : std::string());
    }

    Json resistances = resistanceJson(stats);

    if (!resistances.empty())
    {
        json["resists"] = std::move(resistances);
    }

    if (stats.canFly)
    {
        json["flies"] = true;
    }

    if (stats.aiType == MonsterTable::MonsterAiType::Wimp)
    {
        json["flees"] = "always";
    }
    else if (stats.aiType == MonsterTable::MonsterAiType::Normal)
    {
        json["flees"] = "when badly hurt";
    }

    Json kinds = Json::array();

    for (const auto &[kind, name] : MonsterKindNames)
    {
        if (stats.hasKind(kind))
        {
            kinds.push_back(name);
        }
    }

    if (!kinds.empty())
    {
        json["kinds"] = std::move(kinds);
    }

    if (stats.explodesOnDeath)
    {
        json["explodes_on_death"] = damageText(stats.deathExplosionDamage) + " " + lowerCopy(stats.deathExplosionType);
    }

    std::string loot;

    if (stats.loot.goldDiceRolls > 0 && stats.loot.goldDiceSides > 0)
    {
        loot = std::to_string(stats.loot.goldDiceRolls) + "d" + std::to_string(stats.loot.goldDiceSides) + " gold";
    }

    if (stats.loot.itemChance > 0 && size_t(stats.loot.itemKind) < LootKindNames.size())
    {
        loot += (loot.empty() ? "" : ", ") + std::to_string(stats.loot.itemChance) + "% a level "
            + std::to_string(stats.loot.itemLevel) + " " + LootKindNames[size_t(stats.loot.itemKind)];
    }

    if (!loot.empty())
    {
        json["loot"] = loot;
    }

    Json drops = Json::array();

    for (const MonsterTable::MonsterDeathDropEntry &drop : monsters.deathDropsForMonsterId(int16_t(stats.id)))
    {
        const std::string name = pItems != nullptr ? itemName(*pItems, drop.itemId) : drop.itemName;
        drops.push_back(name + " " + std::to_string(drop.chancePercent) + "%");
    }

    if (!drops.empty())
    {
        json["drops"] = std::move(drops);
    }

    return json;
}

nlohmann::json buildMcpReference(
    const GameSession &session,
    const MapAssetInfo *pMap,
    const std::string &worldId,
    const McpMapScriptReader &readMapScript)
{
    ReferenceContext context{.data = session.data()};

    if (pMap != nullptr && pMap->globalEventProgram && pMap->globalEventProgram->luaSourceText())
    {
        context.events = analyseMcpEventScript(*pMap->globalEventProgram->luaSourceText(), "RegisterGlobalEvent");
    }

    for (const JournalQuestEntry &quest : context.data.journalQuestTable().entries())
    {
        const std::string text = trimmedCopy(Engine::localizeKnown(quest.text));

        if (!text.empty())
        {
            context.questTexts[quest.qbitId] = text;
        }
    }

    for (const AwardDisplayEntry &award : context.data.awardTable().entries())
    {
        if (award.stateKind == AwardStateKind::CharacterAward)
        {
            context.awardTexts[award.stateId] = trimmedCopy(Engine::localizeKnown(award.text));
        }
    }

    for (const NpcEntry &npc : context.data.npcDialogTable().entries())
    {
        for (uint32_t topicId : npc.topicIds)
        {
            if (topicId != 0)
            {
                context.npcsByEvent[topicId].insert(npc.id);
                context.startTopicsByNpc[npc.id].insert(topicId);
            }
        }
    }

    for (const auto &[eventId, facts] : context.events)
    {
        for (const McpScriptEventFacts::TopicChange &change : facts.topicChanges)
        {
            if (change.eventId != 0)
            {
                context.npcsByEvent[change.eventId].insert(change.npcId);
            }
        }

        for (const McpScriptEventFacts::NpcMove &move : facts.npcMoves)
        {
            if (move.houseId != 0)
            {
                context.movedHousesByNpc[move.npcId].insert(move.houseId);
            }
        }
    }

    if (readMapScript)
    {
        for (const MapStatsEntry &map : context.data.mapEntries())
        {
            if (map.worldId != worldId || map.fileName.empty())
            {
                continue;
            }

            if (const std::optional<std::string> script = readMapScript(map.fileName, false))
            {
                context.mapEvents[lowerCopy(map.fileName)] = analyseMcpEventScript(*script, "RegisterEvent");
            }

            if (const std::optional<std::string> scene = readMapScript(map.fileName, true))
            {
                context.mapChests[lowerCopy(map.fileName)] = sceneChestItems(*scene);
                context.mapMonsters[lowerCopy(map.fileName)] = sceneMonsters(*scene);
            }
        }
    }

    const auto addItemSource = [&context](uint32_t itemId, const std::string &source)
    {
        std::vector<std::string> &sources = context.itemSources[itemId];

        if (sources.size() < 12 && std::find(sources.begin(), sources.end(), source) == sources.end())
        {
            sources.push_back(source);
        }
    };

    for (const MapStatsEntry &map : context.data.mapEntries())
    {
        const auto events = context.mapEvents.find(lowerCopy(map.fileName));

        if (events == context.mapEvents.end())
        {
            continue;
        }

        for (const auto &[eventId, facts] : events->second)
        {
            for (uint32_t itemId : facts.givesItems)
            {
                addItemSource(itemId, trimmedCopy(Engine::localize(map.name)) + ": "
                    + (facts.title.empty() ? "event " + std::to_string(eventId) : facts.title));
            }
        }
    }

    for (const MapStatsEntry &map : context.data.mapEntries())
    {
        const auto chests = context.mapChests.find(lowerCopy(map.fileName));

        if (chests == context.mapChests.end())
        {
            continue;
        }

        for (const auto &[chestId, items] : chests->second)
        {
            for (int32_t item : items)
            {
                if (item > 0)
                {
                    addItemSource(uint32_t(item),
                        trimmedCopy(Engine::localize(map.name)) + ": chest " + std::to_string(chestId));
                }
            }
        }
    }

    for (const MapStatsEntry &map : context.data.mapEntries())
    {
        const auto found = context.mapMonsters.find(lowerCopy(map.fileName));

        if (found == context.mapMonsters.end())
        {
            continue;
        }

        const std::string mapName = trimmedCopy(Engine::localize(map.name));

        for (const auto &[monsterId, itemId] : found->second.carried)
        {
            const MonsterTable::MonsterStatsEntry *pStats =
                context.data.monsterTable().findStatsById(int16_t(monsterId));
            addItemSource(itemId, mapName + ": carried by "
                + (pStats != nullptr ? pStats->name : "monster " + std::to_string(monsterId)));
        }

        for (const auto &[itemId, count] : found->second.groundItems)
        {
            addItemSource(itemId, mapName + ": on the ground");
        }
    }

    for (const auto &[eventId, facts] : context.events)
    {
        const auto owners = context.npcsByEvent.find(eventId);

        for (uint32_t itemId : facts.givesItems)
        {
            if (owners == context.npcsByEvent.end())
            {
                continue;
            }

            for (uint32_t npcId : owners->second)
            {
                addItemSource(itemId, npcName(context, npcId) + ": " + eventTitle(context, eventId));
            }
        }
    }

    return {
        {"world", worldId},
        {"monsters", monstersJson(context)},
        {"items", itemsJson(context)},
        {"npcs", npcsJson(context)},
        {"quests", questsJson(context)},
        {"maps", mapsJson(context)},
        {"potions", potionsJson(context)},
        {"enchantments", enchantmentsJson(context)},
        {"hirelings", hirelingsJson(context)},
        {"spell_texts", spellTextsJson(context)},
        {"mechanics", mechanicsJson(context, session)},
        {"map_scripts", mapScriptsJson(context)},
    };
}

void publishMcpReference(
    McpServer &server,
    const GameSession &session,
    const MapAssetInfo *pMap,
    const std::string &worldId,
    const McpMapScriptReader &readMapScript)
{
    server.setReference(buildMcpReference(session, pMap, worldId, readMapScript));
}
}
