#pragma once

#include "game/mcp/McpProtocol.h"

#include <nlohmann/json_fwd.hpp>

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace OpenYAMM::Game
{
// A request a tool call waits on that only the game's main thread can carry out.
struct McpCommand
{
    enum class Kind
    {
        // Run a debug console line (run_console_command).
        ConsoleLine,
        // Capture the frame (take_screenshot): answer with McpServer::completeScreenshot.
        Screenshot,
        // The painted map of the party's map (get_map_picture): answer with completeScreenshot, or with a Done
        // completeCommand when the map has none.
        MapPicture,
    };

    uint64_t id = 0;
    Kind kind = Kind::ConsoleLine;
    std::string line;
    // Screenshot: the longest side of the picture, and PNG instead of JPEG.
    int maxImageSide = 0;
    bool pngImage = false;
};

// The game server: a small HTTP server on the loopback address that speaks MCP (Model Context Protocol, "Streamable
// HTTP" with plain JSON responses), so that an assistant such as Claude can follow the running game (McpProtocol.h
// lists the tools). Off unless asked for (settings.ini [mcp] enabled, or OPENYAMM_MCP_PORT). Its console tools change
// the game only when control is allowed as well ([mcp] allow_control, or OPENYAMM_MCP_CONTROL=1).
//
// The server's threads never touch the game. A state tool call raises a request; the game's main thread sees it on
// its next frame (beginFrame), builds the state (McpGameState.h) and hands it over (publishState), and the call
// answers with it. While a client has asked something in the last ten minutes the game also publishes its state about
// once a second unasked, so that when its window stops drawing (minimized: no frames, so the game stands still) a call
// still answers, after a short wait, with the state at the last frame. A command tool call queues a command
// (takeCommands) and waits for the game's answer (completeCommand); a command the game does not take within a moment
// is withdrawn and answered as "the window is not drawing". Nobody asking costs the game two mutex locks a frame.
class McpServer
{
public:
    static constexpr int DefaultPort = 39393;

    McpServer();
    ~McpServer();
    McpServer(const McpServer &) = delete;
    McpServer &operator=(const McpServer &) = delete;

    // Before start: whether console commands that change the game run (the tools describe it).
    void setControlAllowed(bool allowed);
    bool controlAllowed() const;
    // Before start: a folder of static pages served at "/" beside the endpoint (OPENYAMM_MCP_PAGES), for a page
    // that shows the game in a browser. Empty serves none. A page may PUT one small JSON file there, state.json.
    void setPagesFolder(std::string folder);

    // Listens on 127.0.0.1:port. False with error when the port cannot be bound.
    bool start(int port, std::string &error);
    // Answers every waiting call and stops; returns once the server's threads are gone.
    void stop();
    bool running() const;
    int port() const;

    // Main thread, once a frame: counts the frame, and whether the server wants the game's state now (a tool call
    // waits for it, or a client is about and the last one is a second old).
    bool beginFrame();
    // Main thread: the state as of now; answers every waiting call.
    void publishState(nlohmann::json state);
    // Main thread, before publishState: the state keys tool calls asked for since the last time (McpGameHandlers::
    // noteStateKey), for the keys the game makes only on request (McpGameState.h).
    std::set<std::string> takeWantedStateKeys();
    // Main thread: the commands waiting for the game, oldest first. Each must be answered (completeCommand or
    // completeScreenshot), in this frame or a later one.
    std::vector<McpCommand> takeCommands();
    void completeCommand(uint64_t id, McpCommandResult result);
    // A Screenshot command's frame, top row first, 4 bytes a pixel in B, G, R, A order (ScreenshotCaptureService);
    // empty when the capture failed. The waiting call scales and encodes it on its own thread.
    void completeScreenshot(uint64_t id, uint32_t width, uint32_t height, std::vector<uint8_t> bgraPixels);
    // Main thread: the console's commands, as list_console_commands reports them (an array).
    void setConsoleCommands(nlohmann::json commands);
    // Main thread: the world's lookup data (McpReference.h), which the lookup tools read. It changes only with the
    // world, the ruleset or the language, so the game hands it over once for each.
    void setReference(nlohmann::json reference);

private:
    struct Impl;
    std::unique_ptr<Impl> m_pImpl;
};
}
