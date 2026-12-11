#include "game/mcp/McpGameState.h"

#include "game/mcp/McpReference.h"
#include "game/mcp/McpServer.h"

#include "engine/Localization.h"
#include "game/app/GameSession.h"
#include "game/data/GameDataRepository.h"
#include "game/debug/DebugConsole.h"
#include "game/events/EventDialogContent.h"
#include "game/events/EventRuntime.h"
#include "game/events/ScriptedEventProgram.h"
#include "game/gameplay/AwardRuntime.h"
#include "game/gameplay/GameMechanics.h"
#include "game/gameplay/GameplayRuntimeInterfaces.h"
#include "game/gameplay/GenericActorDialog.h"
#include "game/gameplay/HouseInteraction.h"
#include "game/gameplay/InteractiveDecorationRules.h"
#include "game/gameplay/HouseServiceRuntime.h"
#include "game/gameplay/MasteryTeacherDialog.h"
#include "game/gameplay/NpcFollowerTypes.h"
#include "game/gameplay/ReputationRuntime.h"
#include "game/gameplay/TrainerDirectory.h"
#include "game/gameplay/TurnBasedCombatRuntime.h"
#include "game/items/ItemRuntime.h"
#include "game/items/PriceCalculator.h"
#include "game/maps/MapAssetLoader.h"
#include "game/outdoor/OutdoorGeometryUtils.h"
#include "game/party/Party.h"
#include "game/party/SkillData.h"
#include "game/party/SpellSchool.h"
#include "game/rules/GameRules.h"
#include "game/tables/AwardTable.h"
#include "game/tables/ClassSkillTable.h"
#include "game/tables/HouseTable.h"
#include "game/tables/ItemTable.h"
#include "game/tables/JournalAutonoteTable.h"
#include "game/tables/JournalHistoryTable.h"
#include "game/tables/JournalQuestTable.h"
#include "game/tables/MapStats.h"
#include "game/tables/MergedBaseTables.h"
#include "game/tables/MonsterTable.h"
#include "game/tables/NpcDialogTable.h"
#include "game/tables/SpellTable.h"
#include "game/ui/CalendarText.h"
#include "game/ui/GameplayBuffHud.h"
#include "game/ui/GameplayOverlayTypes.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <deque>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <vector>

namespace OpenYAMM::Game
{
namespace
{
using Json = nlohmann::json;

constexpr float Pi = 3.14159265358979323846f;
// A place nearer than this to the party is where it stands.
constexpr double HereDistance = 300.0;
// find_trainers lists at most this many of the nearest shops that sell a skill.
constexpr size_t MaxSkillShops = 8;

constexpr std::array<std::pair<EquipmentSlot, const char *>, 16> EquipmentSlotNames = {{
    {EquipmentSlot::MainHand, "main_hand"},
    {EquipmentSlot::OffHand, "off_hand"},
    {EquipmentSlot::Bow, "ranged"},
    {EquipmentSlot::Armor, "armor"},
    {EquipmentSlot::Helm, "helm"},
    {EquipmentSlot::Belt, "belt"},
    {EquipmentSlot::Cloak, "cloak"},
    {EquipmentSlot::Gauntlets, "gauntlets"},
    {EquipmentSlot::Boots, "boots"},
    {EquipmentSlot::Amulet, "amulet"},
    {EquipmentSlot::Ring1, "ring_1"},
    {EquipmentSlot::Ring2, "ring_2"},
    {EquipmentSlot::Ring3, "ring_3"},
    {EquipmentSlot::Ring4, "ring_4"},
    {EquipmentSlot::Ring5, "ring_5"},
    {EquipmentSlot::Ring6, "ring_6"},
}};

constexpr std::array<std::pair<ItemPouch, const char *>, ItemPouchCount> PouchNames = {{
    {ItemPouch::Quest, "quest"},
    {ItemPouch::Crafting, "crafting"},
    {ItemPouch::Alchemy, "alchemy"},
    {ItemPouch::Loot, "loot"},
}};

constexpr std::array<std::pair<MapBoundaryEdge, const char *>, 4> EdgeNames = {{
    {MapBoundaryEdge::North, "north"},
    {MapBoundaryEdge::South, "south"},
    {MapBoundaryEdge::East, "east"},
    {MapBoundaryEdge::West, "west"},
}};

const char *autonoteCategoryName(JournalAutonoteCategory category)
{
    switch (category)
    {
    case JournalAutonoteCategory::Potion:
        return "potions";
    case JournalAutonoteCategory::Fountain:
        return "fountains";
    case JournalAutonoteCategory::Obelisk:
        return "obelisks";
    case JournalAutonoteCategory::Seer:
        return "seers";
    case JournalAutonoteCategory::Trainer:
        return "trainers";
    case JournalAutonoteCategory::Misc:
        break;
    }

    return "misc";
}

// Yaw 0 looks along +X (east) and grows counter-clockwise, towards +Y (north).
const char *compassName(float yawRadians)
{
    constexpr std::array<const char *, 8> Names = {"east", "north-east", "north", "north-west", "west", "south-west",
        "south", "south-east"};
    const float turns = yawRadians / (Pi * 2.0f);
    const int sector = static_cast<int>(std::lround((turns - std::floor(turns)) * 8.0f)) % 8;
    return Names[size_t(sector)];
}

std::string lowerCopy(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character)
    {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

// Some table names end in a space ("Tempus ").
std::string trimmedCopy(const std::string &value)
{
    const size_t first = value.find_first_not_of(' ');

    if (first == std::string::npos)
    {
        return {};
    }

    return value.substr(first, value.find_last_not_of(' ') - first + 1);
}

// The value alone when nothing changes it, else the value with its base.
Json sheetValueJson(const CharacterSheetValue &value)
{
    if (value.base == value.actual)
    {
        return value.actual;
    }

    return std::to_string(value.actual) + " (base " + std::to_string(value.base) + ")";
}

// A member's level: the trained one, with the boosted one in front when a potion, spell or item changes it. Not the
// character sheet's "actual" level, which without a boost is the level the experience would train to
// (can_train_to_level says that).
Json memberLevelJson(const Character &member)
{
    const int64_t bonus = int64_t(member.levelModifier) + int64_t(member.equippedLevelBonus);

    if (bonus == 0)
    {
        return member.level;
    }

    return std::to_string(std::max<int64_t>(1, int64_t(member.level) + bonus)) + " (base "
        + std::to_string(member.level) + ")";
}

Json minutesLeftJson(float remainingSeconds)
{
    if (std::isinf(remainingSeconds))
    {
        return "constant";
    }

    return std::lround(remainingSeconds / 60.0f);
}

// Where (x, y) is seen from the party: the compass direction and the distance in map units.
// How much deep water lies between the party and each terrain cell of the outdoor map, on the route that crosses the
// least of it. Deep water (water terrain) drowns a party without Water Walk or flight: a tenth of each member's hit
// points every second. A cell under a building's footprint (a bridge, a dock) counts as dry. Slopes too steep to climb
// are not judged. Set for the state being built (buildMcpGameState) and worked out on first use.
struct WadeField
{
    const OutdoorMapData *pMapData = nullptr;
    double partyX = 0.0;
    double partyY = 0.0;
    bool built = false;
    std::vector<uint16_t> waterCells;
};

constexpr uint16_t WadeUnreachable = std::numeric_limits<uint16_t>::max();
// OutdoorMovementTuning: walkSpeed 384 times runForwardMultiplier 2.
constexpr double WadeRunSpeed = 768.0;

WadeField &wadeField()
{
    static WadeField field;
    return field;
}

void buildWadeField(WadeField &field)
{
    field.built = true;
    field.waterCells.clear();

    if (field.pMapData == nullptr)
    {
        return;
    }

    const OutdoorMapData &map = *field.pMapData;
    const int side = map.terrainSide;
    const int half = map.terrainHalfSide();
    const double tile = double(OutdoorMapData::TerrainTileSize);
    std::vector<uint8_t> wet(size_t(side) * size_t(side), 0);

    for (int cellY = 0; cellY < side; ++cellY)
    {
        for (int cellX = 0; cellX < side; ++cellX)
        {
            const double centreX = (double(cellX - half) + 0.5) * tile;
            const double centreY = (double(half - cellY) - 0.5) * tile;

            if (!isOutdoorTerrainWater(map, float(centreX), float(centreY)))
            {
                continue;
            }

            bool covered = false;

            for (const OutdoorBModel &bmodel : map.bmodels)
            {
                if (centreX >= bmodel.minX && centreX <= bmodel.maxX && centreY >= bmodel.minY
                    && centreY <= bmodel.maxY)
                {
                    covered = true;
                    break;
                }
            }

            wet[size_t(cellY) * size_t(side) + size_t(cellX)] = covered ? 0 : 1;
        }
    }

    const int startX = std::clamp(int(std::floor(field.partyX / tile)) + half, 0, side - 1);
    const int startY = std::clamp(half - 1 - int(std::floor(field.partyY / tile)), 0, side - 1);
    field.waterCells.assign(size_t(side) * size_t(side), WadeUnreachable);
    std::deque<std::pair<int, int>> open;
    field.waterCells[size_t(startY) * size_t(side) + size_t(startX)] = 0;
    open.emplace_back(startX, startY);

    // 0-1 search: stepping onto dry land costs nothing, onto water one cell.
    while (!open.empty())
    {
        const std::pair<int, int> cell = open.front();
        open.pop_front();
        const uint16_t cost = field.waterCells[size_t(cell.second) * size_t(side) + size_t(cell.first)];

        for (int stepY = -1; stepY <= 1; ++stepY)
        {
            for (int stepX = -1; stepX <= 1; ++stepX)
            {
                const int nextX = cell.first + stepX;
                const int nextY = cell.second + stepY;

                if ((stepX == 0 && stepY == 0) || nextX < 0 || nextY < 0 || nextX >= side || nextY >= side
                    || isOutdoorVoidCell(map, nextX, nextY))
                {
                    continue;
                }

                const size_t index = size_t(nextY) * size_t(side) + size_t(nextX);
                const uint16_t nextCost = uint16_t(cost + wet[index]);

                if (nextCost < field.waterCells[index])
                {
                    field.waterCells[index] = nextCost;

                    if (wet[index] != 0)
                    {
                        open.emplace_back(nextX, nextY);
                    }
                    else
                    {
                        open.emplace_front(nextX, nextY);
                    }
                }
            }
        }
    }
}

// The deep water to cross to reach a place, in world units; 0 when it can be walked to dry, nullopt indoors or off the
// map.
std::optional<int> waterToCross(double x, double y)
{
    WadeField &field = wadeField();

    if (field.pMapData == nullptr)
    {
        return std::nullopt;
    }

    if (!field.built)
    {
        buildWadeField(field);
    }

    const OutdoorMapData &map = *field.pMapData;
    const int side = map.terrainSide;
    const int half = map.terrainHalfSide();
    const double tile = double(OutdoorMapData::TerrainTileSize);
    const int cellX = int(std::floor(x / tile)) + half;
    const int cellY = half - 1 - int(std::floor(y / tile));

    if (cellX < 0 || cellY < 0 || cellX >= side || cellY >= side)
    {
        return std::nullopt;
    }

    const uint16_t cells = field.waterCells[size_t(cellY) * size_t(side) + size_t(cellX)];
    return cells == WadeUnreachable ? std::nullopt : std::optional<int>(int(cells) * OutdoorMapData::TerrainTileSize);
}

void addBearing(Json &json, const IGameplayWorldRuntime &worldRuntime, double x, double y)
{
    // Only when there is water in the way: how far the wade is, how long it takes at a run and what it costs.
    if (const std::optional<int> water = waterToCross(x, y); water && *water > 0)
    {
        const double seconds = double(*water) / WadeRunSpeed;
        json["water_to_cross"] = *water;
        json["wade_seconds"] = std::round(seconds * 10.0) / 10.0;
        json["wade_hp_percent"] = std::min(100L, std::lround(std::floor(seconds) * 10.0));
    }

    const double dx = x - double(worldRuntime.partyX());
    const double dy = y - double(worldRuntime.partyY());
    const double distance = std::hypot(dx, dy);
    // The place itself, for a client that draws the map (get_map_layout gives the frame).
    json["x"] = std::lround(x);
    json["y"] = std::lround(y);

    if (distance < HereDistance)
    {
        json["dir"] = "here";
        return;
    }

    json["dir"] = compassName(float(std::atan2(dy, dx)));
    json["dist"] = std::lround(distance);
}

std::vector<std::string> conditionNames(const Character &member)
{
    std::vector<std::string> names;

    for (const auto &[name, condition] : CharacterConditionNames)
    {
        if (member.conditions.test(size_t(condition)))
        {
            names.emplace_back(name);
        }
    }

    return names;
}

Json itemJson(const Party &party, const InventoryItem &item)
{
    const ItemTable *pItemTable = party.itemTable();
    const ItemDefinition *pDefinition = pItemTable != nullptr ? pItemTable->get(item.objectDescriptionId) : nullptr;
    Json json = Json::object();

    if (pDefinition != nullptr)
    {
        json["name"] = ItemRuntime::displayName(
            item, *pDefinition, party.standardItemEnchantTable(), party.specialItemEnchantTable());

        if (!pDefinition->equipStat.empty())
        {
            json["kind"] = pDefinition->equipStat;
        }
    }
    else
    {
        json["name"] = "Item " + std::to_string(item.objectDescriptionId);
    }

    json["item_id"] = item.objectDescriptionId;

    // What the item's own popup tells once it is identified: its skill, dice or armour, and what it is worth.
    if (pDefinition != nullptr && item.identified)
    {
        const std::string &kind = pDefinition->equipStat;
        const int bonus = std::atoi(pDefinition->mod2.c_str());

        if (!pDefinition->skillGroup.empty() && pDefinition->skillGroup != "Misc")
        {
            json["skill"] = pDefinition->skillGroup;
        }

        if (kind.starts_with("Weapon") || kind == "Missile")
        {
            if (pDefinition->mod1.find('d') != std::string::npos)
            {
                json["damage"] = pDefinition->mod1 + (bonus > 0 ? "+" + std::to_string(bonus) : std::string());
            }
        }
        else if (kind == "Armor" || kind == "Shield" || kind == "Helm" || kind == "Belt" || kind == "Cloak"
            || kind == "Gauntlets" || kind == "Boots")
        {
            const int armor = std::atoi(pDefinition->mod1.c_str()) + bonus;

            if (armor > 0)
            {
                json["armor"] = armor;
            }
        }

        const int value = PriceCalculator::itemValue(
            item, *pDefinition, party.standardItemEnchantTable(), party.specialItemEnchantTable());

        if (value > 0)
        {
            json["value"] = value;
        }
    }

    if (item.quantity > 1)
    {
        json["quantity"] = item.quantity;
    }

    if (!item.identified)
    {
        json["unidentified"] = true;
    }

    if (item.broken)
    {
        json["broken"] = true;
    }

    if (item.maxCharges > 0)
    {
        json["charges"] = item.currentCharges;
    }

    return json;
}

Json dateJson(float gameMinutes)
{
    const int totalMinutes = std::max(0, static_cast<int>(std::floor(gameMinutes)));
    const int totalDays = totalMinutes / (24 * 60);
    const int year = 1168 + totalDays / (12 * 28);
    const int month = 1 + (totalDays / 28) % 12;
    const int day = 1 + totalDays % 28;
    char clock[8] = {};
    std::snprintf(clock, sizeof(clock), "%02d:%02d", (totalMinutes / 60) % 24, totalMinutes % 60);

    return {
        {"date", formatCalendarDate(day, month, year)},
        {"weekday", weekdayName(1 + totalDays % 7)},
        {"time", clock},
        {"days_played", totalDays},
    };
}

const MapStatsEntry *currentMapEntry(const GameSession &session)
{
    return session.data().mapStats().findByFileName(session.currentMapFileName());
}

std::string mapDisplayName(const GameSession &session, const std::string &fileName)
{
    const MapStatsEntry *pMap = session.data().mapStats().findByFileName(fileName);
    return pMap != nullptr && !pMap->name.empty() ? Engine::localize(pMap->name) : fileName;
}

Json mapJson(const GameSession &session, const IGameplayWorldRuntime &worldRuntime)
{
    Json json = {{"file", session.currentMapFileName()}, {"indoor", worldRuntime.isIndoorMap()}};
    json["name"] = worldRuntime.mapName();

    if (const MapStatsEntry *pMap = currentMapEntry(session))
    {
        json["name"] = Engine::localize(pMap->name);

        if (!pMap->worldId.empty())
        {
            json["world"] = pMap->worldId;
        }
    }

    return json;
}

// The classes a class promotes to next, as ClassSkillTable walks them: class_extra.txt's next promotion step of the
// class's kind, else the built-in promotion lines.
std::vector<std::string> nextPromotionClasses(const ClassSkillTable &table, const std::string &className)
{
    if (const ClassMetadataEntry *pMetadata = table.classMetadata(className))
    {
        std::vector<std::string> classes = table.classNamesOfKind(pMetadata->classKind, pMetadata->promotionStep + 1);

        if (!classes.empty())
        {
            return classes;
        }
    }

    return promotionClassNames(className);
}

// Every class ahead of a class in its promotion lines, nearest first, with the class each is promoted from.
std::vector<std::pair<std::string, std::string>> promotionLine(const ClassSkillTable &table, const std::string &start)
{
    std::vector<std::pair<std::string, std::string>> line;
    std::set<std::string> seen = {canonicalClassName(start)};
    std::vector<std::string> pending = {start};

    for (size_t index = 0; index < pending.size(); ++index)
    {
        const std::string from = pending[index];

        for (const std::string &next : nextPromotionClasses(table, from))
        {
            if (seen.insert(canonicalClassName(next)).second)
            {
                line.emplace_back(next, index == 0 ? std::string() : from);
                pending.push_back(next);
            }
        }
    }

    return line;
}

// How far a member is in a skill and can get: the skill sheet's level and mastery, the highest mastery the class allows
// now and after promotions (the skill popup's), and what the next mastery needs.
struct SkillReach
{
    const CharacterSkill *pSkill = nullptr;
    SkillMastery classMax = SkillMastery::None;
    SkillMastery promotedMax = SkillMastery::None;
};

SkillReach skillReach(
    const Party &party,
    const ClassSkillTable &table,
    const Character &member,
    const std::string &skill)
{
    const SkillRules &rules = party.rules().skills;
    SkillReach reach;
    const CharacterSkill *pSkill = member.findSkill(skill);
    reach.pSkill = pSkill != nullptr && pSkill->level > 0 ? pSkill : nullptr;
    reach.classMax = rules.masteryCap(member, skill, table.getEffectiveCap(member.className, member.raceId, skill));
    reach.promotedMax = std::max(reach.classMax, rules.promotedMasteryCap(member, skill,
        table.getHighestPromotionEffectiveCap(member.className, member.raceId, skill)));
    return reach;
}

// MAW's skills that gain their masteries by level, by canonical skill.
std::map<std::string, std::array<uint32_t, 3>> masteryLadders(const Party &party)
{
    std::map<std::string, std::array<uint32_t, 3>> ladders;

    for (const auto &[skill, levels] : party.rules().skills.teacherlessMasteryLadders())
    {
        ladders[skill] = levels;
    }

    return ladders;
}

// What the member's next mastery of the skill needs, in words; empty at the top.
std::string nextMasteryText(
    const Party &party,
    const std::string &skill,
    const SkillReach &reach,
    const std::map<std::string, std::array<uint32_t, 3>> &ladders)
{
    if (reach.pSkill == nullptr)
    {
        if (reach.classMax != SkillMastery::None)
        {
            return "not learned: a shop or guild teaches it";
        }

        return reach.promotedMax != SkillMastery::None ? "learnable after a promotion" : "";
    }

    const SkillMastery mastery = std::max(reach.pSkill->mastery, SkillMastery::Normal);

    if (mastery >= SkillMastery::Grandmaster || mastery >= reach.promotedMax)
    {
        return "";
    }

    const SkillMastery next = SkillMastery(int(mastery) + 1);
    const std::string nextName = masteryDisplayName(next);
    const auto ladder = ladders.find(skill);
    const uint32_t level = ladder != ladders.end()
        ? ladder->second[size_t(int(next) - int(SkillMastery::Expert))]
        : party.rules().skills.masteryRequiredLevel(skill, next);

    if (reach.classMax < next)
    {
        return nextName + " after a promotion (skill " + std::to_string(level) + ")";
    }

    if (ladder != ladders.end())
    {
        return nextName + " by itself at skill " + std::to_string(level);
    }

    if (reach.pSkill->level < level)
    {
        return nextName + ": needs skill " + std::to_string(level) + ", then a trainer";
    }

    return nextName + ": ready for a trainer";
}

// One skill of a member: level, mastery, the class's highest masteries and the next step.
Json skillProgressJson(
    const Party &party,
    const Character &member,
    const std::string &skill,
    const SkillReach &reach,
    const std::map<std::string, std::array<uint32_t, 3>> &ladders)
{
    Json json = Json::object();

    if (reach.pSkill != nullptr)
    {
        json["level"] = reach.pSkill->level;
        json["mastery"] = masteryDisplayName(std::max(reach.pSkill->mastery, SkillMastery::Normal));
    }

    if (reach.classMax != SkillMastery::None)
    {
        json["class_max"] = masteryDisplayName(reach.classMax);
    }

    if (reach.promotedMax > reach.classMax)
    {
        json["promoted_max"] = masteryDisplayName(reach.promotedMax);
    }

    const std::string next = nextMasteryText(party, skill, reach, ladders);

    if (!next.empty())
    {
        json["next"] = next;
    }

    // Standard raises cost the new level; a ruleset's shared schools cost less (MAW).
    if (reach.pSkill != nullptr && party.rules().skills.skillRaiseCost(member, skill) != reach.pSkill->level + 1)
    {
        json["raise_cost"] = party.rules().skills.skillRaiseCost(member, skill);
    }

    return json;
}

Json memberLineJson(const Party &party, const Character &member, size_t memberIndex)
{
    const CharacterSheetSummary sheet = GameMechanics::buildCharacterSheetSummary(
        member, party.itemTable(), party.standardItemEnchantTable(), party.specialItemEnchantTable(), {},
        party.rules().experience);
    Json json = {
        {"position", memberIndex + 1},
        {"name", member.name},
        {"class", party.rules().classes.displayName(party, member)},
        {"level", memberLevelJson(member)},
        {"hp", std::to_string(sheet.health.current) + "/" + std::to_string(sheet.health.maximum)},
        {"sp", std::to_string(sheet.spellPoints.current) + "/" + std::to_string(sheet.spellPoints.maximum)},
    };
    const std::vector<std::string> conditions = conditionNames(member);

    if (!conditions.empty())
    {
        json["conditions"] = conditions;
    }

    if (sheet.canTrainToNextLevel)
    {
        json["can_train"] = true;
    }

    if (member.skillPoints > 0)
    {
        json["skill_points"] = member.skillPoints;
    }

    return json;
}

Json overviewJson(
    const GameSession &session,
    const Party &party,
    const IGameplayWorldRuntime &worldRuntime,
    const std::string &worldId)
{
    Json overview = Json::object();
    overview["world"] = worldId;
    overview["ruleset"] = session.ruleset().id;
    overview["map"] = mapJson(session, worldRuntime);

    const float yawRadians = worldRuntime.gameplayCameraYawRadians();
    const float turns = yawRadians / (Pi * 2.0f);
    overview["position"] = {
        {"x", std::lround(worldRuntime.partyX())},
        {"y", std::lround(worldRuntime.partyY())},
        {"z", std::lround(worldRuntime.partyFootZ())},
        {"facing", compassName(yawRadians)},
        {"heading", std::lround((turns - std::floor(turns)) * 360.0f)},
    };
    overview["date"] = dateJson(worldRuntime.gameMinutes());
    overview["gold"] = party.gold();
    overview["bank_gold"] = party.bankGold();
    overview["food"] = party.food();

    if (party.fineGold() > 0)
    {
        overview["unpaid_fine"] = party.fineGold();
    }

    overview["days_without_rest"] = party.daysWithoutRest();

    // The quick reference's reputation: the map's, with the followers' share; rules where it counts for nothing (MAW)
    // have none.
    if (party.rules().monsters.reputationCounts())
    {
        overview["reputation"] = reputationLabel(
            effectivePartyReputation(worldRuntime.currentLocationReputation(), worldRuntime.eventRuntimeState()));
    }

    if (session.turnBasedCombatRuntime().active())
    {
        overview["turn_based_combat"] = true;
    }

    overview["objectives_done"] = party.objectivesDone();

    Json buffs = Json::array();

    for (size_t buffIndex = 0; buffIndex < PartyBuffCount; ++buffIndex)
    {
        const PartyBuffState *pBuff = party.partyBuff(PartyBuffId(buffIndex));

        if (pBuff != nullptr && pBuff->active())
        {
            buffs.push_back({
                {"name", Engine::localize(GameplayBuffHudDefinitions[buffIndex].pName)},
                {"minutes_left", minutesLeftJson(pBuff->remainingSeconds)},
            });
        }
    }

    if (!buffs.empty())
    {
        overview["party_spells"] = std::move(buffs);
    }

    Json followers = Json::array();

    if (party.npcFollowersActive())
    {
        const MergedNpcProfessionTable &professions = session.data().mergedNpcProfessionTable();

        for (const HiredNpcFollower &follower : party.hiredNpcFollowers())
        {
            Json json = {{"name", follower.name}};
            const MergedNpcProfessionEntry *pProfession = professions.get(follower.professionId);

            if (pProfession != nullptr && !pProfession->profession.empty())
            {
                json["profession"] = Engine::localize(pProfession->profession);
            }

            json["gold_share_percent"] = follower.weeklyCost / 100u;
            followers.push_back(std::move(json));
        }
    }

    for (const Mm9PartyHireling &hireling : party.hirelings())
    {
        Json json = {
            {"name", hireling.character.name},
            {"level", hireling.character.level},
            {"hp", std::to_string(hireling.character.health) + "/" + std::to_string(hireling.character.maxHealth)},
        };

        if (hireling.nextWageGameMinutes > 0.0f)
        {
            json["days_to_wage"] =
                std::max(0L, std::lround((hireling.nextWageGameMinutes - worldRuntime.gameMinutes()) / 1440.0f));
        }

        followers.push_back(std::move(json));
    }

    if (!followers.empty())
    {
        overview["followers"] = std::move(followers);
    }

    Json members = Json::array();
    const std::vector<Character> &partyMembers = party.members();

    for (size_t memberIndex = 0; memberIndex < partyMembers.size(); ++memberIndex)
    {
        members.push_back(memberLineJson(party, partyMembers[memberIndex], memberIndex));
    }

    overview["members"] = std::move(members);
    return overview;
}

// The class's promotions and the skills each would let the member take further than the class does now.
Json promotionsJson(const Party &party, const ClassSkillTable &table, const Character &member)
{
    const SkillRules &rules = party.rules().skills;
    Json promotions = Json::array();

    for (const auto &[className, from] : promotionLine(table, member.className))
    {
        std::map<std::string, std::string> raises;

        for (const std::string &skill : allCanonicalSkillNames())
        {
            if (!skillAvailable(skill) || isTaughtOnlySkill(skill))
            {
                continue;
            }

            const SkillMastery now =
                rules.masteryCap(member, skill, table.getEffectiveCap(member.className, member.raceId, skill));
            const SkillMastery promoted =
                rules.promotedMasteryCap(member, skill, table.getEffectiveCap(className, member.raceId, skill));

            if (promoted > now)
            {
                raises[displaySkillName(skill)] = masteryDisplayName(promoted);
            }
        }

        Json promotion = {{"class", displayClassName(className)}};

        if (!from.empty())
        {
            promotion["after"] = displayClassName(from);
        }

        promotion["raises"] = std::move(raises);
        promotions.push_back(std::move(promotion));
    }

    return promotions;
}

Json memberSheetJson(const GameSession &session, const Party &party, const Character &member, size_t memberIndex)
{
    const GameDataRepository &data = session.data();
    const ExperienceRules &experience = party.rules().experience;
    const CharacterSheetSummary sheet = GameMechanics::buildCharacterSheetSummary(
        member, party.itemTable(), party.standardItemEnchantTable(), party.specialItemEnchantTable(), {}, experience);
    Json json = Json::object();
    json["position"] = memberIndex + 1;
    json["name"] = member.name;
    json["class"] = party.rules().classes.displayName(party, member);

    if (const std::optional<std::string> raceName = data.mergedCharacterSelectionTable().raceNameForId(member.raceId))
    {
        json["race"] = *raceName;
    }

    json["level"] = memberLevelJson(member);
    json["experience"] = member.experience;
    json["next_level_at"] = experience.experienceForNextLevel(member.level);

    if (sheet.canTrainToNextLevel)
    {
        json["can_train_to_level"] = GameMechanics::maximumTrainableLevelFromExperience(member, experience);
    }

    json["skill_points"] = member.skillPoints;

    if (member.techPoints > 0)
    {
        json["tech_points"] = member.techPoints;
    }

    // Characters made without a birth year (the debug console's) show "N/A" in the game.
    if (sheet.ageText != Engine::tr("N/A"))
    {
        json["age"] = sheet.ageText;
    }
    json["hp"] = std::to_string(sheet.health.current) + "/" + std::to_string(sheet.health.maximum);
    json["sp"] = std::to_string(sheet.spellPoints.current) + "/" + std::to_string(sheet.spellPoints.maximum);
    const std::vector<std::string> conditions = conditionNames(member);

    if (!conditions.empty())
    {
        json["conditions"] = conditions;
    }

    json["stats"] = {
        {"might", sheetValueJson(sheet.might)},
        {"intellect", sheetValueJson(sheet.intellect)},
        {"personality", sheetValueJson(sheet.personality)},
        {"endurance", sheetValueJson(sheet.endurance)},
        {"accuracy", sheetValueJson(sheet.accuracy)},
        {"speed", sheetValueJson(sheet.speed)},
        {"luck", sheetValueJson(sheet.luck)},
    };
    json["armor_class"] = sheetValueJson(sheet.armorClass);
    json["resistances"] = {
        {"fire", sheetValueJson(sheet.fireResistance)},
        {"air", sheetValueJson(sheet.airResistance)},
        {"water", sheetValueJson(sheet.waterResistance)},
        {"earth", sheetValueJson(sheet.earthResistance)},
        {"mind", sheetValueJson(sheet.mindResistance)},
        {"body", sheetValueJson(sheet.bodyResistance)},
    };

    Json combat = {{"attack", sheet.combat.attack}, {"melee_damage", sheet.combat.meleeDamageText}};

    if (sheet.combat.shoot)
    {
        combat["ranged_attack"] = *sheet.combat.shoot;
        combat["ranged_damage"] = sheet.combat.rangedDamageText;
    }

    json["combat"] = std::move(combat);

    if (!member.quickSpellName.empty())
    {
        json["quick_spell"] = member.quickSpellName;
    }

    const ClassSkillTable *pClassSkills = party.classSkillTable();
    const std::map<std::string, std::array<uint32_t, 3>> ladders = masteryLadders(party);
    // Skills by display name; the maps keep them sorted.
    std::map<std::string, Json> skills;
    std::map<std::string, std::string> learnable;

    for (const std::string &skill : allCanonicalSkillNames())
    {
        if (!skillAvailable(skill))
        {
            continue;
        }

        const CharacterSkill *pSkill = member.findSkill(skill);
        const bool learned = pSkill != nullptr && pSkill->level > 0;

        if (pClassSkills == nullptr)
        {
            if (learned)
            {
                skills[displaySkillName(skill)] = {
                    {"level", pSkill->level}, {"mastery", masteryDisplayName(pSkill->mastery)}};
            }

            continue;
        }

        const SkillReach reach = skillReach(party, *pClassSkills, member, skill);

        if (learned)
        {
            skills[displaySkillName(skill)] = skillProgressJson(party, member, skill, reach, ladders);
        }
        else if (reach.classMax != SkillMastery::None && !isTaughtOnlySkill(skill))
        {
            learnable[displaySkillName(skill)] = masteryDisplayName(reach.classMax);
        }
    }

    json["skills"] = std::move(skills);

    if (!learnable.empty())
    {
        // Skills the class can learn now, with the highest mastery it allows.
        json["can_learn"] = std::move(learnable);
    }

    if (pClassSkills != nullptr)
    {
        const Json promotions = promotionsJson(party, *pClassSkills, member);

        if (!promotions.empty())
        {
            json["promotions"] = promotions;
        }
    }

    std::map<std::string, std::vector<std::string>> spellsBySchool;
    std::vector<uint32_t> spellIds(member.knownSpellIds.begin(), member.knownSpellIds.end());
    std::sort(spellIds.begin(), spellIds.end());

    for (uint32_t spellId : spellIds)
    {
        const SpellEntry *pSpell = data.spellTable().findById(int(spellId));

        if (pSpell != nullptr && !pSpell->name.empty())
        {
            // The spellbook's school (the table's school column is the damage type).
            const std::optional<std::string> school = resolveMagicSkillName(spellId);
            spellsBySchool[school ? displaySkillName(*school) : "Other"].push_back(pSpell->name);
        }
    }

    if (!spellsBySchool.empty())
    {
        json["spells"] = spellsBySchool;
    }

    Json buffs = Json::array();

    for (size_t buffIndex = 0; buffIndex < CharacterBuffCount; ++buffIndex)
    {
        const CharacterBuffState *pBuff = party.characterBuff(memberIndex, CharacterBuffId(buffIndex));

        if (pBuff != nullptr && pBuff->active())
        {
            buffs.push_back({
                {"name", Engine::localize(GameplayPersonalBuffNames[buffIndex])},
                {"minutes_left", minutesLeftJson(pBuff->remainingSeconds)},
            });
        }
    }

    if (!buffs.empty())
    {
        json["buffs"] = std::move(buffs);
    }

    Json beacons = Json::array();

    for (const std::optional<LloydBeacon> &beacon : member.lloydsBeacons)
    {
        if (beacon && beacon->remainingSeconds > 0.0f)
        {
            Json beaconJson = {{"map", mapDisplayName(session, beacon->mapName)}};

            if (!beacon->locationName.empty())
            {
                beaconJson["place"] = beacon->locationName;
            }

            beaconJson["days_left"] = std::lround(beacon->remainingSeconds / 86400.0f);
            beacons.push_back(std::move(beaconJson));
        }
    }

    if (!beacons.empty())
    {
        json["lloyds_beacons"] = std::move(beacons);
    }

    Json awards = Json::array();
    const CampaignState &campaign = party.campaign();

    for (const VisibleAward &award : buildVisibleAwards(data.awardTable(), member, party, [&campaign](uint32_t noteId)
    {
        return campaign.hasAutonote(noteId);
    }))
    {
        awards.push_back(award.text);
    }

    if (!awards.empty())
    {
        json["awards"] = std::move(awards);
    }

    return json;
}

// What the shops of the party's map pay for an item: the best offer and the house that makes it (every shop that
// buys at all buys anything with a value; they differ in their price multiplier and resale cap).
void addSellOffer(
    Json &json, const GameSession &session, const Party &party, const IGameplayWorldRuntime &worldRuntime,
    const InventoryItem &item)
{
    const MapStatsEntry *pEntry = currentMapEntry(session);
    const ItemTable *pItemTable = party.itemTable();
    const StandardItemEnchantTable *pStandardEnchants = party.standardItemEnchantTable();
    const SpecialItemEnchantTable *pSpecialEnchants = party.specialItemEnchantTable();

    if (pEntry == nullptr || pItemTable == nullptr || pStandardEnchants == nullptr || pSpecialEnchants == nullptr
        || item.objectDescriptionId == 0)
    {
        return;
    }

    const int effectiveReputation =
        effectivePartyReputation(worldRuntime.currentLocationReputation(), worldRuntime.eventRuntimeState());
    int bestPrice = 0;
    const HouseEntry *pBestHouse = nullptr;
    // The cheapest shop here that will identify it (when it is unidentified) or repair it (when it is broken).
    const bool wantsService = !item.identified || item.broken;
    std::optional<int> cheapestService;
    const HouseEntry *pServiceHouse = nullptr;

    for (const auto &[houseId, house] : session.data().houseTable().entries())
    {
        if (house.mapId != uint32_t(pEntry->id))
        {
            continue;
        }

        if (wantsService)
        {
            const std::optional<int> service = HouseServiceRuntime::itemServicePrice(party, *pItemTable,
                *pStandardEnchants, *pSpecialEnchants, house, item, !item.identified, effectiveReputation);

            if (service && (!cheapestService || *service < *cheapestService))
            {
                cheapestService = service;
                pServiceHouse = &house;
            }
        }

        if (!HouseServiceRuntime::canSellItemToHouse(*pItemTable, house, item))
        {
            continue;
        }

        const int price = HouseServiceRuntime::sellPrice(
            party, *pItemTable, *pStandardEnchants, *pSpecialEnchants, house, item, effectiveReputation);

        if (price > bestPrice)
        {
            bestPrice = price;
            pBestHouse = &house;
        }
    }

    if (pBestHouse != nullptr)
    {
        json["sells_for"] = {{"gold", bestPrice}, {"at", Engine::localize(pBestHouse->name)}};
    }

    if (pServiceHouse != nullptr)
    {
        json[!item.identified ? "identify_for" : "repair_for"] =
            {{"gold", *cheapestService}, {"at", Engine::localize(pServiceHouse->name)}};
    }

    // Whether the party can do it itself, for free: the best Identify Item or Repair Item in the party (or a follower
    // who does it) against the item's difficulty; who is selected does not matter.
    if (const ItemDefinition *pDefinition = wantsService ? pItemTable->get(item.objectDescriptionId) : nullptr)
    {
        const bool identify = !item.identified;
        json[identify ? "party_can_identify" : "party_can_repair"] =
            identify ? party.canIdentifyItem(*pDefinition) : party.canRepairItem(*pDefinition);
        json[identify ? "identify_needs_skill" : "repair_needs_skill"] =
            ItemRuntime::identifyRepairDifficulty(*pDefinition);
    }
}

Json inventoryJson(const GameSession &session, const Party &party, const IGameplayWorldRuntime &worldRuntime)
{
    const auto carriedItemJson = [&](const InventoryItem &item)
    {
        Json json = itemJson(party, item);
        addSellOffer(json, session, party, worldRuntime, item);
        return json;
    };
    Json members = Json::array();
    const std::vector<Character> &partyMembers = party.members();

    for (size_t memberIndex = 0; memberIndex < partyMembers.size(); ++memberIndex)
    {
        const Character &member = partyMembers[memberIndex];
        Json equipped = Json::object();

        for (const auto &[slot, slotName] : EquipmentSlotNames)
        {
            if (const std::optional<InventoryItem> item = party.equippedItem(memberIndex, slot))
            {
                if (item->objectDescriptionId != 0)
                {
                    equipped[slotName] = carriedItemJson(*item);
                }
            }
        }

        Json backpack = Json::array();

        for (const InventoryItem &item : member.inventory)
        {
            backpack.push_back(carriedItemJson(item));
        }

        Json memberJson = {
            {"position", memberIndex + 1},
            {"name", member.name},
            {"equipped", std::move(equipped)},
            {"backpack_cells", std::to_string(member.usedInventoryCells()) + "/"
                    + std::to_string(member.inventoryCapacity())},
        };

        if (!backpack.empty())
        {
            memberJson["backpack"] = std::move(backpack);
        }

        members.push_back(std::move(memberJson));
    }

    Json pouches = Json::object();

    for (const auto &[pouch, pouchName] : PouchNames)
    {
        Json items = Json::array();

        for (const InventoryItem &item : party.pouchItems(pouch))
        {
            items.push_back(carriedItemJson(item));
        }

        if (!items.empty())
        {
            pouches[pouchName] = std::move(items);
        }
    }

    return {{"members", std::move(members)}, {"pouches", std::move(pouches)}};
}

// The journal's Current Quests as its page shows them (GameplayPartyOverlayRenderer, buildCurrentQuestTexts and
// journalOwner): a tab per new-game card continent in the cards' order, then Shared; a tab lists the visible quests
// whose quests.txt Owner is its continent's name, Shared those without one. A quest of any other Owner is on no tab.
Json questsJson(const GameSession &session, const Party &party)
{
    const JournalQuestTable &questTable = session.data().journalQuestTable();
    const TrainerDirectory *pDirectory = party.trainerDirectory();
    const MapStatsEntry *pMap = currentMapEntry(session);
    // The tab the journal opens on: the card continent of the party's map.
    std::string hereOwner = "Shared";
    std::vector<std::string> owners;

    if (pDirectory != nullptr)
    {
        for (const TrainerContinent &continent : pDirectory->continents())
        {
            const std::string owner = pDirectory->continentName(continent.id);

            if (!owner.empty() && std::find(owners.begin(), owners.end(), owner) == owners.end())
            {
                owners.push_back(owner);
            }
        }

        const uint32_t hereContinent =
            pMap != nullptr ? pDirectory->cardContinent(pMap->mergedContinentId).value_or(0) : 0;
        const std::string hereName = hereContinent != 0 ? pDirectory->continentName(hereContinent) : std::string();

        if (!hereName.empty())
        {
            hereOwner = hereName;
        }
    }

    owners.push_back("Shared");
    Json tabs = Json::array();

    for (const std::string &owner : owners)
    {
        Json quests = Json::array();

        for (const JournalQuestEntry &entry : questTable.entries())
        {
            const bool onTab = entry.owner == owner || (owner == "Shared" && entry.owner.empty());

            if (onTab && !entry.text.empty() && questTable.isVisible(entry, party))
            {
                quests.push_back({{"qbit", entry.qbitId}, {"text", Engine::localize(entry.text)}});
            }
        }

        if (quests.empty() && owner != hereOwner)
        {
            continue;
        }

        Json tab = {{"tab", owner}};

        if (owner == hereOwner)
        {
            tab["party_is_here"] = true;
        }

        tab["quests"] = std::move(quests);
        tabs.push_back(std::move(tab));
    }

    // The journal's Story pages: the history entries of the party's continent that it has reached, as
    // buildJournalStoryPages lists them.
    const uint32_t historyContinent = pMap != nullptr ? pMap->mergedContinentId : 1u;
    const uint32_t normalizedContinent = normalizedHistoryContinentId(historyContinent);
    const std::unordered_map<uint32_t, int32_t> &historyTimes = party.campaign().historyEventTimes(normalizedContinent);
    Json story = Json::array();

    for (const JournalHistoryEntry &entry : session.data().journalHistoryTable().entriesForContinent(historyContinent))
    {
        const bool reached = historyTimes.contains(entry.id)
            || forwardHistoryEntryTime(normalizedContinent, entry.id).has_value();

        if (reached && !entry.pageTitle.empty())
        {
            story.push_back(Engine::localize(entry.pageTitle));
        }
    }

    Json quests = {{"journal_tabs", std::move(tabs)}};

    if (!story.empty())
    {
        quests["story_chapters"] = std::move(story);
    }

    quests["objectives_done"] = party.objectivesDone();
    Json finished = Json::array();

    for (const WorldCompletionRecord &record : party.campaign().worldCompletions())
    {
        finished.push_back(record.certificateId);
    }

    if (!finished.empty())
    {
        quests["stories_finished"] = std::move(finished);
    }

    const std::unordered_set<uint32_t> &questBits = party.campaign().questBits();
    std::vector<uint32_t> setQBits(questBits.begin(), questBits.end());
    std::sort(setQBits.begin(), setQBits.end());
    quests["set_qbits"] = std::move(setQBits);
    return quests;
}

Json notesJson(const GameSession &session, const Party &party)
{
    const CampaignState &campaign = party.campaign();
    Json autonotes = Json::object();

    for (const JournalAutonoteEntry &entry : session.data().journalAutonoteTable().entries())
    {
        if (!entry.text.empty() && campaign.hasAutonote(entry.id))
        {
            autonotes[autonoteCategoryName(entry.category)].push_back(entry.text);
        }
    }

    Json mapNotes = Json::array();

    for (const JournalMapNote &note : campaign.journalMapNotes())
    {
        Json json = {{"map", note.mapFileName}, {"x", note.x}, {"y", note.y}, {"text", note.text}};

        if (note.personal)
        {
            json["written_by_player"] = true;
        }

        mapNotes.push_back(std::move(json));
    }

    return {{"autonotes", std::move(autonotes)}, {"map_notes", std::move(mapNotes)}};
}

// The centres of the faces and decorations that carry each event on the map (as tools/trainer_places.py finds doors).
struct EventPoint
{
    double x = 0.0;
    double y = 0.0;
    int count = 0;

    void add(double pointX, double pointY, int weight = 1)
    {
        x += pointX * weight;
        y += pointY * weight;
        count += weight;
    }
};

template <typename Vertex>
void addFaceCentre(EventPoint &point, const std::vector<Vertex> &vertices, const std::vector<uint16_t> &indices)
{
    double x = 0.0;
    double y = 0.0;
    int count = 0;

    for (uint16_t index : indices)
    {
        if (index < vertices.size())
        {
            x += vertices[index].x;
            y += vertices[index].y;
            ++count;
        }
    }

    if (count > 0)
    {
        point.add(x / count, y / count);
    }
}

std::map<uint16_t, EventPoint> mapEventPoints(const MapAssetInfo &map)
{
    std::map<uint16_t, EventPoint> points;

    if (map.outdoorMapData)
    {
        for (const OutdoorBModel &bmodel : map.outdoorMapData->bmodels)
        {
            for (const OutdoorBModelFace &face : bmodel.faces)
            {
                if (face.cogTriggeredNumber != 0)
                {
                    addFaceCentre(points[face.cogTriggeredNumber], bmodel.vertices, face.vertexIndices);
                }
            }
        }

        for (const OutdoorEntity &entity : map.outdoorMapData->entities)
        {
            for (uint16_t eventId : {entity.eventIdPrimary, entity.eventIdSecondary})
            {
                if (eventId != 0)
                {
                    points[eventId].add(entity.x, entity.y);
                }
            }
        }
    }

    if (map.indoorMapData)
    {
        for (const IndoorFace &face : map.indoorMapData->faces)
        {
            if (face.cogTriggered != 0)
            {
                addFaceCentre(points[face.cogTriggered], map.indoorMapData->vertices, face.vertexIndices);
            }
        }

        for (const IndoorEntity &entity : map.indoorMapData->entities)
        {
            for (uint16_t eventId : {entity.eventIdPrimary, entity.eventIdSecondary})
            {
                if (eventId != 0)
                {
                    points[eventId].add(entity.x, entity.y);
                }
            }
        }
    }

    return points;
}

std::optional<ScriptedEventProgram::ContextActionMetadata> eventMetadata(const MapAssetInfo &map, uint16_t eventId)
{
    for (const std::optional<ScriptedEventProgram> *pProgram : {&map.localEventProgram, &map.globalEventProgram})
    {
        if (*pProgram)
        {
            if (std::optional<ScriptedEventProgram::ContextActionMetadata> metadata =
                    (*pProgram)->getContextActionMetadata(eventId))
            {
                return metadata;
            }
        }
    }

    return std::nullopt;
}

std::optional<std::string> eventHint(const MapAssetInfo &map, uint16_t eventId)
{
    for (const std::optional<ScriptedEventProgram> *pProgram : {&map.localEventProgram, &map.globalEventProgram})
    {
        if (*pProgram && (*pProgram)->hasEvent(eventId))
        {
            return (*pProgram)->getHint(eventId);
        }
    }

    return std::nullopt;
}

std::string weekdaysText(const std::array<bool, 7> &days)
{
    if (std::all_of(days.begin(), days.end(), [](bool day) { return day; }))
    {
        return "daily";
    }

    std::string text;

    for (size_t day = 0; day < days.size(); ++day)
    {
        if (days[day])
        {
            text += (text.empty() ? "" : ", ") + weekdayName(int(day) + 1);
        }
    }

    return text;
}

// A map's encounter as its spawns make it (encounterPictureBase and the tier letters A to C): the three tiers' names
// and their levels.
std::string encounterText(const MonsterTable &monsters, const MapEncounterInfo &encounter)
{
    const std::string base = encounter.pictureName.empty() ? encounter.monsterName : encounter.pictureName;
    std::string names;
    int minimumLevel = std::numeric_limits<int>::max();
    int maximumLevel = 0;

    for (const char tier : {'A', 'B', 'C'})
    {
        const MonsterTable::MonsterStatsEntry *pStats = monsters.findStatsByPictureName(base + ' ' + tier);

        if (pStats == nullptr)
        {
            continue;
        }

        const std::string name = trimmedCopy(Engine::localize(pStats->name));

        if (names.find(name) == std::string::npos)
        {
            names += (names.empty() ? "" : " / ") + name;
        }

        minimumLevel = std::min(minimumLevel, pStats->level);
        maximumLevel = std::max(maximumLevel, pStats->level);
    }

    if (names.empty())
    {
        return base;
    }

    return names + ", level " + std::to_string(minimumLevel)
        + (maximumLevel != minimumLevel ? "-" + std::to_string(maximumLevel) : std::string());
}

bool isEntranceHouse(const HouseEntry &house)
{
    return house.type == "Dungeon Ent" || house.type == "Castle Entrance";
}

// A house's door on the map as the map tool lists it: name, kind, where, its hours, who lives there besides the
// proprietor, and a stable's or boat's routes.
Json houseJson(
    const GameSession &session,
    const Party &party,
    const IGameplayWorldRuntime &worldRuntime,
    const HouseEntry &house)
{
    Json json = Json::object();

    // Homes are all called House: their type says it.
    if (house.name != house.type)
    {
        json["name"] = Engine::localize(house.name);
    }

    if (!house.type.empty())
    {
        json["type"] = house.type;
    }

    if (house.openHour != house.closeHour)
    {
        json["hours"] = std::to_string(house.openHour) + "-" + std::to_string(house.closeHour);

        if (!isHouseOpenAtGameMinute(house, worldRuntime.gameMinutes()))
        {
            json["closed_now"] = true;
        }
    }

    if (const EventRuntimeState *pEventState = worldRuntime.eventRuntimeState())
    {
        const NpcDialogTable &npcs = session.data().npcDialogTable();
        const std::optional<uint32_t> proprietor = houseProprietorResidentNpcId(house, npcs, *pEventState);
        Json people = Json::array();

        for (uint32_t npcId : collectSelectableResidentNpcIds(house, npcs, *pEventState))
        {
            const NpcEntry *pNpc = npcs.getNpc(npcId);

            if (pNpc == nullptr || npcId == proprietor.value_or(0))
            {
                continue;
            }

            // A script's new name wins, as in the house's list of residents.
            const auto renamed = pEventState->npcNameOverrides.find(npcId);
            Json person = {{"name", trimmedCopy(Engine::localize(
                renamed != pEventState->npcNameOverrides.end() ? renamed->second : pNpc->name))}};
            // What their talk offers, as its topic list names it (a script may still hide or change one).
            const auto topicOverrides = pEventState->npcTopicOverrides.find(npcId);
            Json topics = Json::array();

            for (const NpcDialogTable::ResolvedTopic &topic : npcs.getTopicsForNpc(
                     npcId, topicOverrides != pEventState->npcTopicOverrides.end() ? &topicOverrides->second : nullptr))
            {
                const std::string title = trimmedCopy(Engine::localize(topic.topic));

                if (!title.empty())
                {
                    topics.push_back(title);
                }
            }

            if (!topics.empty())
            {
                person["topics"] = std::move(topics);
            }

            // A resident with a profession; one who joins (their own flag, or the profession's when they have no
            // topics, as the hire offer decides) has the fee.
            if (const MergedNpcProfessionEntry *pProfession =
                    session.data().mergedNpcProfessionTable().get(pNpc->professionId);
                pProfession != nullptr && !pProfession->profession.empty())
            {
                person["profession"] = Engine::localize(pProfession->profession);

                if ((pNpc->joins || (pNpc->topicIds.empty() && pProfession->joins)) && pProfession->weeklyCost > 0)
                {
                    person["hire_fee"] = pProfession->weeklyCost;
                }
            }

            people.push_back(std::move(person));
        }

        if (!people.empty())
        {
            json["people"] = std::move(people);
        }
    }

    if (!house.transportRoutes.empty())
    {
        const TransportSchedule schedule = buildTransportSchedule(house, &party, &worldRuntime);
        Json routes = Json::array();

        for (const TransportScheduleRoute &route : schedule.routes)
        {
            routes.push_back({
                {"to", Engine::localize(route.destinationName)},
                {"days", route.travelDays},
                {"leaves", weekdaysText(route.daysAvailable)},
            });
        }

        json["routes"] = std::move(routes);

        if (schedule.fare > 0)
        {
            json["fare"] = schedule.fare;
        }
    }

    return json;
}

// The map the party is on: what is where on it (from its doors and event faces), where its edges lead and what lives
// there.
Json currentMapJson(
    const GameSession &session,
    const Party &party,
    const IGameplayWorldRuntime &worldRuntime,
    const MapAssetInfo *pMap)
{
    Json json = mapJson(session, worldRuntime);
    json["party"] = {
        {"x", std::lround(worldRuntime.partyX())},
        {"y", std::lround(worldRuntime.partyY())},
        {"facing", compassName(worldRuntime.gameplayCameraYawRadians())},
    };
    const MapStatsEntry *pEntry = currentMapEntry(session);

    if (pEntry != nullptr)
    {
        Json edges = Json::array();

        for (const auto &[edge, edgeName] : EdgeNames)
        {
            const std::optional<MapEdgeTransition> *pTransition = pEntry->edgeTransition(edge);

            if (pTransition != nullptr && pTransition->has_value())
            {
                Json edgeJson = {
                    {"side", edgeName}, {"to", mapDisplayName(session, (*pTransition)->destinationMapFileName)}};

                if ((*pTransition)->travelDays > 0)
                {
                    edgeJson["days"] = (*pTransition)->travelDays;
                }

                edges.push_back(std::move(edgeJson));
            }
        }

        for (const MapEdgeSpan &span : pEntry->edgeSpans)
        {
            if (span.transition)
            {
                const auto edgeName = std::find_if(EdgeNames.begin(), EdgeNames.end(), [&span](const auto &named)
                {
                    return named.first == span.edge;
                });
                edges.push_back({
                    {"side", std::string(edgeName != EdgeNames.end() ? edgeName->second : "edge") + " (part)"},
                    {"to", mapDisplayName(session, span.transition->destinationMapFileName)},
                });
            }
        }

        if (!edges.empty())
        {
            json["edges"] = std::move(edges);
        }

        std::vector<std::string> monsters;

        for (const MapEncounterInfo *pEncounter : {&pEntry->encounter1, &pEntry->encounter2, &pEntry->encounter3})
        {
            if (pEncounter->monsterName.empty() && pEncounter->pictureName.empty())
            {
                continue;
            }

            const std::string text = encounterText(session.data().monsterTable(), *pEncounter);

            if (text != "0" && std::find(monsters.begin(), monsters.end(), text) == monsters.end())
            {
                monsters.push_back(text);
            }
        }

        if (!monsters.empty())
        {
            json["monsters"] = monsters;
        }

        if (pEntry->noTeleport)
        {
            json["no_teleport"] = true;
        }
    }

    if (pMap == nullptr || lowerCopy(pMap->map.fileName) != lowerCopy(session.currentMapFileName()))
    {
        return json;
    }

    const HouseTable &houses = session.data().houseTable();
    // Grouped by what they lead to: a house, a map, or one site.
    std::map<uint32_t, EventPoint> housePoints;
    std::map<std::string, EventPoint> exitPoints;
    std::map<std::string, std::string> exitNames;
    std::vector<std::pair<Json, EventPoint>> sites;

    for (const auto &[eventId, point] : mapEventPoints(*pMap))
    {
        const std::optional<ScriptedEventProgram::ContextActionMetadata> metadata = eventMetadata(*pMap, eventId);

        if (!metadata || metadata->hidden || point.count == 0)
        {
            continue;
        }

        const std::string &kind = metadata->kind;

        if (kind == "enter_house" && metadata->houseId)
        {
            housePoints[*metadata->houseId].add(point.x / point.count, point.y / point.count);
        }
        else if (kind == "enter_dungeon" || kind == "leave_dungeon" || kind == "passage" || kind == "travel"
            || (kind == "teleport" && metadata->targetMap
                && lowerCopy(*metadata->targetMap) != lowerCopy(session.currentMapFileName())))
        {
            const std::string target = metadata->targetMap ? lowerCopy(*metadata->targetMap)
                                                           : metadata->targetName.value_or(std::string());

            if (target.empty())
            {
                continue;
            }

            exitPoints[target].add(point.x / point.count, point.y / point.count);
            exitNames[target] = metadata->targetName ? Engine::localize(*metadata->targetName)
                                                     : mapDisplayName(session, target);
        }
        else if (kind == "fountain" || kind == "well" || kind == "obelisk" || kind == "shrine" || kind == "boost")
        {
            Json site = {{"kind", kind}};
            const std::optional<std::string> hint = eventHint(*pMap, eventId);

            // A hint the game fills in when shown ("Shrine of {name}") says nothing here.
            if (hint && !hint->empty() && lowerCopy(*hint) != kind && hint->find('{') == std::string::npos)
            {
                site["name"] = *hint;
            }

            for (const std::optional<ScriptedEventProgram> *pProgram : {&pMap->localEventProgram,
                     &pMap->globalEventProgram})
            {
                if (*pProgram)
                {
                    const std::optional<ScriptedEventProgram::LearnedEffect> effect =
                        (*pProgram)->learnedEffect(eventId);

                    if (effect)
                    {
                        site["effect"] = effect->effect;

                        if (!party.campaign().hasAutonote(effect->autonoteId))
                        {
                            site["not_in_journal_yet"] = true;
                        }

                        break;
                    }
                }
            }

            EventPoint centre;
            centre.add(point.x / point.count, point.y / point.count);
            sites.emplace_back(std::move(site), centre);
        }
    }

    // Nearest first.
    const auto byDistance = [](std::vector<std::pair<double, Json>> &placed)
    {
        std::stable_sort(placed.begin(), placed.end(), [](const auto &left, const auto &right)
        {
            return left.first < right.first;
        });
        Json list = Json::array();

        for (auto &[distance, placedJson] : placed)
        {
            list.push_back(std::move(placedJson));
        }

        return list;
    };
    const auto place = [&worldRuntime](Json placeJson, const EventPoint &point)
    {
        const double x = point.x / point.count;
        const double y = point.y / point.count;
        addBearing(placeJson, worldRuntime, x, y);
        const double distance = std::hypot(x - double(worldRuntime.partyX()), y - double(worldRuntime.partyY()));
        return std::pair<double, Json>(distance, std::move(placeJson));
    };

    std::vector<std::pair<double, Json>> housesPlaced;
    std::vector<std::pair<double, Json>> entrancesPlaced;
    size_t emptyHomes = 0;

    for (const auto &[houseId, point] : housePoints)
    {
        const HouseEntry *pHouse = houses.get(houseId);

        if (pHouse == nullptr)
        {
            continue;
        }

        if (isEntranceHouse(*pHouse))
        {
            entrancesPlaced.push_back(place({{"to", Engine::localize(pHouse->name)}}, point));
            continue;
        }

        Json house = houseJson(session, party, worldRuntime, *pHouse);

        // A home is worth naming for the people in it.
        if (pHouse->type == "House" && !house.contains("people"))
        {
            ++emptyHomes;
            continue;
        }

        housesPlaced.push_back(place(std::move(house), point));
    }

    for (const auto &[target, point] : exitPoints)
    {
        Json exit = {{"to", exitNames[target]}};

        if (target.find('.') != std::string::npos)
        {
            exit["map"] = target;
        }

        entrancesPlaced.push_back(place(std::move(exit), point));
    }

    std::vector<std::pair<double, Json>> sitesPlaced;

    for (auto &[site, point] : sites)
    {
        sitesPlaced.push_back(place(std::move(site), point));
    }

    if (!housesPlaced.empty())
    {
        json["houses"] = byDistance(housesPlaced);
    }

    if (emptyHomes > 0)
    {
        json["homes_without_anyone_to_talk_to"] = emptyHomes;
    }

    if (!entrancesPlaced.empty())
    {
        json["entrances_and_exits"] = byDistance(entrancesPlaced);
    }

    if (!sitesPlaced.empty())
    {
        json["sites"] = byDistance(sitesPlaced);
    }

    return json;
}

// The party's position for the trainer finder's nearness (MawTrainerHints, mawTrainerHintText).
struct TrainerQuery
{
    std::optional<uint32_t> currentMap;
    std::optional<uint32_t> referenceMap;
    std::optional<uint32_t> currentContinent;
    TrainerNeighbours neighbours;
};

PickedTrainer rankPlace(const TrainerQuery &query, const TrainerEntry &entry)
{
    // One entry at a time: pickTrainers counts a teacher once, which would merge entries without an NPC id.
    std::vector<PickedTrainer> picked = pickTrainers(
        {entry}, query.currentMap, query.currentContinent, 1, query.neighbours, query.referenceMap);
    return picked.empty() ? PickedTrainer{entry} : std::move(picked.front());
}

// pickTrainers' order: rank, then outdoor maps before indoor, continent (unknown last), map name, name.
bool placeBefore(const PickedTrainer &left, const PickedTrainer &right)
{
    const TrainerEntry &a = left.entry;
    const TrainerEntry &b = right.entry;
    const uint64_t continentA = a.continent ? *a.continent : std::numeric_limits<uint64_t>::max();
    const uint64_t continentB = b.continent ? *b.continent : std::numeric_limits<uint64_t>::max();
    return std::tie(left.rank, b.outdoor, continentA, a.mapName, a.name, a.houseId)
        < std::tie(right.rank, a.outdoor, continentB, b.mapName, b.name, b.houseId);
}

void addNearness(Json &json, const PickedTrainer &picked)
{
    if (picked.rank == 0)
    {
        json["near"] = picked.outside ? "outside, on the map the party came from" : "this map";
    }
    else if (picked.rank == 1 && picked.link)
    {
        json["near"] = *picked.link == TrainerLink::Walk ? "next map" : "one coach or boat ride";
    }
}

// Per skill: where each mastery is taught (the trainer finder's rows, with whether the party has found the teacher),
// the nearest shops and guilds on the party's continent that sell it, and each member's progress in it.
Json trainersJson(const GameSession &session, const Party &party, const IGameplayWorldRuntime &worldRuntime)
{
    const TrainerDirectory *pBaseDirectory = party.trainerDirectory();
    const ClassSkillTable *pClassSkills = party.classSkillTable();

    if (pBaseDirectory == nullptr || pClassSkills == nullptr)
    {
        return nullptr;
    }

    const TrainerDirectory &directory = pBaseDirectory->forParty(party);
    const GameDataRepository &data = session.data();
    const SkillRules &rules = party.rules().skills;
    const std::map<std::string, std::array<uint32_t, 3>> ladders = masteryLadders(party);
    const MapStatsEntry *pCurrentMap = currentMapEntry(session);
    const std::string currentFile = lowerCopy(session.currentMapFileName());
    TrainerQuery query;

    if (pCurrentMap != nullptr)
    {
        query.currentMap = uint32_t(pCurrentMap->id);
        // Xeen's Darkside is Xeen's continent, as its teachers' are (TrainerDirectory::cardContinent).
        query.currentContinent =
            directory.cardContinent(pCurrentMap->mergedContinentId).value_or(pCurrentMap->mergedContinentId);
    }

    if (worldRuntime.isIndoorMap() && !party.lastOutdoorMapFileName().empty())
    {
        if (const MapStatsEntry *pOutdoor = data.mapStats().findByFileName(party.lastOutdoorMapFileName()))
        {
            query.referenceMap = uint32_t(pOutdoor->id);
        }
    }

    query.neighbours = directory.links().neighbours(query.currentMap, query.referenceMap, [&party](uint32_t qbit)
    {
        return party.campaign().hasQuestBit(qbit);
    });

    const Character *pActive = party.activeMember();
    // Shops and guilds on the party's continent by the skills they sell (HouseInteraction's learnable skills).
    std::map<std::string, std::vector<PickedTrainer>> shopsBySkill;

    for (const auto &[houseId, house] : data.houseTable().entries())
    {
        if (!house.serviceCanLearnSkills || house.mapId == 0)
        {
            continue;
        }

        std::vector<std::string> offered = house.offeredSkills;
        const std::vector<std::string> extra = rules.extraHouseSkills(house.type);
        offered.insert(offered.end(), extra.begin(), extra.end());
        const std::optional<uint32_t> continent = directory.mapContinent(house.mapId);

        if (offered.empty() || !query.currentContinent || continent != query.currentContinent)
        {
            continue;
        }

        const MapStatsEntry *pHouseMap = data.mapStats().findById(house.mapId);

        if (pHouseMap == nullptr)
        {
            continue;
        }

        TrainerEntry shop;
        shop.houseId = houseId;
        shop.name = house.name;
        shop.mapId = house.mapId;
        shop.mapName = pHouseMap->name;
        shop.continent = continent;
        shop.outdoor = lowerCopy(pHouseMap->fileName).ends_with(".odm");
        const PickedTrainer picked = rankPlace(query, shop);
        std::set<std::string> seen;

        for (const std::string &offeredSkill : offered)
        {
            const std::string skill = canonicalSkillName(offeredSkill);

            if (!skill.empty() && seen.insert(skill).second)
            {
                shopsBySkill[skill].push_back(picked);
            }
        }
    }

    std::set<std::string> skillNames;

    for (const auto &[skill, masteries] : directory.skills())
    {
        skillNames.insert(skill);
    }

    for (const auto &[skill, levels] : ladders)
    {
        skillNames.insert(skill);
    }

    for (const auto &[skill, shops] : shopsBySkill)
    {
        skillNames.insert(skill);
    }

    Json skills = Json::object();

    for (const std::string &skill : skillNames)
    {
        if (!skillAvailable(skill))
        {
            continue;
        }

        Json skillJson = Json::object();
        Json members = Json::array();
        const std::vector<Character> &partyMembers = party.members();

        for (const Character &member : partyMembers)
        {
            const SkillReach reach = skillReach(party, *pClassSkills, member, skill);

            if (reach.pSkill == nullptr && reach.promotedMax == SkillMastery::None)
            {
                continue;
            }

            Json progress = skillProgressJson(party, member, skill, reach, ladders);
            progress.erase("raise_cost");
            Json json = {{"member", member.name}};
            json.update(progress);
            members.push_back(std::move(json));
        }

        skillJson["party"] = std::move(members);

        if (const auto shops = shopsBySkill.find(skill); shops != shopsBySkill.end())
        {
            std::vector<PickedTrainer> ranked = shops->second;
            std::sort(ranked.begin(), ranked.end(), placeBefore);
            Json list = Json::array();

            for (size_t index = 0; index < ranked.size() && index < MaxSkillShops; ++index)
            {
                const TrainerEntry &shop = ranked[index].entry;
                Json json = {{"house", Engine::localize(shop.name)}, {"map", Engine::localize(shop.mapName)}};
                addNearness(json, ranked[index]);
                list.push_back(std::move(json));
            }

            skillJson["shops"] = std::move(list);
        }

        if (const auto ladder = ladders.find(skill); ladder != ladders.end())
        {
            // MAW: these masteries come by themselves at these levels, from no trainer.
            skillJson["masteries_by_level"] = {
                {"Expert", ladder->second[0]}, {"Master", ladder->second[1]}, {"Grandmaster", ladder->second[2]}};
        }

        if (const std::array<std::vector<TrainerEntry>, 3> *pTeachers = directory.find(skill))
        {
            for (size_t slot = 0; slot < pTeachers->size(); ++slot)
            {
                const SkillMastery mastery = SkillMastery(int(SkillMastery::Expert) + int(slot));
                const uint32_t defaultLevel = rules.masteryRequiredLevel(skill, mastery);
                std::vector<PickedTrainer> ranked;

                for (const TrainerEntry &entry : (*pTeachers)[slot])
                {
                    ranked.push_back(rankPlace(query, entry));
                }

                std::sort(ranked.begin(), ranked.end(), placeBefore);
                Json trainers = Json::array();

                for (const PickedTrainer &picked : ranked)
                {
                    const TrainerEntry &entry = picked.entry;
                    Json json = {{"name", trimmedCopy(Engine::localize(entry.name))}};

                    if (!entry.houseName.empty() && entry.rudeId == 0)
                    {
                        json["house"] = Engine::localize(entry.houseName);
                    }

                    json["map"] = Engine::localize(entry.mapName);

                    if (entry.place && entry.place->kind == TrainerPlaceKind::Entrance && !entry.markerMapName.empty())
                    {
                        json["entered_from"] = Engine::localize(entry.markerMapName);
                    }

                    if (entry.continent)
                    {
                        const std::string continent = directory.continentName(*entry.continent);

                        if (!continent.empty())
                        {
                            json["continent"] = continent;
                        }
                    }

                    addNearness(json, picked);

                    if (entry.place && lowerCopy(entry.place->markerMapFileName) == currentFile)
                    {
                        addBearing(json, worldRuntime, entry.place->x, entry.place->y);
                    }

                    // The journal's requirement line (GameplayJournalTrainers requirementText).
                    const int standardPrice = entry.requiredGold != 0
                        ? int(entry.requiredGold)
                        : masteryTeacherStandardCost(entry.skill, entry.mastery);
                    json["price"] = pActive != nullptr
                        ? rules.masteryTeacherCost(*pActive, entry.skill, entry.mastery, standardPrice)
                        : standardPrice;

                    if (entry.requiredSkill > defaultLevel)
                    {
                        json["skill_level"] = entry.requiredSkill;
                    }

                    json["found"] = trainerKnown(entry, party);
                    trainers.push_back(std::move(json));
                }

                skillJson[masteryDisplayName(mastery)] = {{"skill_level", defaultLevel}, {"trainers", trainers}};
            }
        }

        skills[displaySkillName(skill)] = std::move(skillJson);
    }

    Json json = Json::object();

    if (query.currentContinent)
    {
        const std::string continent = directory.continentName(*query.currentContinent);

        if (!continent.empty())
        {
            json["continent"] = continent;
        }

        json["ledger"] = party.hasTeacherLedger(*query.currentContinent);
    }

    json["skills"] = std::move(skills);
    return json;
}
}

// Who sells each guild's membership (NpcDialogTable::GuildMembershipOffer), by guild type.
struct MembershipSeller
{
    std::string name;
    uint32_t mapId = 0;
    std::string mapName;
    uint32_t cost = 0;
};

std::map<uint32_t, std::vector<MembershipSeller>> membershipSellers(
    const GameSession &session,
    const EventRuntimeState *pEventState)
{
    const GameDataRepository &data = session.data();
    const NpcDialogTable &npcs = data.npcDialogTable();
    std::map<uint32_t, std::vector<MembershipSeller>> sellers;

    for (const NpcEntry &npc : npcs.entries())
    {
        const std::unordered_map<uint32_t, uint32_t> *pTopicOverrides = nullptr;
        uint32_t houseId = npc.houseId;

        if (pEventState != nullptr)
        {
            if (const auto overrides = pEventState->npcTopicOverrides.find(npc.id);
                overrides != pEventState->npcTopicOverrides.end())
            {
                pTopicOverrides = &overrides->second;
            }

            if (const auto moved = pEventState->npcHouseOverrides.find(npc.id);
                moved != pEventState->npcHouseOverrides.end())
            {
                houseId = moved->second;
            }
        }

        const HouseEntry *pHouse = data.houseTable().get(houseId);

        // An NPC in no house of a map is not one the party can visit.
        if (pHouse == nullptr || pHouse->mapId == 0)
        {
            continue;
        }

        for (const NpcDialogTable::ResolvedTopic &topic : npcs.getTopicsForNpc(npc.id, pTopicOverrides))
        {
            if (topic.specialKind != NpcTopicEntry::SpecialKind::GuildMembershipOffer)
            {
                continue;
            }

            const std::optional<NpcDialogTable::GuildMembershipOffer> offer =
                npcs.getGuildMembershipOfferForTopic(topic.id);

            if (!offer)
            {
                continue;
            }

            const MapStatsEntry *pMap = data.mapStats().findById(pHouse->mapId);
            sellers[offer->guildType].push_back({
                trimmedCopy(Engine::localize(npc.name)),
                pHouse->mapId,
                pMap != nullptr ? Engine::localize(pMap->name) : std::string(),
                offer->cost,
            });
        }
    }

    return sellers;
}

// A shop's stock as the party last saw it, with the prices it would pay now. Nothing is generated: a shop the party
// has not been in since its stock last changed has none to show.
Json stockJson(
    const Party &party,
    const HouseEntry &house,
    const std::vector<InventoryItem> &stock,
    int effectiveReputation)
{
    Json items = Json::array();
    const ItemTable *pItemTable = party.itemTable();
    const StandardItemEnchantTable *pStandardEnchants = party.standardItemEnchantTable();
    const SpecialItemEnchantTable *pSpecialEnchants = party.specialItemEnchantTable();

    if (pItemTable == nullptr || pStandardEnchants == nullptr || pSpecialEnchants == nullptr)
    {
        return items;
    }

    for (const InventoryItem &item : stock)
    {
        if (item.objectDescriptionId == 0)
        {
            continue;
        }

        Json json = itemJson(party, item);
        json.erase("value");
        json["price"] = HouseServiceRuntime::buyPrice(
            party, *pItemTable, *pStandardEnchants, *pSpecialEnchants, house, item, effectiveReputation);
        items.push_back(std::move(json));
    }

    return items;
}

// The stock a shop will show when the party next enters it: restocks are rolled from the playthrough's seed, the house
// and the restock's number (HouseServiceRuntime createStockRng), so a copy of the party rolls the same shelves. Kept
// per house and restock, as rolling copies the party. Null when the house stocks nothing.
const CampaignState::HouseStockState *upcomingStock(const Party &party, const HouseEntry &house, float gameMinutes)
{
    struct Upcoming
    {
        uint32_t seed = 0;
        uint32_t sequence = 0;
        CampaignState::HouseStockState stock;
    };

    static std::map<uint32_t, Upcoming> upcomingByHouse;
    const ItemTable *pItemTable = party.itemTable();
    const StandardItemEnchantTable *pStandardEnchants = party.standardItemEnchantTable();
    const SpecialItemEnchantTable *pSpecialEnchants = party.specialItemEnchantTable();

    if (pItemTable == nullptr || pStandardEnchants == nullptr || pSpecialEnchants == nullptr)
    {
        return nullptr;
    }

    const CampaignState::HouseStockState *pCurrent = party.campaign().houseStockState(house.id);
    const uint32_t sequence = pCurrent != nullptr ? pCurrent->refreshSequence : 0;
    const uint32_t seed = party.campaign().houseStockSeed();
    const auto found = upcomingByHouse.find(house.id);

    if (found == upcomingByHouse.end() || found->second.seed != seed || found->second.sequence != sequence)
    {
        Party preview = party;
        HouseServiceRuntime::ensureStock(preview, *pItemTable, *pStandardEnchants, *pSpecialEnchants, house,
            gameMinutes, HouseStockMode::ShopStandard);
        const CampaignState::HouseStockState *pRolled = preview.campaign().houseStockState(house.id);
        upcomingByHouse[house.id] = {seed, sequence, pRolled != nullptr ? *pRolled : CampaignState::HouseStockState{}};
    }

    const CampaignState::HouseStockState &stock = upcomingByHouse[house.id].stock;
    return stock.standardStock.empty() && stock.specialStock.empty() && stock.spellbookStock.empty() ? nullptr : &stock;
}

// The houses of the party's map that sell or teach something, with what each charges the party now: the skills taught
// and their price, a training hall's levels and gold by member, a tavern's room and food, whether a guild wants
// membership and who sells it, and the stock as last seen.
Json shopsJson(const GameSession &session, const Party &party, const IGameplayWorldRuntime &worldRuntime)
{
    const MapStatsEntry *pEntry = currentMapEntry(session);

    if (pEntry == nullptr)
    {
        return Json::array();
    }

    const GameDataRepository &data = session.data();
    const int effectiveReputation =
        effectivePartyReputation(worldRuntime.currentLocationReputation(), worldRuntime.eventRuntimeState());
    const std::map<uint32_t, std::vector<MembershipSeller>> sellers =
        membershipSellers(session, worldRuntime.eventRuntimeState());
    const std::vector<Character> &members = party.members();
    std::vector<const HouseEntry *> houses;

    for (const auto &[houseId, house] : data.houseTable().entries())
    {
        if (house.mapId == uint32_t(pEntry->id) && !isEntranceHouse(house))
        {
            houses.push_back(&house);
        }
    }

    std::sort(houses.begin(), houses.end(), [](const HouseEntry *pLeft, const HouseEntry *pRight)
    {
        return std::tie(pLeft->name, pLeft->id) < std::tie(pRight->name, pRight->id);
    });
    Json shops = Json::array();

    for (const HouseEntry *pHouse : houses)
    {
        const HouseEntry &house = *pHouse;
        const HouseServiceReport report = buildHouseServiceReport(house, party, &worldRuntime);
        Json json = {{"name", Engine::localize(house.name)}, {"type", house.type}};
        bool sells = false;

        if (!report.skills.empty())
        {
            std::vector<std::string> skills;

            for (const std::string &skill : report.skills)
            {
                skills.push_back(displaySkillName(skill));
            }

            json["teaches"] = skills;
            json["skill_price"] = report.skillPrice;
            sells = true;
        }

        if (report.roomPrice > 0 || report.foodPrice > 0)
        {
            json["room_price"] = report.roomPrice;
            json["food_price"] = report.foodPrice;
            json["food_fills_to_days"] = report.foodDays;
            sells = true;
        }

        if (report.trainingHall)
        {
            Json training = Json::array();

            for (const HouseServiceReport::Training &plan : report.training)
            {
                if (plan.memberIndex >= members.size())
                {
                    continue;
                }

                Json line = {{"member", members[plan.memberIndex].name}};

                if (plan.levels > 0)
                {
                    line["to_level"] = plan.targetLevel;
                    line["price"] = plan.price;
                }
                else if (report.trainingCap > 0 && members[plan.memberIndex].level >= uint32_t(report.trainingCap))
                {
                    line["note"] = "past what this hall trains";
                }
                else
                {
                    line["note"] = "not enough experience";
                }

                training.push_back(std::move(line));
            }

            json["training"] = std::move(training);

            if (report.trainingCap > 0)
            {
                json["trains_to_level"] = report.trainingCap;
            }

            sells = true;
        }

        if (report.membershipGuildType)
        {
            json["members_only"] = true;
            json["party_is_member"] = report.member;

            if (!report.member)
            {
                Json from = Json::array();

                if (const auto found = sellers.find(*report.membershipGuildType); found != sellers.end())
                {
                    // Those on this map; when there is none, the first few anywhere.
                    const bool anyHere = std::any_of(found->second.begin(), found->second.end(),
                        [&house](const MembershipSeller &seller) { return seller.mapId == house.mapId; });

                    for (const MembershipSeller &seller : found->second)
                    {
                        if ((anyHere && seller.mapId != house.mapId) || from.size() >= 4)
                        {
                            continue;
                        }

                        from.push_back({{"name", seller.name}, {"map", seller.mapName}, {"price", seller.cost}});
                    }
                }

                if (!from.empty())
                {
                    json["membership_from"] = std::move(from);
                }
            }
        }

        const CampaignState::HouseStockState *pStock = party.campaign().houseStockState(house.id);
        // Past its refresh time the shop restocks when next entered: what was seen is gone.
        bool upcoming = false;
        const bool seen = pStock != nullptr && worldRuntime.gameMinutes() < pStock->nextRefreshGameMinutes
            && !(pStock->standardStock.empty() && pStock->specialStock.empty() && pStock->spellbookStock.empty());

        if (!seen && HouseServiceRuntime::supportsGeneratedStock(house))
        {
            pStock = upcomingStock(party, house, worldRuntime.gameMinutes());
            upcoming = pStock != nullptr;
        }

        if (pStock != nullptr)
        {
            {
                std::vector<InventoryItem> shelves = pStock->standardStock;
                shelves.insert(shelves.end(), pStock->specialStock.begin(), pStock->specialStock.end());
                Json stock = stockJson(party, house, shelves, effectiveReputation);
                Json spellbooks = stockJson(party, house, pStock->spellbookStock, effectiveReputation);

                if (!stock.empty())
                {
                    json["stock"] = std::move(stock);
                    sells = true;
                }

                if (!spellbooks.empty())
                {
                    json["spellbooks"] = std::move(spellbooks);
                    sells = true;
                }

                // Rolled ahead: what the shelves will hold when the party next walks in.
                if (upcoming && (json.contains("stock") || json.contains("spellbooks")))
                {
                    json["stock_not_seen_yet"] = true;
                }
            }
        }

        if (!sells)
        {
            continue;
        }

        if (house.openHour != house.closeHour)
        {
            json["hours"] = std::to_string(house.openHour) + "-" + std::to_string(house.closeHour);

            if (!isHouseOpenAtGameMinute(house, worldRuntime.gameMinutes()))
            {
                json["closed_now"] = true;
            }
        }

        shops.push_back(std::move(json));
    }

    return shops;
}

// Every spell of the magic schools by school, in spellbook order: the mastery its school must have for it, its
// spell point cost at that mastery, and the members who know it.
Json spellsJson(const GameSession &session, const Party &party)
{
    Json schools = Json::object();

    for (const SpellEntry &spell : session.data().spellTable().entries())
    {
        if (spell.id <= 0 || spell.name.empty())
        {
            continue;
        }

        const std::optional<std::string> school = resolveMagicSkillName(uint32_t(spell.id));

        if (!school)
        {
            continue;
        }

        const std::array<int, 4> manaCosts = {
            spell.normalManaCost, spell.expertManaCost, spell.masterManaCost, spell.grandmasterManaCost};
        const size_t masteryIndex =
            size_t(std::clamp(int(spell.requiredMastery), int(SkillMastery::Normal), int(SkillMastery::Grandmaster)))
            - 1;
        Json json = {
            {"name", spell.name},
            {"needs", masteryDisplayName(SkillMastery(masteryIndex + 1))},
            {"spell_points", manaCosts[masteryIndex]},
        };
        std::vector<std::string> knownBy;

        for (const Character &member : party.members())
        {
            if (member.knownSpellIds.contains(uint32_t(spell.id)))
            {
                knownBy.push_back(member.name);
            }
        }

        if (!knownBy.empty())
        {
            json["known_by"] = knownBy;
        }

        schools[displaySkillName(*school)].push_back(std::move(json));
    }

    return schools;
}

// The loaded map's own script, read once per script (analyseMcpEventScript).
const std::map<uint32_t, McpScriptEventFacts> &mapScriptEvents(const MapAssetInfo &map)
{
    static uint64_t cachedId = 0;
    static std::map<uint32_t, McpScriptEventFacts> cached;
    const std::optional<ScriptedEventProgram> &program = map.localEventProgram;

    if (!program || !program->luaSourceText())
    {
        static const std::map<uint32_t, McpScriptEventFacts> none;
        return none;
    }

    if (program->cacheId() != cachedId || cached.empty())
    {
        cachedId = program->cacheId();
        cached = analyseMcpEventScript(*program->luaSourceText(), "RegisterEvent");
    }

    return cached;
}

// Whether the map tools may place things on this map: its assets are the loaded map's.
bool isLoadedMap(const GameSession &session, const MapAssetInfo *pMap)
{
    return pMap != nullptr && lowerCopy(pMap->map.fileName) == lowerCopy(session.currentMapFileName());
}

// What is alive on the map, by kind, the nearest kind first.
Json mapMonstersJson(const GameSession &session, const IGameplayWorldRuntime &worldRuntime)
{
    struct Group
    {
        size_t count = 0;
        size_t hostile = 0;
        size_t alerted = 0;
        double nearest = std::numeric_limits<double>::max();
        double nearestX = 0.0;
        double nearestY = 0.0;
        int lowestHp = std::numeric_limits<int>::max();
        int highestHp = 0;
    };

    struct Hostile
    {
        double x = 0.0;
        double y = 0.0;
        int16_t monsterId = 0;
        int camp = -1;
    };

    const MonsterTable &monsters = session.data().monsterTable();
    std::map<int16_t, Group> groups;
    std::vector<Hostile> hostiles;

    for (size_t actorIndex = 0; actorIndex < worldRuntime.mapActorCount(); ++actorIndex)
    {
        GameplayRuntimeActorState actor;

        if (!worldRuntime.actorRuntimeState(actorIndex, actor) || actor.isDead || actor.currentHp <= 0)
        {
            continue;
        }

        if (actor.hostileToParty)
        {
            hostiles.push_back({actor.preciseX, actor.preciseY, actor.monsterId});
        }

        Group &group = groups[actor.monsterId];
        ++group.count;
        group.hostile += actor.hostileToParty ? 1 : 0;
        group.alerted += actor.hostileToParty && actor.hasDetectedParty ? 1 : 0;
        group.lowestHp = std::min(group.lowestHp, actor.currentHp);
        group.highestHp = std::max(group.highestHp, actor.currentHp);
        const double distance = std::hypot(double(actor.preciseX) - double(worldRuntime.partyX()),
            double(actor.preciseY) - double(worldRuntime.partyY()));

        if (distance < group.nearest)
        {
            group.nearest = distance;
            group.nearestX = actor.preciseX;
            group.nearestY = actor.preciseY;
        }
    }

    std::vector<std::pair<double, Json>> placed;

    for (const auto &[monsterId, group] : groups)
    {
        const MonsterTable::MonsterStatsEntry *pStats = monsters.findStatsById(monsterId);
        Json json = pStats != nullptr ? mcpMonsterJson(monsters, *pStats, &session.data().itemTable())
                                      : Json{{"name", "monster " + std::to_string(monsterId)}};
        json["alive"] = group.count;

        if (group.hostile > 0)
        {
            json["hostile"] = group.hostile;
        }

        if (group.alerted > 0)
        {
            json["have_seen_the_party"] = group.alerted;
        }

        if (pStats != nullptr && group.lowestHp < pStats->hitPoints)
        {
            json["hp_now"] = std::to_string(group.lowestHp) + "-" + std::to_string(group.highestHp);
        }

        Json nearest = Json::object();
        addBearing(nearest, worldRuntime, group.nearestX, group.nearestY);
        json["nearest"] = std::move(nearest);
        placed.emplace_back(group.nearest, std::move(json));
    }

    std::stable_sort(placed.begin(), placed.end(), [](const auto &left, const auto &right)
    {
        return left.first < right.first;
    });
    Json list = Json::array();

    for (auto &[distance, json] : placed)
    {
        list.push_back(std::move(json));
    }

    // Camps: the hostile monsters that stand together (each within CampLinkDistance of another of the camp), so a
    // sweep of the map can be planned camp by camp.
    constexpr double CampLinkDistance = 2048.0;
    int campCount = 0;

    for (size_t first = 0; first < hostiles.size(); ++first)
    {
        if (hostiles[first].camp >= 0)
        {
            continue;
        }

        std::vector<size_t> open = {first};
        hostiles[first].camp = campCount;

        while (!open.empty())
        {
            const size_t current = open.back();
            open.pop_back();

            for (size_t other = 0; other < hostiles.size(); ++other)
            {
                if (hostiles[other].camp < 0
                    && std::hypot(hostiles[other].x - hostiles[current].x, hostiles[other].y - hostiles[current].y)
                        <= CampLinkDistance)
                {
                    hostiles[other].camp = campCount;
                    open.push_back(other);
                }
            }
        }

        ++campCount;
    }

    struct Camp
    {
        double x = 0.0;
        double y = 0.0;
        double nearest = std::numeric_limits<double>::max();
        size_t count = 0;
        int experience = 0;
        int highestLevel = 0;
        std::map<std::string, size_t> kinds;
    };

    std::vector<Camp> camps(size_t(campCount), Camp{});
    int hostileExperience = 0;

    for (const Hostile &hostile : hostiles)
    {
        Camp &camp = camps[size_t(hostile.camp)];
        const MonsterTable::MonsterStatsEntry *pStats = monsters.findStatsById(hostile.monsterId);
        camp.x += hostile.x;
        camp.y += hostile.y;
        ++camp.count;
        camp.nearest = std::min(camp.nearest, std::hypot(hostile.x - double(worldRuntime.partyX()),
            hostile.y - double(worldRuntime.partyY())));

        if (pStats != nullptr)
        {
            camp.experience += pStats->experience;
            camp.highestLevel = std::max(camp.highestLevel, pStats->level);
            hostileExperience += pStats->experience;
            ++camp.kinds[pStats->name];
        }
    }

    std::stable_sort(camps.begin(), camps.end(), [](const Camp &left, const Camp &right)
    {
        return left.nearest < right.nearest;
    });
    Json campList = Json::array();

    for (const Camp &camp : camps)
    {
        Json campJson = {
            {"count", camp.count},
            {"monsters", camp.kinds},
            {"highest_level", camp.highestLevel},
            {"experience", camp.experience},
            {"nearest_dist", std::lround(camp.nearest)},
        };
        addBearing(campJson, worldRuntime, camp.x / double(camp.count), camp.y / double(camp.count));
        campList.push_back(std::move(campJson));
    }

    Json json = {
        {"kinds", std::move(list)},
        {"hostile_camps", std::move(campList)},
        {"hostile_alive", hostiles.size()},
        // Party::grantSharedExperience: a kill's experience is divided among the members who can receive it.
        {"hostile_experience", hostileExperience},
        {"experience_is", "per kill, divided equally among the members able to receive it (Learning adds to a share)"},
    };

    if (const MapStatsEntry *pEntry = currentMapEntry(session))
    {
        if (pEntry->respawnIntervalDays > 0)
        {
            json["map_respawns_after_days"] = pEntry->respawnIntervalDays;
        }
    }

    return json;
}

Json lootItemJson(const Party &party, const GameplayChestItemState &item)
{
    if (item.isGold)
    {
        return {{"gold", item.goldAmount}};
    }

    Json json = itemJson(party, item.item);

    if (item.quantity > 1)
    {
        json["quantity"] = item.quantity;
    }

    return json;
}

// The map's chests with their contents, and the items lying about.
Json mapLootJson(
    const GameSession &session, const Party &party, const IGameplayWorldRuntime &worldRuntime, const MapAssetInfo *pMap)
{
    Json json = Json::object();
    const MapStatsEntry *pEntry = currentMapEntry(session);

    if (pEntry != nullptr)
    {
        // ChestRuntime: a trap is disarmed, with no roll, when the best Disarm Traps value is at least twice the
        // map's difficulty; one that goes off does 5 + Nd20 of fire, air, water or body to every member near it, and
        // each member avoids it when a roll below the best Perception + 20 comes out above 20.
        const int needed = pEntry->disarmDifficulty * 2;
        const int best = party.bestPartyWideUtilitySkillValue("DisarmTraps");
        const int perception = party.bestPartyWideUtilitySkillValue("Perception");
        const int dice = std::max(0, pEntry->trapDamageD20DiceCount);
        Json traps = {
            {"difficulty", pEntry->disarmDifficulty},
            {"disarm_value_needed", needed},
            {"party_best_disarm_value", best},
            {"party_disarms_them", best >= needed},
        };

        if (const Character *pDisarmer = party.bestPartyWideUtilitySkillMember("DisarmTraps"))
        {
            traps["best_disarmer"] = pDisarmer->name;
        }

        if (best >= needed)
        {
            traps["note"] = needed == 0 ? "This map's traps have no difficulty: every trapped chest opens safely."
                                        : "Disarming is certain, not rolled: every trapped chest opens safely.";
        }
        else
        {
            traps["damage"] = "5 + " + std::to_string(dice) + "d20";
            traps["damage_range"] = std::to_string(5 + dice) + "-" + std::to_string(5 + dice * 20);
            traps["damage_type"] = "fire, air, water or body, one picked per chest; resistance reduces it";
            traps["hits"] = "every member who can be hurt, when the party stands by the chest";
            traps["each_member_avoids_percent"] = std::max(0, perception - 1) * 100 / (perception + 20);
            traps["disarm_value"] = "skill plus item bonus, times 1 Normal, 2 Expert, 3 Master; Grandmaster never fails";
        }

        json["traps"] = std::move(traps);
    }

    // Where each chest is: the faces and objects whose event opens it.
    std::map<uint32_t, EventPoint> chestPoints;
    std::map<uint32_t, std::string> chestNames;

    if (isLoadedMap(session, pMap))
    {
        const std::map<uint16_t, EventPoint> points = mapEventPoints(*pMap);

        for (const auto &[eventId, facts] : mapScriptEvents(*pMap))
        {
            const auto point = points.find(uint16_t(eventId));

            for (uint32_t chestId : facts.opensChests)
            {
                if (point != points.end() && point->second.count > 0)
                {
                    chestPoints[chestId].add(point->second.x / point->second.count,
                        point->second.y / point->second.count);
                }

                if (!facts.title.empty())
                {
                    chestNames[chestId] = facts.title;
                }
            }
        }
    }

    std::vector<std::pair<double, Json>> chestsPlaced;

    for (const GameplayChestViewState &view : worldRuntime.peekChestViews())
    {
        const bool opened = (view.flags & uint16_t(EvtChestFlag::Opened)) != 0;

        if (view.items.empty() && view.hiddenItems.empty() && !chestPoints.contains(view.chestId))
        {
            continue;
        }

        Json chest = {{"chest", view.chestId}};

        if (const auto name = chestNames.find(view.chestId); name != chestNames.end())
        {
            chest["name"] = name->second;
        }

        if ((view.flags & uint16_t(EvtChestFlag::Trapped)) != 0)
        {
            chest["trapped"] = true;
        }

        if (opened)
        {
            chest["opened"] = true;
        }

        Json items = Json::array();
        uint32_t gold = 0;

        for (const GameplayChestItemState &item : view.items)
        {
            if (item.isGold)
            {
                gold += item.goldAmount;
                continue;
            }

            items.push_back(lootItemJson(party, item));
        }

        if (gold > 0)
        {
            chest["gold"] = gold;
        }

        for (const GameplayChestItemState &item : view.hiddenItems)
        {
            Json hidden = lootItemJson(party, item);
            hidden["hidden"] = true;
            items.push_back(std::move(hidden));
        }

        chest["items"] = std::move(items);
        double distance = std::numeric_limits<double>::max();

        if (const auto point = chestPoints.find(view.chestId); point != chestPoints.end() && point->second.count > 0)
        {
            const double x = point->second.x / point->second.count;
            const double y = point->second.y / point->second.count;
            addBearing(chest, worldRuntime, x, y);
            distance = std::hypot(x - double(worldRuntime.partyX()), y - double(worldRuntime.partyY()));
        }

        chestsPlaced.emplace_back(distance, std::move(chest));
    }

    std::stable_sort(chestsPlaced.begin(), chestsPlaced.end(), [](const auto &left, const auto &right)
    {
        return left.first < right.first;
    });
    Json chests = Json::array();

    for (auto &[distance, chest] : chestsPlaced)
    {
        chests.push_back(std::move(chest));
    }

    json["chests"] = std::move(chests);
    std::vector<GameplayWorldItemPresentationState> worldItems;
    worldRuntime.collectWorldItemPresentationStates(worldItems);
    std::vector<std::pair<double, Json>> itemsPlaced;

    for (const GameplayWorldItemPresentationState &worldItem : worldItems)
    {
        const std::optional<size_t> index = worldRuntime.worldItemIndexOfKey(worldItem.key);
        GameplayWorldItemInspectState inspect;
        Json item = Json::object();

        if (index && worldRuntime.worldItemInspectState(*index, inspect))
        {
            if (inspect.droppedByPlayer)
            {
                continue;
            }

            item = inspect.isGold ? Json{{"gold", inspect.goldAmount}} : itemJson(party, inspect.item);
        }
        else if (const ItemDefinition *pItem = party.itemTable() != nullptr ? party.itemTable()->get(worldItem.itemId)
                                                                           : nullptr)
        {
            item["name"] = Engine::localize(pItem->name);
        }
        else
        {
            continue;
        }

        addBearing(item, worldRuntime, worldItem.x, worldItem.y);
        itemsPlaced.emplace_back(std::hypot(double(worldItem.x) - double(worldRuntime.partyX()),
            double(worldItem.y) - double(worldRuntime.partyY())), std::move(item));
    }

    std::stable_sort(itemsPlaced.begin(), itemsPlaced.end(), [](const auto &left, const auto &right)
    {
        return left.first < right.first;
    });
    Json ground = Json::array();

    for (auto &[distance, item] : itemsPlaced)
    {
        ground.push_back(std::move(item));
    }

    json["on_the_ground"] = std::move(ground);

    // The dead that still hold something: where each lies and what its satchel is worth (gold plus items).
    std::vector<std::pair<double, Json>> corpsesFound;

    for (size_t actorIndex : worldRuntime.lootableCorpseActorIndices())
    {
        GameplayRuntimeActorState actor;
        const std::optional<uint32_t> value = worldRuntime.corpseLootValue(actorIndex);

        if (!value || *value == 0 || !worldRuntime.actorRuntimeState(actorIndex, actor))
        {
            continue;
        }

        Json corpse = Json::object();
        const MonsterTable::MonsterStatsEntry *pStats = session.data().monsterTable().findStatsById(actor.monsterId);

        if (pStats != nullptr)
        {
            corpse["name"] = Engine::localize(pStats->name);
        }

        corpse["value"] = *value;
        addBearing(corpse, worldRuntime, actor.preciseX, actor.preciseY);
        corpsesFound.emplace_back(std::hypot(double(actor.preciseX) - double(worldRuntime.partyX()),
            double(actor.preciseY) - double(worldRuntime.partyY())), std::move(corpse));
    }

    std::stable_sort(corpsesFound.begin(), corpsesFound.end(), [](const auto &left, const auto &right)
    {
        return left.first < right.first;
    });
    Json corpses = Json::array();

    for (auto &[distance, corpse] : corpsesFound)
    {
        corpses.push_back(std::move(corpse));
    }

    json["corpses"] = std::move(corpses);
    return json;
}

// The map's scripted things besides its houses' doors: what each is called, where it is, what it says and its script.
const char *interactiveDecorationKind(InteractiveDecorationFamily family)
{
    switch (family)
    {
        case InteractiveDecorationFamily::Barrel:
            return "barrel";

        case InteractiveDecorationFamily::Cauldron:
            return "cauldron";

        case InteractiveDecorationFamily::TrashHeap:
        case InteractiveDecorationFamily::MightAndMagicSixTrashHeap:
            return "trash_heap";

        case InteractiveDecorationFamily::CampFire:
            return "campfire";

        case InteractiveDecorationFamily::Cask:
            return "cask";

        case InteractiveDecorationFamily::FlourSack:
            return "flour_sack";

        case InteractiveDecorationFamily::LargeBag:
            return "large_bag";

        case InteractiveDecorationFamily::Bucket:
            return "bucket";

        case InteractiveDecorationFamily::Crystal:
            return "crystal";

        case InteractiveDecorationFamily::GoldBag:
            return "gold_bag";

        case InteractiveDecorationFamily::None:
            break;
    }

    return "decoration";
}

// The map's barrels, cauldrons, campfires and the like: decorations with no event of their own, whose state (what a
// barrel holds) picks one of the ruleset's shared events. They are numbered as the world numbers them.
template<typename Entity>
void addInteractiveDecorations(
    std::vector<std::pair<double, Json>> &placed,
    const std::vector<Entity> &entities,
    const DecorationTable &table,
    const GameSession &session,
    const IGameplayWorldRuntime &worldRuntime,
    const MapAssetInfo &map)
{
    const EventRuntimeState *pEventState = worldRuntime.eventRuntimeState();

    if (pEventState == nullptr)
    {
        return;
    }

    size_t decorVarIndex = 0;

    for (const Entity &entity : entities)
    {
        if (entity.scriptEventId() != 0)
        {
            continue;
        }

        const DecorationEntry *pDecoration = table.resolveMapDecoration(entity.decorationListId, entity.name).pEntry;

        if (pDecoration == nullptr)
        {
            continue;
        }

        const std::optional<InteractiveDecorationBindingSpec> spec =
            resolveInteractiveDecorationBindingSpec(*pDecoration, entity.name);

        if (!spec || decorVarIndex >= pEventState->decorVars.size())
        {
            continue;
        }

        const uint8_t state = pEventState->decorVars[decorVarIndex++];
        const std::optional<uint16_t> eventId = interactiveDecorationEventId(
            state, spec->baseEventId, spec->eventCount, spec->hideWhenCleared, spec->fixedEvent);

        if (!eventId)
        {
            // Used up and gone (an eaten campfire), or a family without events.
            continue;
        }

        Json json = {{"event", *eventId}, {"kind", interactiveDecorationKind(spec->family)}, {"state", state}};

        if (const std::optional<NpcDialogTable::ResolvedTopic> topic =
                session.data().npcDialogTable().getTopicById(*eventId); topic && !topic->topic.empty())
        {
            json["name"] = topic->topic;
        }

        if (map.globalEventProgram)
        {
            if (const std::optional<ScriptedEventProgram::LearnedEffect> effect =
                    map.globalEventProgram->learnedEffect(*eventId))
            {
                json["effect"] = effect->effect;
            }
        }

        const double x = double(entity.x);
        const double y = double(entity.y);
        addBearing(json, worldRuntime, x, y);
        placed.emplace_back(
            std::hypot(x - double(worldRuntime.partyX()), y - double(worldRuntime.partyY())), std::move(json));
    }
}

Json mapEventsJson(const GameSession &session, const IGameplayWorldRuntime &worldRuntime, const MapAssetInfo *pMap)
{
    constexpr size_t MaxScriptLength = 1200;

    if (!isLoadedMap(session, pMap))
    {
        return Json::array();
    }

    const std::map<uint16_t, EventPoint> points = mapEventPoints(*pMap);
    std::vector<std::pair<double, Json>> placed;

    for (const auto &[eventId, facts] : mapScriptEvents(*pMap))
    {
        const std::optional<ScriptedEventProgram::ContextActionMetadata> metadata =
            eventMetadata(*pMap, uint16_t(eventId));

        if (metadata && metadata->kind == "enter_house")
        {
            continue;
        }

        Json json = {{"event", eventId}};

        if (!facts.title.empty())
        {
            json["name"] = facts.title;
        }

        if (metadata && !metadata->kind.empty())
        {
            json["kind"] = metadata->kind;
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

        json["script"] = script.size() > MaxScriptLength ? script.substr(0, MaxScriptLength) + "..." : script;
        double distance = std::numeric_limits<double>::max();

        if (const auto point = points.find(uint16_t(eventId)); point != points.end() && point->second.count > 0)
        {
            const double x = point->second.x / point->second.count;
            const double y = point->second.y / point->second.count;
            addBearing(json, worldRuntime, x, y);
            distance = std::hypot(x - double(worldRuntime.partyX()), y - double(worldRuntime.partyY()));
        }
        else
        {
            // Run by the map itself (on entering, on a timer) or by another event.
            json["no_place"] = true;
        }

        placed.emplace_back(distance, std::move(json));
    }

    if (pMap->outdoorMapData && pMap->outdoorDecorationBillboardSet)
    {
        addInteractiveDecorations(placed, pMap->outdoorMapData->entities,
            pMap->outdoorDecorationBillboardSet->decorationTable, session, worldRuntime, *pMap);
    }

    if (pMap->indoorMapData && pMap->indoorDecorationBillboardSet)
    {
        addInteractiveDecorations(placed, pMap->indoorMapData->entities,
            pMap->indoorDecorationBillboardSet->decorationTable, session, worldRuntime, *pMap);
    }

    std::stable_sort(placed.begin(), placed.end(), [](const auto &left, const auto &right)
    {
        return left.first < right.first;
    });
    Json list = Json::array();

    for (auto &[distance, json] : placed)
    {
        list.push_back(std::move(json));
    }

    return list;
}

// The frame a client draws the party's map in: the painted map's world bounds, or the walls of an indoor map.
Json mapLayoutJson(const GameSession &session, const IGameplayWorldRuntime &worldRuntime, const MapAssetInfo *pMap)
{
    Json layout = {
        {"map", session.currentMapFileName()},
        {"indoor", worldRuntime.isIndoorMap()},
    };
    GameplayMinimapState minimap = {};

    if (worldRuntime.tryGetGameplayMinimapState(minimap) && !minimap.vectorBackground && !minimap.textureName.empty())
    {
        // get_map_picture gives the image these bounds lie over. u runs with x and v with y unless flipped.
        layout["picture"] = {
            {"min_x", std::lround(minimap.worldMinX)},
            {"max_x", std::lround(minimap.worldMaxX)},
            {"min_y", std::lround(minimap.worldMinY)},
            {"max_y", std::lround(minimap.worldMaxY)},
            {"flip_x", minimap.flipU},
            {"flip_y", minimap.flipV},
        };
    }

    if (!isLoadedMap(session, pMap) || !pMap->indoorMapData)
    {
        return layout;
    }

    // The automap's lines, all of them: seen says which the party has mapped.
    const IndoorMapData &indoor = *pMap->indoorMapData;
    const MapDeltaData *pDelta = worldRuntime.mapDeltaData();
    Json lines = Json::array();

    for (size_t outlineIndex = 0; outlineIndex < indoor.outlines.size(); ++outlineIndex)
    {
        const IndoorOutline &outline = indoor.outlines[outlineIndex];

        if (outline.vertex1Id >= indoor.vertices.size() || outline.vertex2Id >= indoor.vertices.size())
        {
            continue;
        }

        const size_t byteIndex = outlineIndex / 8;
        const bool seen = pDelta != nullptr && byteIndex < pDelta->visibleOutlines.size()
            && (pDelta->visibleOutlines[byteIndex] & (1u << (7u - outlineIndex % 8))) != 0;
        const IndoorVertex &first = indoor.vertices[outline.vertex1Id];
        const IndoorVertex &second = indoor.vertices[outline.vertex2Id];
        lines.push_back(Json::array({first.x, first.y, second.x, second.y, outline.z, seen ? 1 : 0}));
    }

    layout["lines_are"] = "x1, y1, x2, y2, z, seen by the party (1 or 0)";
    layout["lines"] = std::move(lines);
    return layout;
}

// Where the party and everything alive on the map stand now.
Json mapActorsJson(const GameSession &session, const IGameplayWorldRuntime &worldRuntime)
{
    const MonsterTable &monsters = session.data().monsterTable();
    const float turns = worldRuntime.gameplayCameraYawRadians() / (Pi * 2.0f);
    const EventRuntimeState *pEventState = worldRuntime.eventRuntimeState();
    Json actors = Json::array();

    for (size_t actorIndex = 0; actorIndex < worldRuntime.mapActorCount(); ++actorIndex)
    {
        GameplayRuntimeActorState actor;

        if (!worldRuntime.actorRuntimeState(actorIndex, actor) || actor.isDead || actor.currentHp <= 0
            || actor.isInvisible)
        {
            continue;
        }

        const MonsterTable::MonsterStatsEntry *pStats = monsters.findStatsById(actor.monsterId);
        Json json = {
            {"x", std::lround(actor.preciseX)},
            {"y", std::lround(actor.preciseY)},
            {"z", std::lround(actor.preciseZ)},
            {"name", pStats != nullptr ? pStats->name : "monster " + std::to_string(actor.monsterId)},
            {"hp", actor.currentHp},
        };

        if (pStats != nullptr)
        {
            json["level"] = pStats->level;
        }

        if (!actor.hostileToParty && actor.npcId <= 0 && session.streetNpcs() && pEventState != nullptr)
        {
            // A street NPC: the person the party would meet on talking to this actor, and what hiring them costs.
            GameplayActorInspectState inspect = {};
            worldRuntime.actorInspectState(actorIndex, 0, inspect);
            const GameDataRepository &data = session.data();
            const std::optional<GenericActorDialogResolution> person = resolveGenericActorDialog(
                session.currentMapFileName(), inspect.displayName, actor.group, *pEventState, data.npcDialogTable(),
                &data.mergedMonsterPortraitTable(), currentMapEntry(session), &data.mergedNewsAreaTopicTable(),
                &data.mergedNewsContinentTopicTable(), &data.mergedNpcNameTable(), &data.mergedNpcProfessionTable(),
                &data.mergedBolsterMapTable(), &data.mergedBolsterMonsterTable(),
                actor.monsterId > 0 ? uint32_t(actor.monsterId) : 0, actorIndex);

            if (person && person->generatedNpc && !person->generatedName.empty())
            {
                json["person"] = person->generatedName;
                const MergedNpcProfessionEntry *pProfession =
                    data.mergedNpcProfessionTable().get(person->generatedProfessionId);

                if (pProfession != nullptr && !pProfession->profession.empty())
                {
                    json["profession"] = Engine::localize(pProfession->profession);

                    if (pProfession->weeklyCost > 0)
                    {
                        json["hire_fee"] = pProfession->weeklyCost;
                    }
                }
            }
        }

        if (actor.hostileToParty)
        {
            json["hostile"] = true;

            if (actor.hasDetectedParty)
            {
                json["has_seen_the_party"] = true;
            }

            // How near the party may come before it notices: its relation's range until it has, the world's after.
            GameplayActorTargetPolicyState policy = {};
            policy.monsterId = actor.monsterId;
            policy.hostileToParty = true;
            policy.actorId = actor.actorId;
            json["notice_range"] = std::lround(session.gameplayActorService().partyNoticeRange(
                policy, actor.hasDetectedParty, pEventState != nullptr ? &pEventState->monsterRelationOverrides : nullptr));
        }

        actors.push_back(std::move(json));
    }

    return {
        {"map", session.currentMapFileName()},
        {"party",
            {
                {"x", std::lround(worldRuntime.partyX())},
                {"y", std::lround(worldRuntime.partyY())},
                {"z", std::lround(worldRuntime.partyFootZ())},
                // Degrees counted counter-clockwise from east (+x), as the map's axes run.
                {"heading", std::lround((turns - std::floor(turns)) * 360.0f)},
            }},
        {"actors", std::move(actors)},
    };
}

nlohmann::json buildMcpGameState(
    const GameSession &session,
    const IGameplayWorldRuntime *pWorldRuntime,
    const MapAssetInfo *pMap,
    const std::string &worldId,
    const std::set<std::string> &wantedKeys)
{
    WadeField &wade = wadeField();
    wade.pMapData = pWorldRuntime != nullptr && pMap != nullptr && pMap->outdoorMapData
        ? &*pMap->outdoorMapData : nullptr;
    wade.built = false;

    if (pWorldRuntime == nullptr)
    {
        return {{"game_loaded", false}};
    }

    wade.partyX = double(pWorldRuntime->partyX());
    wade.partyY = double(pWorldRuntime->partyY());

    // The map's live party: the session's copy is brought up to date only at saves and map changes.
    const Party *pParty = pWorldRuntime->party();

    if (pParty == nullptr && session.partyState().has_value())
    {
        pParty = &*session.partyState();
    }

    if (pParty == nullptr)
    {
        return {{"game_loaded", false}};
    }

    const Party &party = *pParty;
    Json sheets = Json::array();
    const std::vector<Character> &members = party.members();

    for (size_t memberIndex = 0; memberIndex < members.size(); ++memberIndex)
    {
        sheets.push_back(memberSheetJson(session, party, members[memberIndex], memberIndex));
    }

    Json state = {
        {"game_loaded", true},
        {"overview", overviewJson(session, party, *pWorldRuntime, worldId)},
        {"party", std::move(sheets)},
        {"inventory", inventoryJson(session, party, *pWorldRuntime)},
        {"quests", questsJson(session, party)},
        {"notes", notesJson(session, party)},
        {"map", currentMapJson(session, party, *pWorldRuntime, pMap)},
        {"shops", shopsJson(session, party, *pWorldRuntime)},
        {"map_monsters", mapMonstersJson(session, *pWorldRuntime)},
        {"map_events", mapEventsJson(session, *pWorldRuntime, pMap)},
        {"spells", spellsJson(session, party)},
    };

    // Rolling every chest's contents takes some twenty milliseconds on a town map: only for a call that asked.
    if (wantedKeys.contains("map_loot"))
    {
        state["map_loot"] = mapLootJson(session, party, *pWorldRuntime, pMap);
    }

    // An indoor map's walls are thousands of lines, and the actors' places interest only a client drawing the map.
    if (wantedKeys.contains("map_layout"))
    {
        state["map_layout"] = mapLayoutJson(session, *pWorldRuntime, pMap);
    }

    if (wantedKeys.contains("map_actors"))
    {
        state["map_actors"] = mapActorsJson(session, *pWorldRuntime);
    }

    Json trainers = trainersJson(session, party, *pWorldRuntime);

    if (!trainers.is_null())
    {
        state["trainers"] = std::move(trainers);
    }

    return state;
}

void publishMcpGameState(
    McpServer &server,
    const GameSession &session,
    const IGameplayWorldRuntime *pWorldRuntime,
    const MapAssetInfo *pMap,
    const std::string &worldId)
{
    server.publishState(buildMcpGameState(session, pWorldRuntime, pMap, worldId, server.takeWantedStateKeys()));
}

void publishMcpConsoleCommands(McpServer &server, const DebugConsole &console)
{
    Json commands = Json::array();

    for (const DebugConsole::CommandDefinition *pCommand : console.commandDefinitions())
    {
        Json command = {
            {"name", pCommand->name},
            {"usage", pCommand->usage},
            {"description", pCommand->description},
            {"read_only", pCommand->readOnly},
        };

        if (!pCommand->readOnly && pCommand->readOnlyWith)
        {
            command["read_only_with_some_arguments"] = true;
        }

        commands.push_back(std::move(command));
    }

    server.setConsoleCommands(std::move(commands));
}
}
