#include "Automation/RemoteControlServer.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <exception>
#include <format>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef KBR_PLATFORM_WINDOWS
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <winsock2.h>
    #include <ws2tcpip.h>
    #include <windows.h>
    using SocketHandle = SOCKET;
    constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
    using ProcessId = DWORD;
static ProcessId GetCurrentProcessIdValue() { return GetCurrentProcessId(); }
#else
    #include <arpa/inet.h>
    #include <netinet/in.h>
    #include <sys/socket.h>
    #include <unistd.h>
    using SocketHandle = int;
    constexpr SocketHandle kInvalidSocket = -1;
    using ProcessId = pid_t;
    ProcessId GetCurrentProcessIdValue() { return getpid(); }
#endif

import Kerberos;

namespace Kerberos::Automation {

namespace {

constexpr size_t kMaximumRequestBytes = 1024 * 1024;

void CloseSocket(const SocketHandle socket)
{
    if (socket == kInvalidSocket)
        return;

#ifdef KBR_PLATFORM_WINDOWS
    shutdown(socket, SD_BOTH);
    closesocket(socket);
#else
    shutdown(socket, SHUT_RDWR);
    close(socket);
#endif
}

bool SendAll(const SocketHandle socket, const std::string& payload)
{
    size_t offset = 0;
    while (offset < payload.size())
    {
        const int remaining = static_cast<int>(payload.size() - offset);
        const int sent = send(socket, payload.data() + offset, remaining, 0);
        if (sent <= 0)
            return false;
        offset += static_cast<size_t>(sent);
    }
    return true;
}

Json MakeError(const Json& id, const std::string_view message)
{
    return Json{
        { "id", id },
        { "ok", false },
        { "error", std::string(message) },
    };
}

}

struct RemoteControlServer::Impl
{
    uint16_t RequestedPort = 0;
    std::filesystem::path PortFile;
    MainThreadExecutor Executor;

    std::atomic_bool Running{ false };
    SocketHandle ListenSocket = kInvalidSocket;
    uint16_t BoundPort = 0;
    std::thread AcceptThread;

    std::mutex ClientsMutex;
    std::vector<SocketHandle> Clients;
    std::vector<std::thread> ClientThreads;

    std::mutex CommandsMutex;
    std::map<std::string, std::pair<std::string, CommandHandler>, std::less<>> Commands;

    bool Start();
    void Stop();
    void AcceptLoop();
    void ClientLoop(SocketHandle client);
    void ExecuteRequest(const std::string& line, SocketHandle client);
    Json HandleRequest(const Json& request);
    void WritePortFile();
    void RemovePortFile() const;
};

bool RemoteControlServer::Impl::Start()
{
    if (Running.load())
        return true;

#ifdef KBR_PLATFORM_WINDOWS
    WSADATA wsaData{};
    const int startupResult = WSAStartup(MAKEWORD(2, 2), &wsaData);
    if (startupResult != 0)
    {
        Log::CoreError("Automation: WSAStartup failed with error {}", startupResult);
        return false;
    }
#endif

    ListenSocket = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ListenSocket == kInvalidSocket)
    {
        Log::CoreError("Automation: failed to create the control socket");
#ifdef KBR_PLATFORM_WINDOWS
        WSACleanup();
#endif
        return false;
    }

    constexpr int reuse = 1;
    setsockopt(ListenSocket, SOL_SOCKET, SO_REUSEADDR,
               reinterpret_cast<const char*>(&reuse), static_cast<int>(sizeof(reuse)));

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(RequestedPort);

    if (bind(ListenSocket, reinterpret_cast<const sockaddr*>(&address), static_cast<int>(sizeof(address))) != 0)
    {
        Log::CoreError("Automation: failed to bind to 127.0.0.1:{}", RequestedPort);
        CloseSocket(ListenSocket);
        ListenSocket = kInvalidSocket;
#ifdef KBR_PLATFORM_WINDOWS
        WSACleanup();
#endif
        return false;
    }

    if (listen(ListenSocket, SOMAXCONN) != 0)
    {
        Log::CoreError("Automation: failed to listen on the control socket");
        CloseSocket(ListenSocket);
        ListenSocket = kInvalidSocket;
#ifdef KBR_PLATFORM_WINDOWS
        WSACleanup();
#endif
        return false;
    }

    sockaddr_in boundAddress{};
#ifdef KBR_PLATFORM_WINDOWS
    int boundAddressLength = sizeof(boundAddress);
#else
    socklen_t boundAddressLength = sizeof(boundAddress);
#endif
    if (getsockname(ListenSocket, reinterpret_cast<sockaddr*>(&boundAddress), &boundAddressLength) == 0)
        BoundPort = ntohs(boundAddress.sin_port);
    else
        BoundPort = RequestedPort;

    Running.store(true);
    AcceptThread = std::thread([this]() { AcceptLoop(); });

    WritePortFile();
    Log::CoreInfo("Automation control server listening on 127.0.0.1:{}", BoundPort);
    return true;
}

void RemoteControlServer::Impl::Stop()
{
    if (!Running.exchange(false))
        return;

    if (ListenSocket != kInvalidSocket)
    {
        CloseSocket(ListenSocket);
        ListenSocket = kInvalidSocket;
    }

    if (AcceptThread.joinable())
        AcceptThread.join();

    {
        std::scoped_lock lock(ClientsMutex);
        for (const SocketHandle client : Clients)
            CloseSocket(client);
        Clients.clear();
    }

    for (std::thread& thread : ClientThreads)
    {
        if (thread.joinable())
            thread.join();
    }
    ClientThreads.clear();

    RemovePortFile();

#ifdef KBR_PLATFORM_WINDOWS
    WSACleanup();
#endif

    Log::CoreInfo("Automation control server stopped");
}

void RemoteControlServer::Impl::AcceptLoop()
{
    while (Running.load())
    {
        sockaddr_in clientAddress{};
#ifdef KBR_PLATFORM_WINDOWS
        int clientAddressLength = sizeof(clientAddress);
#else
        socklen_t clientAddressLength = sizeof(clientAddress);
#endif
        const SocketHandle client = accept(ListenSocket, reinterpret_cast<sockaddr*>(&clientAddress),
                                               &clientAddressLength);
        if (client == kInvalidSocket)
        {
            if (Running.load())
                Log::CoreWarn("Automation: accept failed");
            break;
        }

        {
            std::scoped_lock lock(ClientsMutex);
            Clients.push_back(client);
        }

        ClientThreads.emplace_back([this, client]() { ClientLoop(client); });
    }
}

void RemoteControlServer::Impl::ClientLoop(const SocketHandle client)
{
    std::string buffer;
    buffer.reserve(4096);
    std::array<char, 4096> receiveBuffer{};

    while (Running.load())
    {
        const int received = recv(client, receiveBuffer.data(), static_cast<int>(receiveBuffer.size()), 0);
        if (received <= 0)
            break;

        buffer.append(receiveBuffer.data(), static_cast<size_t>(received));
        if (buffer.size() > kMaximumRequestBytes)
        {
            SendAll(client, MakeError(nullptr, "Request exceeds the maximum line length").dump() + "\n");
            break;
        }

        size_t newline = 0;
        while ((newline = buffer.find('\n')) != std::string::npos)
        {
            std::string line = buffer.substr(0, newline);
            buffer.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r')
                line.pop_back();
            if (!line.empty())
                ExecuteRequest(line, client);
        }
    }

    {
        std::scoped_lock lock(ClientsMutex);
        std::erase(Clients, client);
    }
    CloseSocket(client);
}

void RemoteControlServer::Impl::ExecuteRequest(const std::string& line, const SocketHandle client)
{
    Json response;
    Json id = nullptr;

    try
    {
        const Json request = Json::parse(line);
        if (!request.is_object())
            throw std::runtime_error("Request must be a JSON object");

        if (request.contains("id"))
            id = request["id"];

        response = HandleRequest(request);
    }
    catch (const std::exception& exception)
    {
        response = MakeError(id, exception.what());
    }

    response["id"] = id;
    SendAll(client, response.dump() + "\n");
}

Json RemoteControlServer::Impl::HandleRequest(const Json& request)
{
    if (!request.contains("cmd") || !request["cmd"].is_string())
        throw std::runtime_error("Request must contain a string 'cmd' field");

    const std::string command = request["cmd"].get<std::string>();
    const Json args = request.contains("args") ? request["args"] : Json::object();

    if (command == "ping")
        return Json{ { "ok", true }, { "result", Json{ { "pong", true } } } };

    if (command == "help" || command == "commands.list")
    {
        Json commands = Json::array();
        {
            std::scoped_lock lock(CommandsMutex);
            for (const auto& [name, entry] : Commands)
            {
                commands.push_back(Json{
                    { "name", name },
                    { "description", entry.first },
                });
            }
        }
        commands.push_back(Json{ { "name", "help" }, { "description", "Lists the registered runtime commands." } });
        commands.push_back(Json{ { "name", "ping" }, { "description", "Returns a pong response." } });
        return Json{ { "ok", true }, { "result", commands } };
    }

    CommandHandler handler;
    {
        std::scoped_lock lock(CommandsMutex);
        const auto match = Commands.find(command);
        if (match == Commands.end())
            throw std::runtime_error(std::format("Unknown command '{}'", command));
        handler = match->second.second;
    }

    auto promise = std::make_shared<std::promise<Json>>();
    std::future<Json> future = promise->get_future();

    try
    {
        Executor([handler = std::move(handler), args, promise]() mutable
        {
            try
            {
                promise->set_value(handler(args));
            }
            catch (const std::exception&)
            {
                promise->set_exception(std::current_exception());
            }
            catch (...)
            {
                promise->set_exception(std::make_exception_ptr(
                    std::runtime_error("Automation command failed with an unknown exception")));
            }
        });
    }
    catch (const std::exception& exception)
    {
        throw std::runtime_error(std::format("Could not queue command '{}': {}", command, exception.what()));
    }

    while (Running.load())
    {
        if (future.wait_for(std::chrono::milliseconds(100)) == std::future_status::ready)
            return future.get();
    }

    throw std::runtime_error("Automation server is shutting down");
}

void RemoteControlServer::Impl::WritePortFile()
{
    if (PortFile.empty())
        return;

    std::error_code errorCode;
    if (PortFile.has_parent_path())
        std::filesystem::create_directories(PortFile.parent_path(), errorCode);

    const Json info{
        { "pid", static_cast<int64_t>(GetCurrentProcessIdValue()) },
        { "port", BoundPort },
        { "ready", true },
        { "build", 
#ifdef KBR_DEBUG
            "Debug"
#else
            "Release"
#endif
        },
        { "workingDirectory", std::filesystem::current_path().generic_string() },
        { "startedAt", std::format("{:%Y-%m-%dT%H:%M:%S}", std::chrono::floor<std::chrono::seconds>(
            std::chrono::system_clock::now())) },
    };

    std::ofstream file(PortFile);
    if (!file.is_open())
    {
        Log::CoreWarn("Automation: could not write port file '{}'", PortFile.string());
        return;
    }
    file << info.dump(2);
}

void RemoteControlServer::Impl::RemovePortFile() const
{
    if (PortFile.empty())
        return;

    std::error_code errorCode;
    std::filesystem::remove(PortFile, errorCode);
}

RemoteControlServer::RemoteControlServer(const uint16_t port,
                                         std::filesystem::path portFile,
                                         MainThreadExecutor executor)
    : m_Impl(std::make_unique<Impl>())
{
    m_Impl->RequestedPort = port;
    m_Impl->PortFile = std::move(portFile);
    m_Impl->Executor = std::move(executor);
}

RemoteControlServer::~RemoteControlServer()
{
    Stop();
}

void RemoteControlServer::RegisterCommand(std::string name,
                                          std::string description,
                                          CommandHandler handler) const
{
    std::scoped_lock lock(m_Impl->CommandsMutex);
    m_Impl->Commands.insert_or_assign(std::move(name),
                                      std::make_pair(std::move(description), std::move(handler)));
}

bool RemoteControlServer::Start() const
{
    return m_Impl->Start();
}

void RemoteControlServer::Stop() const
{
    m_Impl->Stop();
}

bool RemoteControlServer::IsRunning() const
{
    return m_Impl->Running.load();
}

uint16_t RemoteControlServer::GetPort() const
{
    return m_Impl->BoundPort;
}

}
