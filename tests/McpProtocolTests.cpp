#include "game/mcp/McpProtocol.h"

#include <doctest/doctest.h>

#include <nlohmann/json.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace OpenYAMM::Game;

namespace
{
using Json = nlohmann::json;

std::string request(int id, const std::string &method, const Json &params = Json::object())
{
    return Json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump();
}

std::string toolCall(int id, const std::string &name, const Json &arguments = Json::object())
{
    return request(id, "tools/call", {{"name", name}, {"arguments", arguments}});
}

Json respond(const std::string &body, const McpGameHandlers &handlers)
{
    const std::optional<std::string> response = handleMcpMessage(body, handlers);
    REQUIRE(response.has_value());
    return Json::parse(*response);
}

// The trainers of two skills on two continents, as McpGameState trainersJson builds them.
Json trainersState()
{
    const Json sword = {
        {"party", Json::array({{{"member", "Zoltan"}, {"level", 4}, {"mastery", "Normal"}}})},
        {"shops", Json::array({{{"house", "The Knife Shoppe"}, {"map", "New Sorpigal"}, {"near", "this map"}}})},
        {"Expert",
            {{"skill_level", 4},
                {"trainers",
                    Json::array({
                        {{"name", "Ann"}, {"continent", "Enroth"}, {"price", 2000}, {"found", true}},
                        {{"name", "Bob"}, {"continent", "Enroth"}, {"price", 2000}, {"found", false}},
                        {{"name", "Cid"}, {"continent", "Antagarich"}, {"price", 2500}, {"found", true}},
                    })}}},
        {"Master",
            {{"skill_level", 7},
                {"trainers", Json::array({{{"name", "Dee"}, {"continent", "Enroth"}, {"found", false}}})}}},
    };

    return {
        {"continent", "Enroth"},
        {"ledger", false},
        {"skills", {{"Sword", sword}, {"Fire Magic", Json::object()}, {"Air Magic", Json::object()}}},
    };
}

// A loaded game with two members, as McpGameState builds it.
std::shared_ptr<const Json> loadedState()
{
    return std::make_shared<const Json>(Json{
        {"game_loaded", true},
        {"overview", {{"gold", 1234}, {"map", {{"file", "oute3.odm"}}}}},
        {"party", Json::array({{{"position", 1}, {"name", "Zoltan"}}, {{"position", 2}, {"name", "Serena"}}})},
        {"inventory",
            {{"members", Json::array({{{"position", 1}, {"name", "Zoltan"}}, {{"position", 2}, {"name", "Serena"}}})},
                {"pouches", {{"quest", Json::array()}}}}},
        {"quests",
            {{"journal_tabs",
                    Json::array({{{"tab", "Enroth"},
                        {"party_is_here", true},
                        {"quests", Json::array({{{"qbit", 1107}, {"text", "Find the Combination."}}})}}})},
                {"objectives_done", 0},
                {"set_qbits", Json::array({7, 90})}}},
        {"notes", {{"autonotes", Json::object()}, {"map_notes", Json::array()}}},
        {"map", {{"name", "New Sorpigal"}, {"houses", Json::array({{{"name", "Temple"}, {"dir", "north"}}})}}},
        {"shops",
            Json::array({
                {{"name", "Initiate Guild of Spirit"}, {"type", "Spirit Guild"}, {"skill_price", 920}},
                {{"name", "The Knife Shoppe"}, {"type", "Weapon Shop"}, {"skill_price", 500}},
            })},
        {"spells",
            {{"Air Magic",
                    Json::array({{{"name", "Wizard Eye"}, {"needs", "Normal"}}, {{"name", "Fly"}, {"needs", "Master"}}})},
                {"Water Magic", Json::array({{{"name", "Town Portal"}, {"needs", "Master"}}})}}},
        {"map_events",
            Json::array({
                {{"event", 109}, {"name", "Well"}, {"script", "AddValue(Gold, 100)"}},
                {{"event", 101}, {"name", "Door"}, {"script", "RemoveItem(2109) -- Key to Goblinwatch"}},
            })},
        {"trainers", trainersState()},
    });
}

// The lookup data, as McpReference builds it.
std::shared_ptr<const Json> referenceData()
{
    Json monsters = Json::array();

    for (int index = 0; index < 20; ++index)
    {
        monsters.push_back({{"name", "Goblin " + std::to_string(index)}, {"level", index}});
    }

    monsters.push_back({{"name", "Medusa"}, {"blows_inflict", "stone"}});
    return std::make_shared<const Json>(Json{
        {"world", "mm6"},
        {"monsters", std::move(monsters)},
        {"items",
            Json::array({
                {{"name", "Longsword"}, {"damage", "3d3"}, {"worlds", Json::array({"mm6"})}},
                {{"name", "Longsword"}, {"damage", "3d4"}, {"worlds", Json::array({"mm7"})}},
                {{"name", "Horseshoe"}},
            })},
        {"npcs", Json::array({{{"name", "Janice"}, {"at", Json::array({"Town Hall, New Sorpigal"})}, {"world", "mm6"}}})},
        {"quests",
            Json::array({{{"qbit", 1107},
                {"text", "Find the Combination."},
                {"given_by", Json::array({{{"topic", "Goblinwatch"}}})},
                {"ended_by", Json::array({{{"gives", {{"gold", 2000}}}}})}}})},
        {"maps",
            Json::array({
                {{"name", "New Sorpigal"}, {"file", "oute3.odm"}, {"world", "mm6"}, {"kind", "outdoor"},
                    {"treasure_level", 1}},
                {{"name", "Harmondale"}, {"file", "out02.odm"}, {"world", "mm7"}, {"kind", "outdoor"}},
            })},
        {"potions", Json::array({{{"potion", "Cure Wounds"}, {"mix", Json::array({"Red + Red"})}}})},
        {"enchantments", Json::array({{{"name", "of Might"}, {"type", "standard"}}})},
        {"hirelings", Json::array({{{"profession", "Gate Master"}, {"hire_fee", 2000}}})},
        {"spell_texts", {{"fly", {{"description", "Lets the party fly."}}}}},
        {"map_scripts",
            Json::array({{{"map", "Goblinwatch"}, {"file", "6d01.blv"}, {"event", 12}, {"name", "Chest"},
                {"script", "AddValue(InventoryItem(2163), 2163) -- Goblinwatch Code"}}})},
    });
}

McpGameHandlers freshStateHandlers(std::shared_ptr<const Json> pState = loadedState())
{
    McpGameHandlers handlers;
    handlers.state = [pState]()
    {
        McpStateView view;
        view.pState = pState;
        view.fresh = true;
        return view;
    };
    return handlers;
}

McpGameHandlers referenceHandlers()
{
    McpGameHandlers handlers = freshStateHandlers();
    const std::shared_ptr<const Json> pReference = referenceData();
    handlers.reference = [pReference]()
    {
        return pReference;
    };
    return handlers;
}

std::string resultText(const Json &response)
{
    return response["result"]["content"][0]["text"].get<std::string>();
}

const Json *findTool(const Json &tools, const std::string &name)
{
    for (const Json &tool : tools)
    {
        if (tool["name"] == name)
        {
            return &tool;
        }
    }

    return nullptr;
}
}

TEST_CASE("Mcp initialize answers the client's protocol version or offers its own")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json known = respond(request(1, "initialize", {{"protocolVersion", "2025-03-26"}}), handlers);
    CHECK(known["id"] == 1);
    CHECK(known["result"]["protocolVersion"] == "2025-03-26");
    CHECK(known["result"]["serverInfo"]["name"] == "openyamm");
    CHECK(known["result"]["capabilities"].contains("tools"));

    const Json unknown = respond(request(2, "initialize", {{"protocolVersion", "1999-01-01"}}), handlers);
    CHECK(unknown["result"]["protocolVersion"] == "2025-06-18");
}

TEST_CASE("Mcp tools/list names every tool with a schema and truthful annotations")
{
    McpGameHandlers handlers = freshStateHandlers();
    const Json response = respond(request(3, "tools/list"), handlers);
    const Json &tools = response["result"]["tools"];
    CHECK(tools.size() == 31);

    for (const char *pName : {"get_overview", "get_party", "get_inventory", "get_quests", "get_notes", "get_map",
             "get_shops", "get_spells", "find_trainers", "take_screenshot", "list_console_commands", "run_console_command",
             "get_map_monsters", "get_map_loot", "get_map_events", "lookup_monster", "lookup_item", "find_npc",
             "lookup_quest", "get_world_maps", "search_map_scripts", "lookup_potion", "lookup_enchantment", "lookup_hireling",
             "lookup_mechanics", "list_saves", "save_game", "load_game", "get_map_layout", "get_map_actors",
             "get_map_picture"})
    {
        const Json *pTool = findTool(tools, pName);
        REQUIRE_MESSAGE(pTool != nullptr, pName);
        CHECK((*pTool)["inputSchema"]["type"] == "object");
        CHECK(!(*pTool)["description"].get<std::string>().empty());
    }

    CHECK((*findTool(tools, "get_overview"))["annotations"]["readOnlyHint"] == true);
    CHECK((*findTool(tools, "take_screenshot"))["annotations"]["readOnlyHint"] == true);
    CHECK((*findTool(tools, "list_console_commands"))["annotations"]["readOnlyHint"] == true);
    // With control off the console tool runs only read-only commands.
    CHECK((*findTool(tools, "run_console_command"))["annotations"]["readOnlyHint"] == true);

    handlers.controlAllowed = true;
    const Json controlled = respond(request(4, "tools/list"), handlers);
    const Json *pConsole = findTool(controlled["result"]["tools"], "run_console_command");
    REQUIRE(pConsole != nullptr);
    CHECK((*pConsole)["annotations"]["readOnlyHint"] == false);
    CHECK((*pConsole)["annotations"]["destructiveHint"] == true);
    CHECK((*findTool(controlled["result"]["tools"], "get_party"))["annotations"]["readOnlyHint"] == true);
}

TEST_CASE("Mcp notifications and responses get no answer")
{
    const McpGameHandlers handlers = freshStateHandlers();
    CHECK_FALSE(handleMcpMessage(R"({"jsonrpc":"2.0","method":"notifications/initialized"})", handlers).has_value());
    CHECK_FALSE(handleMcpMessage(R"({"jsonrpc":"2.0","id":5,"result":{}})", handlers).has_value());
    CHECK_FALSE(handleMcpMessage(R"([{"jsonrpc":"2.0","method":"notifications/cancelled"}])", handlers).has_value());
}

TEST_CASE("Mcp reports unknown methods, unknown tools and bad JSON")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json method = respond(request(6, "resources/list"), handlers);
    CHECK(method["error"]["code"] == -32601);
    CHECK(method["id"] == 6);

    const Json tool = respond(toolCall(7, "get_weather"), handlers);
    CHECK(tool["error"]["code"] == -32602);

    const Json parse = respond("{not json", handlers);
    CHECK(parse["error"]["code"] == -32700);
    CHECK(parse["id"].is_null());

    const Json emptyBatch = respond("[]", handlers);
    CHECK(emptyBatch["error"]["code"] == -32600);

    CHECK(respond(R"({"jsonrpc":"2.0","id":8,"method":5})", handlers)["error"]["code"] == -32600);
    CHECK(respond("42", handlers)["error"]["code"] == -32600);
}

TEST_CASE("Mcp answers a batch with one response per request")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const std::string body = "[" + request(1, "ping") + R"(,{"jsonrpc":"2.0","method":"notifications/initialized"},)"
        + toolCall(2, "get_overview") + "]";
    const Json responses = respond(body, handlers);
    REQUIRE(responses.is_array());
    REQUIRE(responses.size() == 2);
    CHECK(responses[0]["id"] == 1);
    CHECK(responses[1]["id"] == 2);
    CHECK(responses[1]["result"]["isError"] == false);
    CHECK(Json::parse(resultText(responses[1]))["gold"] == 1234);
}

TEST_CASE("Mcp member argument filters the party and the inventory")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json party = Json::parse(resultText(respond(toolCall(1, "get_party", {{"member", "ser"}}), handlers)));
    REQUIRE(party.size() == 1);
    CHECK(party[0]["name"] == "Serena");

    const Json byPosition = Json::parse(resultText(respond(toolCall(2, "get_party", {{"member", "1"}}), handlers)));
    REQUIRE(byPosition.size() == 1);
    CHECK(byPosition[0]["name"] == "Zoltan");

    const Json inventory =
        Json::parse(resultText(respond(toolCall(3, "get_inventory", {{"member", "2"}}), handlers)));
    CHECK(inventory["members"].size() == 1);
    CHECK_FALSE(inventory.contains("pouches"));

    const Json nobody = respond(toolCall(4, "get_party", {{"member", "Nobody"}}), handlers);
    CHECK(nobody["result"]["isError"] == true);
}

TEST_CASE("Mcp member argument takes a position as a number and never falls back to everyone")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json second = Json::parse(resultText(respond(toolCall(1, "get_inventory", {{"member", 2}}), handlers)));
    REQUIRE(second["members"].size() == 1);
    CHECK(second["members"][0]["name"] == "Serena");
    CHECK_FALSE(second.contains("pouches"));

    const Json first = Json::parse(resultText(respond(toolCall(2, "get_party", {{"member", 1}}), handlers)));
    REQUIRE(first.size() == 1);
    CHECK(first[0]["name"] == "Zoltan");

    // Positions count from 1: there is no member 0, and none past the party.
    CHECK(respond(toolCall(3, "get_inventory", {{"member", 0}}), handlers)["result"]["isError"] == true);
    CHECK(respond(toolCall(4, "get_party", {{"member", 3}}), handlers)["result"]["isError"] == true);
    CHECK(respond(toolCall(5, "get_party", {{"member", -1}}), handlers)["result"]["isError"] == true);
    CHECK(respond(toolCall(6, "get_party", {{"member", true}}), handlers)["result"]["isError"] == true);
    CHECK(respond(toolCall(7, "get_inventory", {{"member", 1.5}}), handlers)["result"]["isError"] == true);
}

TEST_CASE("Mcp get_shops lists the map's houses and narrows them by name or type")
{
    const McpGameHandlers handlers = freshStateHandlers();
    CHECK(Json::parse(resultText(respond(toolCall(1, "get_shops"), handlers))).size() == 2);

    const Json byName = Json::parse(resultText(respond(toolCall(2, "get_shops", {{"house", "KNIFE"}}), handlers)));
    REQUIRE(byName.size() == 1);
    CHECK(byName[0]["skill_price"] == 500);

    const Json byType = Json::parse(resultText(respond(toolCall(3, "get_shops", {{"house", "guild"}}), handlers)));
    REQUIRE(byType.size() == 1);
    CHECK(byType[0]["name"] == "Initiate Guild of Spirit");

    CHECK(respond(toolCall(4, "get_shops", {{"house", "bakery"}}), handlers)["result"]["isError"] == true);
}

TEST_CASE("Mcp get_spells narrows by school and by spell")
{
    const McpGameHandlers handlers = freshStateHandlers();
    CHECK(Json::parse(resultText(respond(toolCall(1, "get_spells"), handlers))).size() == 2);

    const Json air = Json::parse(resultText(respond(toolCall(2, "get_spells", {{"school", "air"}}), handlers)));
    REQUIRE(air.size() == 1);
    CHECK(air["Air Magic"].size() == 2);

    const Json portal =
        Json::parse(resultText(respond(toolCall(3, "get_spells", {{"spell", "portal"}}), handlers)));
    REQUIRE(portal.size() == 1);
    CHECK(portal["Water Magic"][0]["needs"] == "Master");

    const Json both = Json::parse(
        resultText(respond(toolCall(4, "get_spells", {{"school", "air"}, {"spell", "fl"}}), handlers)));
    REQUIRE(both["Air Magic"].size() == 1);
    CHECK(both["Air Magic"][0]["name"] == "Fly");

    CHECK(respond(toolCall(5, "get_spells", {{"spell", "Armageddon"}}), handlers)["result"]["isError"] == true);
    CHECK(respond(toolCall(6, "get_spells", {{"school", "air"}, {"spell", "portal"}}), handlers)["result"]["isError"]
        == true);
}

TEST_CASE("Mcp get_quests lists set QBits only when asked")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json plain = Json::parse(resultText(respond(toolCall(1, "get_quests"), handlers)));
    CHECK(plain.contains("journal_tabs"));
    CHECK_FALSE(plain.contains("set_qbits"));

    const Json withQBits =
        Json::parse(resultText(respond(toolCall(2, "get_quests", {{"include_qbits", true}}), handlers)));
    CHECK(withQBits["set_qbits"] == Json::array({7, 90}));
}

TEST_CASE("Mcp state tools say when no game is loaded or none was published")
{
    const McpGameHandlers menu = freshStateHandlers(std::make_shared<const Json>(Json{{"game_loaded", false}}));
    const Json atMenu = respond(toolCall(1, "get_overview"), menu);
    CHECK(atMenu["result"]["isError"] == false);
    CHECK(resultText(atMenu).find("No game is loaded") != std::string::npos);

    McpGameHandlers starting;
    starting.state = []()
    {
        return McpStateView{};
    };
    const Json notYet = respond(toolCall(2, "get_overview"), starting);
    CHECK(notYet["result"]["isError"] == true);
}

TEST_CASE("Mcp a state the game did not make for the call carries an accurate note")
{
    McpGameHandlers handlers;
    const std::shared_ptr<const Json> pState = loadedState();
    double stateAge = 0.4;
    handlers.state = [pState, &stateAge]()
    {
        McpStateView view;
        view.pState = pState;
        view.fresh = false;
        view.secondsSinceLastFrame = 42.4;
        view.stateSecondsBeforeLastFrame = stateAge;
        return view;
    };

    const std::string paused = resultText(respond(toolCall(1, "get_overview"), handlers));
    CHECK(paused.rfind("Note: the game's window is not drawing frames", 0) == 0);
    CHECK(paused.find("state as of its last frame (to within a second), 42 s ago") != std::string::npos);
    CHECK(paused.find("did not answer in time") == std::string::npos);
    // The state itself follows the note.
    CHECK(Json::parse(paused.substr(paused.find('\n') + 1))["gold"] == 1234);

    stateAge = 600.0;
    const std::string older = resultText(respond(toolCall(2, "get_overview"), handlers));
    CHECK(older.find("from 600 s before its last frame (42 s ago) and may be out of date") != std::string::npos);

    const std::string fresh = resultText(respond(toolCall(3, "get_overview"), freshStateHandlers()));
    CHECK(fresh.rfind("Note:", 0) == std::string::npos);
}

TEST_CASE("Mcp save tools run the save commands and refuse a name that would not be one word")
{
    McpGameHandlers handlers;
    std::vector<std::string> lines;
    handlers.runConsoleCommand = [&lines](const std::string &line)
    {
        lines.push_back(line);
        return McpCommandResult{McpCommandStatus::Done, "ok " + line, {}};
    };

    CHECK(resultText(respond(toolCall(1, "list_saves"), handlers)) == "ok saves");
    CHECK(resultText(respond(toolCall(2, "save_game", {{"name", "before-forge_2"}}), handlers))
        == "ok savegame before-forge_2");
    CHECK(resultText(respond(toolCall(3, "load_game", {{"name", "save1"}}), handlers)) == "ok loadgame save1");
    CHECK(lines.size() == 3);

    for (const char *pName : {"", "a b", "save1; gold add 100", "..", "saves/x"})
    {
        const Json refused = respond(toolCall(4, "load_game", {{"name", pName}}), handlers);
        CHECK_MESSAGE(refused["result"]["isError"] == true, pName);
    }

    CHECK(lines.size() == 3);
}

TEST_CASE("Mcp run_console_command passes the line and reports refusals with how to allow control")
{
    McpGameHandlers handlers;
    std::string ranLine;
    handlers.runConsoleCommand = [&ranLine](const std::string &line)
    {
        ranLine = line;

        if (line == "loc")
        {
            return McpCommandResult{McpCommandStatus::Done, "oute3.odm 100 200 0", {}};
        }

        if (line == "nosuch")
        {
            return McpCommandResult{McpCommandStatus::Failed, "error: Unknown command: nosuch", {}};
        }

        return McpCommandResult{McpCommandStatus::NeedsControl, line, {}};
    };

    const Json loc = respond(toolCall(1, "run_console_command", {{"command", "loc"}}), handlers);
    CHECK(ranLine == "loc");
    CHECK(loc["result"]["isError"] == false);
    CHECK(resultText(loc) == "oute3.odm 100 200 0");

    const Json unknown = respond(toolCall(2, "run_console_command", {{"command", "nosuch"}}), handlers);
    CHECK(unknown["result"]["isError"] == true);
    CHECK(resultText(unknown).find("Unknown command") != std::string::npos);

    const Json refused = respond(toolCall(3, "run_console_command", {{"command", "gold add 100"}}), handlers);
    CHECK(refused["result"]["isError"] == true);
    const std::string refusal = resultText(refused);
    CHECK(refusal.find("\"gold add 100\"") != std::string::npos);
    CHECK(refusal.find("allow_control") != std::string::npos);
    CHECK(refusal.find("OPENYAMM_MCP_CONTROL=1") != std::string::npos);

    ranLine.clear();
    const Json empty = respond(toolCall(4, "run_console_command", {{"command", "  ; "}}), handlers);
    CHECK(empty["result"]["isError"] == true);
    CHECK(ranLine.empty());

    McpGameHandlers none;
    CHECK(respond(toolCall(5, "run_console_command", {{"command", "loc"}}), none)["result"]["isError"] == true);
}

TEST_CASE("Mcp instructions and the console tool describe the control switch")
{
    McpGameHandlers handlers;
    const Json off = respond(request(1, "initialize", {{"protocolVersion", "2025-06-18"}}), handlers);
    CHECK(off["result"]["instructions"].get<std::string>().find("Control is OFF") != std::string::npos);
    const Json offTools = respond(request(2, "tools/list"), handlers);
    CHECK((*findTool(offTools["result"]["tools"], "run_console_command"))["description"].get<std::string>().find(
              "Control is OFF")
        != std::string::npos);

    handlers.controlAllowed = true;
    const Json on = respond(request(3, "initialize", {{"protocolVersion", "2025-06-18"}}), handlers);
    CHECK(on["result"]["instructions"].get<std::string>().find("Control is ON") != std::string::npos);
}

TEST_CASE("Mcp command tools say when the game's window is not drawing")
{
    McpGameHandlers handlers;
    handlers.runConsoleCommand = [](const std::string &)
    {
        return McpCommandResult{McpCommandStatus::NotDrawing, {}, {}};
    };
    handlers.takeScreenshot = [](const McpScreenshotRequest &)
    {
        return McpCommandResult{McpCommandStatus::NotDrawing, {}, {}};
    };

    for (const std::string &body :
        {toolCall(1, "run_console_command", {{"command", "loc"}}), toolCall(2, "take_screenshot")})
    {
        const Json response = respond(body, handlers);
        CHECK(response["result"]["isError"] == true);
        CHECK(resultText(response).find("window must be visible") != std::string::npos);
    }
}

TEST_CASE("Mcp get_map_picture asks for the painted map and says when the map has none")
{
    McpGameHandlers handlers;
    McpScreenshotRequest asked;
    bool painted = true;
    handlers.takeScreenshot = [&asked, &painted](const McpScreenshotRequest &request)
    {
        asked = request;
        McpCommandResult result{McpCommandStatus::Done, {}, {}};

        if (painted)
        {
            result.image = {0xff, 0xd8};
            result.imageMimeType = "image/jpeg";
        }

        return result;
    };

    const Json response = respond(toolCall(1, "get_map_picture"), handlers);
    CHECK(asked.mapPicture);
    CHECK(asked.maxSide == 1024);
    CHECK(response["result"]["isError"] == false);
    CHECK(response["result"]["content"][0]["type"] == "image");

    respond(toolCall(2, "take_screenshot"), handlers);
    CHECK_FALSE(asked.mapPicture);

    painted = false;
    const Json none = respond(toolCall(3, "get_map_picture"), handlers);
    CHECK(none["result"]["isError"] == true);
    CHECK(resultText(none).find("no painted picture") != std::string::npos);
}

TEST_CASE("Mcp take_screenshot returns the picture as base64 image content of its type")
{
    McpGameHandlers handlers;
    McpScreenshotRequest asked;
    handlers.takeScreenshot = [&asked](const McpScreenshotRequest &request)
    {
        asked = request;
        McpCommandResult result{McpCommandStatus::Done, "4x2 picture", {0x89, 'P', 'N', 'G', 0x0d}};
        result.imageMimeType = request.png ? "image/png" : "image/jpeg";
        return result;
    };

    const Json response = respond(toolCall(1, "take_screenshot"), handlers);
    CHECK(asked.maxSide == 1280);
    CHECK_FALSE(asked.png);
    CHECK(response["result"]["isError"] == false);
    const Json &content = response["result"]["content"];
    REQUIRE(content.size() == 2);
    CHECK(content[0]["type"] == "text");
    CHECK(content[1]["type"] == "image");
    CHECK(content[1]["mimeType"] == "image/jpeg");
    CHECK(content[1]["data"] == "iVBORw0=");

    const Json png = respond(toolCall(2, "take_screenshot", {{"png", true}}), handlers);
    CHECK(asked.png);
    CHECK(png["result"]["content"][1]["mimeType"] == "image/png");

    respond(toolCall(3, "take_screenshot", {{"max_size", 100000}}), handlers);
    CHECK(asked.maxSide == 3840);
    respond(toolCall(4, "take_screenshot", {{"max_size", 10}}), handlers);
    CHECK(asked.maxSide == 256);
}

TEST_CASE("Mcp find_trainers answers one skill, matched by any case, spacing or part of its name")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json exact = Json::parse(resultText(respond(toolCall(1, "find_trainers", {{"skill", "sWoRd"}}), handlers)));
    CHECK(exact["skill"] == "Sword");
    CHECK(exact["party_continent"] == "Enroth");
    CHECK(exact["party"][0]["member"] == "Zoltan");
    CHECK(exact["shops"].size() == 1);

    const Json part = Json::parse(resultText(respond(toolCall(2, "find_trainers", {{"skill", "fire"}}), handlers)));
    CHECK(part["skill"] == "Fire Magic");

    const Json joined =
        Json::parse(resultText(respond(toolCall(7, "find_trainers", {{"skill", "FireMagic"}}), handlers)));
    CHECK(joined["skill"] == "Fire Magic");

    const Json several = respond(toolCall(3, "find_trainers", {{"skill", "magic"}}), handlers);
    CHECK(several["result"]["isError"] == true);
    CHECK(resultText(several).find("Air Magic, Fire Magic") != std::string::npos);

    const Json none = respond(toolCall(4, "find_trainers", {{"skill", "Basket Weaving"}}), handlers);
    CHECK(none["result"]["isError"] == true);
    CHECK(resultText(none).find("Skills: Air Magic, Fire Magic, Sword") != std::string::npos);

    const Json missing = respond(toolCall(5, "find_trainers"), handlers);
    CHECK(missing["result"]["isError"] == true);

    const Json badMastery =
        respond(toolCall(6, "find_trainers", {{"skill", "Sword"}, {"mastery", "Legend"}}), handlers);
    CHECK(badMastery["result"]["isError"] == true);
}

TEST_CASE("Mcp find_trainers leaves out other continents unless asked, and trainers not met when asked")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const Json plain = Json::parse(resultText(respond(
        toolCall(1, "find_trainers", {{"skill", "Sword"}, {"met_only", true}}), handlers)));
    REQUIRE(plain["Expert"]["trainers"].size() == 1);
    CHECK(plain["Expert"]["trainers"][0]["name"] == "Ann");
    // Met trainers carry no flag; the others are counted.
    CHECK_FALSE(plain["Expert"]["trainers"][0].contains("found"));
    CHECK(plain["Expert"]["not_met_yet"] == 1);
    CHECK(plain["Expert"]["skill_level"] == 4);
    CHECK(plain["Master"]["trainers"].empty());
    CHECK(plain["Master"]["not_met_yet"] == 1);
    CHECK(plain["trainers_on_other_continents"] == 1);
    CHECK(plain["note"].get<std::string>().find("Ledger of Teachers") != std::string::npos);

    const Json everything = Json::parse(resultText(respond(
        toolCall(2, "find_trainers", {{"skill", "Sword"}, {"all_continents", true}}),
        handlers)));
    REQUIRE(everything["Expert"]["trainers"].size() == 3);
    CHECK(everything["Expert"]["trainers"][1]["found"] == false);
    CHECK_FALSE(everything.contains("trainers_on_other_continents"));
    CHECK_FALSE(everything.contains("note"));
    CHECK_FALSE(everything["Expert"].contains("not_met_yet"));

    const Json master = Json::parse(
        resultText(respond(toolCall(3, "find_trainers", {{"skill", "Sword"}, {"mastery", "master"}}), handlers)));
    CHECK(master.contains("Master"));
    CHECK_FALSE(master.contains("Expert"));
    CHECK_FALSE(master.contains("shops"));
    CHECK(master.contains("party"));

    const Json shops = Json::parse(
        resultText(respond(toolCall(4, "find_trainers", {{"skill", "Sword"}, {"mastery", "Normal"}}), handlers)));
    CHECK(shops.contains("shops"));
    CHECK_FALSE(shops.contains("Expert"));
}

TEST_CASE("Mcp get_map answers the map state and state answers are compact JSON")
{
    const McpGameHandlers handlers = freshStateHandlers();
    const std::string text = resultText(respond(toolCall(1, "get_map"), handlers));
    CHECK(text.find('\n') == std::string::npos);
    CHECK(Json::parse(text)["houses"][0]["name"] == "Temple");
}

TEST_CASE("Mcp list_console_commands returns the game's list")
{
    McpGameHandlers handlers;
    const Json notReady = respond(toolCall(1, "list_console_commands"), handlers);
    CHECK(notReady["result"]["isError"] == true);

    const std::shared_ptr<const Json> pCommands = std::make_shared<const Json>(
        Json::array({{{"name", "loc"}, {"usage", "loc"}, {"description", "Where"}, {"read_only", true}}}));
    handlers.consoleCommands = [pCommands]()
    {
        return pCommands;
    };
    const Json response = respond(toolCall(2, "list_console_commands"), handlers);
    CHECK(response["result"]["isError"] == false);
    CHECK(Json::parse(resultText(response))[0]["name"] == "loc");
}

TEST_CASE("Mcp lookup tools search the lookup data by name and text")
{
    const McpGameHandlers handlers = referenceHandlers();

    // Before a game is loaded there is nothing to look in.
    const Json early = respond(toolCall(70, "lookup_monster", {{"name", "goblin"}}), freshStateHandlers());
    CHECK(early["result"]["isError"] == false);
    CHECK(resultText(early).find("once a game is loaded") != std::string::npos);

    // Hundreds of monsters: a filter is needed.
    CHECK(respond(toolCall(71, "lookup_monster"), handlers)["result"]["isError"] == true);

    const Json medusa = Json::parse(resultText(respond(toolCall(72, "lookup_monster", {{"text", "STONE"}}), handlers)));
    REQUIRE(medusa.size() == 1);
    CHECK(medusa[0]["name"] == "Medusa");

    // More matches than the limit come back as names.
    const Json goblins = Json::parse(resultText(respond(toolCall(73, "lookup_monster", {{"name", "goblin"}}), handlers)));
    CHECK(goblins["matches"] == 20);
    CHECK(goblins["names"].size() == 20);
    const Json allGoblins = Json::parse(resultText(
        respond(toolCall(74, "lookup_monster", {{"name", "goblin"}, {"limit", 50}}), handlers)));
    CHECK(allGoblins.size() == 20);
    CHECK(allGoblins[3]["level"] == 3);

    CHECK(resultText(respond(toolCall(75, "lookup_monster", {{"name", "dragon"}}), handlers)).find("Nothing matches")
        != std::string::npos);
}

TEST_CASE("Mcp lookup tools keep to the world being played unless asked")
{
    const McpGameHandlers handlers = referenceHandlers();
    const Json here = Json::parse(resultText(respond(toolCall(76, "lookup_item", {{"name", "longsword"}}), handlers)));
    REQUIRE(here.size() == 1);
    CHECK(here[0]["damage"] == "3d3");
    const Json everywhere = Json::parse(resultText(
        respond(toolCall(77, "lookup_item", {{"name", "longsword"}, {"all_worlds", true}}), handlers)));
    CHECK(everywhere.size() == 2);

    // An item of every world has no worlds list.
    CHECK(Json::parse(resultText(respond(toolCall(78, "lookup_item", {{"name", "horse"}}), handlers))).size() == 1);

    // The atlas: every map of this world, briefly; a named one in full.
    const Json atlas = Json::parse(resultText(respond(toolCall(79, "get_world_maps"), handlers)));
    REQUIRE(atlas.size() == 1);
    CHECK(atlas[0]["file"] == "oute3.odm");
    CHECK_FALSE(atlas[0].contains("treasure_level"));
    const Json town = Json::parse(resultText(respond(toolCall(80, "get_world_maps", {{"name", "oute3"}}), handlers)));
    CHECK(town[0]["treasure_level"] == 1);

    CHECK(Json::parse(resultText(respond(toolCall(81, "lookup_potion"), handlers)))[0]["potion"] == "Cure Wounds");
    CHECK(Json::parse(resultText(respond(toolCall(82, "lookup_hireling", {{"name", "gate"}}), handlers)))[0]
              ["hire_fee"] == 2000);
    CHECK(Json::parse(resultText(respond(toolCall(83, "find_npc", {{"text", "town hall"}}), handlers)))[0]["name"]
        == "Janice");
    CHECK(Json::parse(resultText(respond(toolCall(91, "search_map_scripts", {{"name", "6d01"}, {"text", "code"}}),
        handlers)))[0]["event"] == 12);
    CHECK(Json::parse(resultText(respond(toolCall(84, "lookup_quest", {{"text", "1107"}}), handlers)))[0]["qbit"]
        == 1107);
}

TEST_CASE("Mcp get_quests and get_spells add what the lookup data knows")
{
    const McpGameHandlers handlers = referenceHandlers();
    const Json quests = Json::parse(resultText(respond(toolCall(85, "get_quests"), handlers)));
    const Json &quest = quests["journal_tabs"][0]["quests"][0];
    CHECK(quest["ended_by"][0]["gives"]["gold"] == 2000);
    CHECK(quest["given_by"][0]["topic"] == "Goblinwatch");

    // Without lookup data the journal's own lines stay.
    const Json plain = Json::parse(resultText(respond(toolCall(86, "get_quests"), freshStateHandlers())));
    CHECK_FALSE(plain["journal_tabs"][0]["quests"][0].contains("ended_by"));

    const Json fly = Json::parse(resultText(respond(toolCall(87, "get_spells", {{"spell", "fly"}}), handlers)));
    CHECK(fly["Air Magic"][0]["description"] == "Lets the party fly.");
    const Json all = Json::parse(resultText(respond(toolCall(88, "get_spells"), handlers)));
    CHECK_FALSE(all["Air Magic"][1].contains("description"));
}

TEST_CASE("Mcp get_map_events narrows by text")
{
    const McpGameHandlers handlers = freshStateHandlers();
    CHECK(Json::parse(resultText(respond(toolCall(89, "get_map_events"), handlers))).size() == 2);
    const Json keyed = Json::parse(resultText(respond(toolCall(90, "get_map_events", {{"text", "key goblinwatch"}}),
        handlers)));
    REQUIRE(keyed.size() == 1);
    CHECK(keyed[0]["event"] == 101);
}
