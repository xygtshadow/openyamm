#include "game/mcp/McpServer.h"

#include <SDL3/SDL.h>
#include <httplib.h>
#include <nlohmann/json.hpp>

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

namespace OpenYAMM::Game
{
namespace
{
using Clock = std::chrono::steady_clock;

constexpr const char *EndpointPath = "/mcp";
// The one file a served page may write beside itself (the companion page: which of its steps are done), for whoever
// else reads the pages folder.
constexpr const char *PageStatePath = "/state.json";
constexpr const char *PageStateFileName = "state.json";
constexpr size_t PageStateMaxBytes = 64 * 1024;
// How long a state call waits for the main thread. Frames come many times a second; a window that draws none
// (minimized) stands still, and the state published at its last frame is current.
constexpr std::chrono::milliseconds StateWaitTimeout(1000);
// How long a command waits for the main thread to take it before it is withdrawn.
constexpr std::chrono::milliseconds CommandTakeTimeout(2000);
// How long a taken command may take: a console line can load a map; a capture comes a frame or two later.
constexpr std::chrono::milliseconds ConsoleCommandTimeout(30000);
constexpr std::chrono::milliseconds ScreenshotTimeout(5000);
// A client asked something this recently: the game publishes its state unasked every PublishInterval.
constexpr std::chrono::minutes ClientActiveWindow(10);
constexpr std::chrono::milliseconds PublishInterval(1000);

// JPEG quantiser scale, 2 (best) to 31: 4 keeps the HUD's small text readable at about a tenth of the PNG's size.
constexpr int JpegQuality = 4;

// A browser page must not read the game through the player's own machine (DNS rebinding): requests that carry an
// Origin are served only when it is this machine. MCP clients send none.
bool originAllowed(const httplib::Request &request)
{
    if (!request.has_header("Origin"))
    {
        return true;
    }

    const std::string origin = request.get_header_value("Origin");

    for (const char *pPrefix : {"http://localhost", "http://127.0.0.1", "http://[::1]"})
    {
        const std::string prefix = pPrefix;

        if (origin.compare(0, prefix.size(), prefix) == 0
            && (origin.size() == prefix.size() || origin[prefix.size()] == ':'))
        {
            return true;
        }
    }

    return false;
}

// A command answered with a picture the waiting call encodes.
bool isPicture(McpCommand::Kind kind)
{
    return kind == McpCommand::Kind::Screenshot || kind == McpCommand::Kind::MapPicture;
}

struct SurfaceDeleter
{
    void operator()(SDL_Surface *pSurface) const
    {
        SDL_DestroySurface(pSurface);
    }
};

using SurfacePointer = std::unique_ptr<SDL_Surface, SurfaceDeleter>;

struct CodecContextDeleter
{
    void operator()(AVCodecContext *pContext) const
    {
        avcodec_free_context(&pContext);
    }
};

struct FrameDeleter
{
    void operator()(AVFrame *pFrame) const
    {
        av_frame_free(&pFrame);
    }
};

struct PacketDeleter
{
    void operator()(AVPacket *pPacket) const
    {
        av_packet_free(&pPacket);
    }
};

struct ScaleContextDeleter
{
    void operator()(SwsContext *pContext) const
    {
        sws_freeContext(pContext);
    }
};

// A BGRA32 surface as a baseline JPEG (the bundled FFmpeg's MJPEG encoder, full-range 4:2:0); empty when the build's
// FFmpeg has no MJPEG encoder (cmake/Ffmpeg.cmake enables it with the MCP server) or encoding fails.
std::vector<uint8_t> encodeJpeg(const SDL_Surface &surface)
{
    const AVCodec *pCodec = avcodec_find_encoder(AV_CODEC_ID_MJPEG);

    if (pCodec == nullptr || surface.format != SDL_PIXELFORMAT_BGRA32 || surface.w < 2 || surface.h < 2)
    {
        return {};
    }

    // 4:2:0 wants even sides: the last odd row or column is left out.
    const int width = surface.w & ~1;
    const int height = surface.h & ~1;
    std::unique_ptr<AVCodecContext, CodecContextDeleter> pContext(avcodec_alloc_context3(pCodec));
    std::unique_ptr<AVFrame, FrameDeleter> pFrame(av_frame_alloc());
    std::unique_ptr<AVPacket, PacketDeleter> pPacket(av_packet_alloc());

    if (pContext == nullptr || pFrame == nullptr || pPacket == nullptr)
    {
        return {};
    }

    pContext->width = width;
    pContext->height = height;
    pContext->pix_fmt = AV_PIX_FMT_YUV420P;
    pContext->color_range = AVCOL_RANGE_JPEG;
    pContext->time_base = {1, 1};
    pContext->flags |= AV_CODEC_FLAG_QSCALE;
    pContext->global_quality = FF_QP2LAMBDA * JpegQuality;

    if (avcodec_open2(pContext.get(), pCodec, nullptr) < 0)
    {
        return {};
    }

    pFrame->format = AV_PIX_FMT_YUV420P;
    pFrame->width = width;
    pFrame->height = height;
    pFrame->color_range = AVCOL_RANGE_JPEG;
    pFrame->quality = pContext->global_quality;
    pFrame->pts = 0;

    if (av_frame_get_buffer(pFrame.get(), 0) < 0)
    {
        return {};
    }

    std::unique_ptr<SwsContext, ScaleContextDeleter> pScale(sws_getContext(width, height, AV_PIX_FMT_BGRA, width,
        height, AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr));

    if (pScale == nullptr)
    {
        return {};
    }

    // Full range in and out, as JPEG's YCbCr is.
    const int *pCoefficients = sws_getCoefficients(SWS_CS_ITU601);
    sws_setColorspaceDetails(pScale.get(), pCoefficients, 1, pCoefficients, 1, 0, 1 << 16, 1 << 16);
    const uint8_t *const sourcePlanes[1] = {static_cast<const uint8_t *>(surface.pixels)};
    const int sourceStrides[1] = {surface.pitch};

    if (sws_scale(pScale.get(), sourcePlanes, sourceStrides, 0, height, pFrame->data, pFrame->linesize) != height
        || avcodec_send_frame(pContext.get(), pFrame.get()) < 0
        || avcodec_receive_packet(pContext.get(), pPacket.get()) < 0)
    {
        return {};
    }

    return std::vector<uint8_t>(pPacket->data, pPacket->data + pPacket->size);
}

// The frame as a JPEG (or PNG), its longest side scaled down to maxSide: halved while that stays at or above it (a
// linear halving averages each 2x2 block), then scaled the rest of the way.
McpCommandResult encodeScreenshot(
    uint32_t width,
    uint32_t height,
    std::vector<uint8_t> &bgraPixels,
    int maxSide,
    bool png)
{
    McpCommandResult result = {};

    if (width == 0 || height == 0 || bgraPixels.size() < size_t(width) * height * 4u)
    {
        result.text = "The game's screenshot capture failed.";
        return result;
    }

    SurfacePointer pSurface(SDL_CreateSurfaceFrom(
        int(width), int(height), SDL_PIXELFORMAT_BGRA32, bgraPixels.data(), int(width) * 4));

    if (pSurface == nullptr)
    {
        result.text = std::string("Cannot make the screenshot: ") + SDL_GetError();
        return result;
    }

    const int wantedSide = std::max(1, maxSide);

    while (std::max(pSurface->w, pSurface->h) / 2 >= wantedSide)
    {
        SurfacePointer pHalf(
            SDL_ScaleSurface(pSurface.get(), pSurface->w / 2, pSurface->h / 2, SDL_SCALEMODE_LINEAR));

        if (pHalf == nullptr)
        {
            break;
        }

        pSurface = std::move(pHalf);
    }

    const int longestSide = std::max(pSurface->w, pSurface->h);

    if (longestSide > wantedSide)
    {
        const int scaledWidth = std::max(1, int(int64_t(pSurface->w) * wantedSide / longestSide));
        const int scaledHeight = std::max(1, int(int64_t(pSurface->h) * wantedSide / longestSide));
        SurfacePointer pScaled(SDL_ScaleSurface(pSurface.get(), scaledWidth, scaledHeight, SDL_SCALEMODE_LINEAR));

        if (pScaled != nullptr)
        {
            pSurface = std::move(pScaled);
        }
    }

    // The frame's alpha is whatever the renderer left there: the picture is opaque.
    if (pSurface->format == SDL_PIXELFORMAT_BGRA32 && SDL_LockSurface(pSurface.get()))
    {
        uint8_t *pPixels = static_cast<uint8_t *>(pSurface->pixels);

        for (int row = 0; row < pSurface->h; ++row)
        {
            uint8_t *pRow = pPixels + size_t(row) * size_t(pSurface->pitch);

            for (int column = 0; column < pSurface->w; ++column)
            {
                pRow[size_t(column) * 4u + 3u] = 255;
            }
        }

        SDL_UnlockSurface(pSurface.get());
    }

    const std::string sizeText = std::to_string(pSurface->w) + "x" + std::to_string(pSurface->h);
    const std::string frameText = " of the game's " + std::to_string(width) + "x" + std::to_string(height) + " frame.";

    if (!png)
    {
        result.image = encodeJpeg(*pSurface);

        if (!result.image.empty())
        {
            result.status = McpCommandStatus::Done;
            result.imageMimeType = "image/jpeg";
            result.text = std::to_string(pSurface->w & ~1) + "x" + std::to_string(pSurface->h & ~1) + " JPEG"
                + frameText;
            return result;
        }
    }

    SDL_IOStream *pStream = SDL_IOFromDynamicMem();

    if (pStream == nullptr)
    {
        result.text = std::string("Cannot encode the screenshot: ") + SDL_GetError();
        return result;
    }

    if (SDL_SavePNG_IO(pSurface.get(), pStream, false))
    {
        const Sint64 size = SDL_TellIO(pStream);
        const uint8_t *pBytes = static_cast<const uint8_t *>(
            SDL_GetPointerProperty(SDL_GetIOProperties(pStream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));

        if (pBytes != nullptr && size > 0)
        {
            result.image.assign(pBytes, pBytes + size);
        }
    }

    const std::string encodeError = result.image.empty() ? SDL_GetError() : "";
    SDL_CloseIO(pStream);

    if (result.image.empty())
    {
        result.text = "Cannot encode the screenshot: " + encodeError;
        return result;
    }

    result.status = McpCommandStatus::Done;
    result.imageMimeType = "image/png";
    result.text = sizeText + " PNG" + frameText;
    return result;
}

McpCommandResult closingResult()
{
    return {McpCommandStatus::Failed, "The game is closing.", {}};
}
}

struct McpServer::Impl
{
    struct PendingCommand
    {
        McpCommand command;
        bool taken = false;
        bool done = false;
        McpCommandResult result;
        // Screenshot: the frame, encoded by the waiting call.
        uint32_t imageWidth = 0;
        uint32_t imageHeight = 0;
        std::vector<uint8_t> bgraPixels;
    };

    httplib::Server server;
    std::thread listenThread;
    int port = 0;
    bool running = false;
    bool controlAllowed = false;
    std::string pagesFolder;
    // One page state write at a time.
    std::mutex pageStateMutex;

    mutable std::mutex mutex;
    std::condition_variable published;
    std::condition_variable commandChanged;
    std::shared_ptr<const nlohmann::json> pState;
    std::shared_ptr<const nlohmann::json> pConsoleCommands;
    std::shared_ptr<const nlohmann::json> pReference;
    // State keys asked for since the game last took them.
    std::set<std::string> wantedStateKeys;
    // Tool calls number their requests; the game publishes for every request made so far.
    uint64_t requestedGeneration = 0;
    uint64_t publishedGeneration = 0;
    // The main thread's frames (beginFrame), and the one pState was made in.
    uint64_t frameNumber = 0;
    uint64_t publishedFrame = 0;
    Clock::time_point lastFrameTime;
    Clock::time_point lastPublishTime;
    Clock::time_point lastClientTime;
    bool clientSeen = false;
    // Commands not yet taken by the main thread, and those taken and not yet answered.
    std::deque<std::shared_ptr<PendingCommand>> waitingCommands;
    std::unordered_map<uint64_t, std::shared_ptr<PendingCommand>> takenCommands;
    uint64_t nextCommandId = 1;
    bool stopping = false;

    void noteClient()
    {
        const std::lock_guard<std::mutex> lock(mutex);
        lastClientTime = Clock::now();
        clientSeen = true;
    }

    McpStateView waitForState()
    {
        std::unique_lock<std::mutex> lock(mutex);
        const uint64_t wanted = ++requestedGeneration;
        McpStateView view = {};
        view.fresh = published.wait_for(lock, StateWaitTimeout, [this, wanted]()
        {
            return stopping || publishedGeneration >= wanted;
        }) && !stopping;
        view.pState = pState;

        if (frameNumber > 0)
        {
            view.secondsSinceLastFrame = std::chrono::duration<double>(Clock::now() - lastFrameTime).count();
        }

        if (pState != nullptr && publishedFrame != frameNumber)
        {
            view.stateSecondsBeforeLastFrame =
                std::max(0.0, std::chrono::duration<double>(lastFrameTime - lastPublishTime).count());
        }

        return view;
    }

    McpCommandResult runCommand(McpCommand command)
    {
        std::shared_ptr<PendingCommand> pPending = std::make_shared<PendingCommand>();
        std::unique_lock<std::mutex> lock(mutex);

        if (stopping)
        {
            return closingResult();
        }

        command.id = nextCommandId++;
        const uint64_t id = command.id;
        const McpCommand::Kind kind = command.kind;
        pPending->command = std::move(command);
        waitingCommands.push_back(pPending);

        const bool taken = commandChanged.wait_for(lock, CommandTakeTimeout, [this, &pPending]()
        {
            return stopping || pPending->taken;
        }) && pPending->taken;

        if (!taken)
        {
            // Withdrawn: the game never runs it.
            waitingCommands.erase(
                std::remove(waitingCommands.begin(), waitingCommands.end(), pPending), waitingCommands.end());
            return stopping ? closingResult() : McpCommandResult{McpCommandStatus::NotDrawing, {}, {}};
        }

        commandChanged.wait_for(lock, isPicture(kind) ? ScreenshotTimeout : ConsoleCommandTimeout,
            [this, &pPending]()
            {
                return stopping || pPending->done;
            });
        takenCommands.erase(id);

        if (!pPending->done)
        {
            if (stopping)
            {
                return closingResult();
            }

            // The frames stopped while the capture was on its way.
            if (isPicture(kind))
            {
                return {McpCommandStatus::NotDrawing, {}, {}};
            }

            return {McpCommandStatus::Failed,
                "The game took the command but has not finished it after "
                    + std::to_string(ConsoleCommandTimeout.count() / 1000)
                    + " s (it may still be running: check with get_overview before trying again).",
                {}};
        }

        if (!isPicture(kind) || pPending->result.status != McpCommandStatus::Done || pPending->bgraPixels.empty())
        {
            return std::move(pPending->result);
        }

        // Scaled and encoded here, not on the game's thread.
        lock.unlock();
        return encodeScreenshot(pPending->imageWidth, pPending->imageHeight, pPending->bgraPixels,
            pPending->command.maxImageSide, pPending->command.pngImage);
    }

    // The taken command id names, with mutex held; null when its call stopped waiting.
    std::shared_ptr<PendingCommand> takenCommand(uint64_t id)
    {
        const auto commandIt = takenCommands.find(id);
        return commandIt != takenCommands.end() ? commandIt->second : nullptr;
    }
};

McpServer::McpServer()
    : m_pImpl(std::make_unique<Impl>())
{
}

McpServer::~McpServer()
{
    stop();
}

void McpServer::setControlAllowed(bool allowed)
{
    m_pImpl->controlAllowed = allowed;
}

void McpServer::setPagesFolder(std::string folder)
{
    m_pImpl->pagesFolder = std::move(folder);
}

bool McpServer::controlAllowed() const
{
    return m_pImpl->controlAllowed;
}

bool McpServer::start(int port, std::string &error)
{
    if (m_pImpl->running)
    {
        return true;
    }

    Impl *pImpl = m_pImpl.get();
    httplib::Server &server = pImpl->server;
    // A worker stays with a kept-alive connection while its client keeps sending, and a companion page polls several
    // times a second, so every open page holds a worker. Leave room for a few pages (a tab opened at each game start
    // stays open) besides the assistants, and free a worker from a quiet connection after a second.
    server.new_task_queue = []()
    {
        return new httplib::ThreadPool(8);
    };
    server.set_keep_alive_timeout(1);
    server.set_payload_max_length(1024 * 1024);

    McpGameHandlers handlers;
    handlers.controlAllowed = pImpl->controlAllowed;
    handlers.state = [pImpl]()
    {
        return pImpl->waitForState();
    };
    handlers.runConsoleCommand = [pImpl](const std::string &line)
    {
        McpCommand command;
        command.kind = McpCommand::Kind::ConsoleLine;
        command.line = line;
        return pImpl->runCommand(std::move(command));
    };
    handlers.takeScreenshot = [pImpl](const McpScreenshotRequest &request)
    {
        McpCommand command;
        command.kind = request.mapPicture ? McpCommand::Kind::MapPicture : McpCommand::Kind::Screenshot;
        command.maxImageSide = request.maxSide;
        command.pngImage = request.png;
        return pImpl->runCommand(std::move(command));
    };
    handlers.consoleCommands = [pImpl]()
    {
        const std::lock_guard<std::mutex> lock(pImpl->mutex);
        return pImpl->pConsoleCommands;
    };
    handlers.noteStateKey = [pImpl](const std::string &key)
    {
        const std::lock_guard<std::mutex> lock(pImpl->mutex);
        pImpl->wantedStateKeys.insert(key);
    };
    handlers.reference = [pImpl]()
    {
        const std::lock_guard<std::mutex> lock(pImpl->mutex);
        return pImpl->pReference;
    };

    server.Post(EndpointPath, [pImpl, handlers](const httplib::Request &request, httplib::Response &response)
    {
        if (!originAllowed(request))
        {
            response.status = 403;
            return;
        }

        pImpl->noteClient();
        const std::optional<std::string> body = handleMcpMessage(request.body, handlers);

        if (!body)
        {
            response.status = 202;
            return;
        }

        response.set_content(*body, "application/json");
    });

    // No server-to-client stream: the tools only answer.
    const auto methodNotAllowed = [](const httplib::Request &, httplib::Response &response)
    {
        response.status = 405;
        response.set_header("Allow", "POST");
    };
    server.Get(EndpointPath, methodNotAllowed);
    server.Delete(EndpointPath, methodNotAllowed);

    // A folder of pages that read the game through this server (tools/companion): they come from this origin, so
    // the POSTs above accept them. Read from the disk on every request, so that an edited page shows on reload.
    if (!pImpl->pagesFolder.empty())
    {
        if (!server.set_mount_point("/", pImpl->pagesFolder))
        {
            error = "the pages folder " + pImpl->pagesFolder + " does not exist";
            return false;
        }

        server.set_default_headers({{"Cache-Control", "no-store"}});

        // A page may leave one small JSON file in the folder, which the mount above serves back: the companion page
        // writes down which steps the player has ticked, so that the assistant that wrote the board can read them.
        // The name is fixed and the text must be JSON; written beside the file and moved over it, so a reader never
        // finds half of one.
        server.Put(PageStatePath, [pImpl](const httplib::Request &request, httplib::Response &response)
        {
            if (!originAllowed(request))
            {
                response.status = 403;
                return;
            }

            if (request.body.size() > PageStateMaxBytes)
            {
                response.status = 413;
                return;
            }

            if (!nlohmann::json::accept(request.body))
            {
                response.status = 400;
                return;
            }

            const std::filesystem::path target = std::filesystem::path(pImpl->pagesFolder) / PageStateFileName;
            std::filesystem::path partial = target;
            partial += ".part";
            const std::lock_guard<std::mutex> lock(pImpl->pageStateMutex);
            bool written = false;

            {
                std::ofstream file(partial, std::ios::binary | std::ios::trunc);
                file.write(request.body.data(), static_cast<std::streamsize>(request.body.size()));
                file.flush();
                written = file.good();
            }

            std::error_code errorCode;

            if (written)
            {
                std::filesystem::rename(partial, target, errorCode);
            }

            if (!written || errorCode)
            {
                std::filesystem::remove(partial, errorCode);
                response.status = 500;
                return;
            }

            response.status = 204;
        });
    }

    if (!server.bind_to_port("127.0.0.1", port))
    {
        error = "cannot listen on 127.0.0.1:" + std::to_string(port) + " (is another game using it?)";
        return false;
    }

    {
        const std::lock_guard<std::mutex> lock(pImpl->mutex);
        pImpl->stopping = false;
    }

    pImpl->port = port;
    pImpl->running = true;
    pImpl->listenThread = std::thread([pImpl]()
    {
        pImpl->server.listen_after_bind();
    });
    return true;
}

void McpServer::stop()
{
    if (!m_pImpl->running)
    {
        return;
    }

    {
        const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
        m_pImpl->stopping = true;
    }

    // Every call waiting for the game answers now, so that the server's workers can be joined.
    m_pImpl->published.notify_all();
    m_pImpl->commandChanged.notify_all();
    m_pImpl->server.stop();

    if (m_pImpl->listenThread.joinable())
    {
        m_pImpl->listenThread.join();
    }

    m_pImpl->running = false;
}

bool McpServer::running() const
{
    return m_pImpl->running;
}

int McpServer::port() const
{
    return m_pImpl->port;
}

bool McpServer::beginFrame()
{
    const Clock::time_point now = Clock::now();
    const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
    ++m_pImpl->frameNumber;
    m_pImpl->lastFrameTime = now;

    if (m_pImpl->requestedGeneration > m_pImpl->publishedGeneration)
    {
        return true;
    }

    return m_pImpl->clientSeen && now - m_pImpl->lastClientTime < ClientActiveWindow
        && (m_pImpl->pState == nullptr || now - m_pImpl->lastPublishTime >= PublishInterval);
}

void McpServer::publishState(nlohmann::json state)
{
    std::shared_ptr<const nlohmann::json> pState = std::make_shared<const nlohmann::json>(std::move(state));

    {
        const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
        m_pImpl->pState = std::move(pState);
        m_pImpl->publishedGeneration = m_pImpl->requestedGeneration;
        m_pImpl->publishedFrame = m_pImpl->frameNumber;
        m_pImpl->lastPublishTime = Clock::now();
    }

    m_pImpl->published.notify_all();
}

std::set<std::string> McpServer::takeWantedStateKeys()
{
    const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
    return std::exchange(m_pImpl->wantedStateKeys, {});
}

std::vector<McpCommand> McpServer::takeCommands()
{
    std::vector<McpCommand> commands;

    {
        const std::lock_guard<std::mutex> lock(m_pImpl->mutex);

        if (m_pImpl->waitingCommands.empty())
        {
            return commands;
        }

        for (const std::shared_ptr<Impl::PendingCommand> &pPending : m_pImpl->waitingCommands)
        {
            pPending->taken = true;
            m_pImpl->takenCommands[pPending->command.id] = pPending;
            commands.push_back(pPending->command);
        }

        m_pImpl->waitingCommands.clear();
    }

    m_pImpl->commandChanged.notify_all();
    return commands;
}

void McpServer::completeCommand(uint64_t id, McpCommandResult result)
{
    {
        const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
        const std::shared_ptr<Impl::PendingCommand> pPending = m_pImpl->takenCommand(id);

        if (pPending == nullptr)
        {
            return;
        }

        pPending->result = std::move(result);
        pPending->done = true;
    }

    m_pImpl->commandChanged.notify_all();
}

void McpServer::completeScreenshot(uint64_t id, uint32_t width, uint32_t height, std::vector<uint8_t> bgraPixels)
{
    if (width == 0 || height == 0 || bgraPixels.empty())
    {
        completeCommand(id, {McpCommandStatus::Failed, "The game's screenshot capture failed.", {}});
        return;
    }

    {
        const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
        const std::shared_ptr<Impl::PendingCommand> pPending = m_pImpl->takenCommand(id);

        if (pPending == nullptr)
        {
            return;
        }

        pPending->imageWidth = width;
        pPending->imageHeight = height;
        pPending->bgraPixels = std::move(bgraPixels);
        pPending->result.status = McpCommandStatus::Done;
        pPending->done = true;
    }

    m_pImpl->commandChanged.notify_all();
}

void McpServer::setConsoleCommands(nlohmann::json commands)
{
    std::shared_ptr<const nlohmann::json> pCommands = std::make_shared<const nlohmann::json>(std::move(commands));
    const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
    m_pImpl->pConsoleCommands = std::move(pCommands);
}

void McpServer::setReference(nlohmann::json reference)
{
    std::shared_ptr<const nlohmann::json> pReference = std::make_shared<const nlohmann::json>(std::move(reference));
    const std::lock_guard<std::mutex> lock(m_pImpl->mutex);
    m_pImpl->pReference = std::move(pReference);
}
}
