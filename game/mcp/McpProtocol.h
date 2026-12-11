#pragma once

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace OpenYAMM::Game
{
// The MCP (Model Context Protocol) side of the game server: JSON-RPC 2.0 messages in, responses out. Nothing here
// touches the game or the network: the game's side comes in as handlers (McpGameHandlers), so tests drive it directly
// (tests/McpProtocolTests.cpp).
//
// The tools report the party, the inventory, the journal, the map and its places, and the skill trainers, so that an
// assistant beside the player can look things up in guides and suggest what to do next; take_screenshot shows the
// screen. Every state tool reads one key of the state the game publishes (McpGameState.h) and narrows it by its
// arguments here (a member, a skill, a mastery), so that answers stay small. The debug console
// tools run the game's console commands: those that only read or show things always, those that change the game only
// when the player allows control (settings.ini [mcp] allow_control, or OPENYAMM_MCP_CONTROL=1).

// The game's state as the tools read it (McpGameState.h builds it), with whether it was made for this request.
struct McpStateView
{
    // Null when the game never published one (it is still starting).
    std::shared_ptr<const nlohmann::json> pState;
    // Made for this request. When not, the game did not answer in time: its window draws no frames (minimized or
    // hidden), or one frame is taking long (a map loading), and pState is the last one it gave.
    bool fresh = false;
    // Not fresh: how long ago the game's last frame was. The game does not move on without frames.
    double secondsSinceLastFrame = 0.0;
    // Not fresh: how much older pState is than the game's last frame (0 when made in it). While a client is about the
    // game publishes about once a second, so this stays within a second.
    double stateSecondsBeforeLastFrame = 0.0;
};

// How the game answered a command tool (run_console_command, take_screenshot).
enum class McpCommandStatus
{
    // It ran: text is its output.
    Done,
    // It ran and failed, or could not run: text says why.
    Failed,
    // A console command that could change the game, and control is off: nothing ran. text is the command.
    NeedsControl,
    // The game's window draws no frames (minimized or hidden), so the game could not run it.
    NotDrawing,
};

struct McpCommandResult
{
    McpCommandStatus status = McpCommandStatus::Failed;
    std::string text;
    // take_screenshot: the encoded picture and its type ("image/jpeg" or "image/png").
    std::vector<uint8_t> image;
    std::string imageMimeType;
};

// What take_screenshot asks the game for.
struct McpScreenshotRequest
{
    // The longest side of the picture: the frame is scaled down to it, never up.
    int maxSide = 0;
    // PNG (lossless, several times larger) instead of JPEG.
    bool png = false;
    // get_map_picture: the painted map of the party's map instead of the frame.
    bool mapPicture = false;
};

// The game's side of the tools. Every handler is called on the server's thread and blocks until the game answered; an
// empty one makes its tools answer that the game does not offer them.
struct McpGameHandlers
{
    // Asked once per state tool call, never for the protocol's own messages (initialize, tools/list, ping).
    std::function<McpStateView()> state;
    // Called before state for the key the tool reads, so the game can make the keys it makes only on request
    // (map_loot). May be empty.
    std::function<void(const std::string &key)> noteStateKey;
    // run_console_command: one console line.
    std::function<McpCommandResult(const std::string &line)> runConsoleCommand;
    // take_screenshot: the frame, scaled and encoded as asked.
    std::function<McpCommandResult(const McpScreenshotRequest &request)> takeScreenshot;
    // list_console_commands: an array of {name, usage, description, read_only, read_only_with_some_arguments}; null
    // while the game has not made its console.
    std::function<std::shared_ptr<const nlohmann::json>()> consoleCommands;
    // The lookup tools' data (McpReference.h): an object with one key per lookup tool; null until a game is loaded.
    std::function<std::shared_ptr<const nlohmann::json>()> reference;
    // Console commands that change the game run (settings.ini [mcp] allow_control, OPENYAMM_MCP_CONTROL=1). Only
    // describes it in the tool list and the instructions: runConsoleCommand enforces it.
    bool controlAllowed = false;
};

// One HTTP POST body: a JSON-RPC request, notification or batch. Returns the response body, or nullopt when the
// message asks for none (a notification), which the transport answers with 202 Accepted.
std::optional<std::string> handleMcpMessage(const std::string &body, const McpGameHandlers &handlers);
}
