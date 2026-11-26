#pragma once

#include "Automation/Json.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace Kerberos::Automation {

using CommandHandler = std::function<Json(const Json&)>;
using MainThreadExecutor = std::function<void(std::function<void()>)>;

/// Line-delimited JSON command server bound to the IPv4 loopback
/// interface. Commands are executed on the application's main thread
/// through the supplied executor, so handlers may touch editor and Vulkan
/// state safely.
class RemoteControlServer
{
public:
    RemoteControlServer(uint16_t port, std::filesystem::path portFile, MainThreadExecutor executor);
    ~RemoteControlServer();

    RemoteControlServer(const RemoteControlServer&) = delete;
    RemoteControlServer& operator=(const RemoteControlServer&) = delete;

    void RegisterCommand(std::string name, std::string description, CommandHandler handler) const;

    bool Start() const;
    void Stop() const;

    [[nodiscard]] bool IsRunning() const;
    [[nodiscard]] uint16_t GetPort() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};

}
