#pragma once

#include <nlohmann/json_fwd.hpp>

#include <set>
#include <string>

namespace OpenYAMM::Game
{
class DebugConsole;
class GameSession;
class IGameplayWorldRuntime;
class McpServer;
struct MapAssetInfo;

// The running game as the MCP tools report it (McpProtocol.h), one key per tool:
//
//   game_loaded  false at the main menu and while a map loads; then nothing else is present
//   overview     world, ruleset, map, position, date, gold, food, reputation, party spells, followers, a line a
//                member
//   party        the members' character sheets with their class and skill progress, buffs and Lloyd's Beacons
//   inventory    members (equipped, backpack) and the shared pouches
//   quests       the journal's Current Quests by its tabs, the story chapters reached, the objectives and stories done,
//                every set QBit
//   notes        autonotes by category and the map notes
//   map          the map the party is on: its houses, entrances, exits, edges, coach and boat routes, sites, monsters
//   shops        the houses of the map that sell or teach, with their prices for this party, a guild's membership
//                and who sells it, and stock the party has seen
//   map_monsters what is alive on the map by kind, with each kind's numbers
//   map_loot     the map's chests with their contents and the items on the ground; costly to make, so present only
//                when wantedKeys names it (McpServer::takeWantedStateKeys: a tool call asked for it)
//   map_events   the map's scripted things with where they are and their scripts
//   spells       every magic school's spells: the mastery each needs, its cost and who knows it
//   trainers     per skill: where each mastery is taught, the shops that sell it, and how far each member is
//
// Names are the ones the game shows (in the game's language). Main thread only: it reads the map's live party. pMap is
// the loaded map's assets (the doors' places for `map`); null leaves the places out.
nlohmann::json buildMcpGameState(
    const GameSession &session,
    const IGameplayWorldRuntime *pWorldRuntime,
    const MapAssetInfo *pMap,
    const std::string &worldId,
    const std::set<std::string> &wantedKeys = {});

// Builds the state and hands it to the server (McpServer::publishState), for callers that do not include the JSON
// library.
void publishMcpGameState(
    McpServer &server,
    const GameSession &session,
    const IGameplayWorldRuntime *pWorldRuntime,
    const MapAssetInfo *pMap,
    const std::string &worldId);

// Hands the console's commands to the server (McpServer::setConsoleCommands) for list_console_commands.
void publishMcpConsoleCommands(McpServer &server, const DebugConsole &console);
}
