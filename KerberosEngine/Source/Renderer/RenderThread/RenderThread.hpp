#pragma once

#include "RenderPacketRing.hpp"
#include "VulkanContext.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>

namespace Kerberos {

class RenderThread
{
public:
    RenderThread(VulkanContext& context, RenderPacketRing& packetRing);
    ~RenderThread();

    RenderThread(const RenderThread&) = delete;
    RenderThread& operator=(const RenderThread&) = delete;

    void Start();
    void Stop();

    /// Main thread: wakes the render thread after a packet is published.
    void NotifyPacketPublished() const;

    [[nodiscard]] bool IsCurrentThread() const;
    static bool IsRenderThread();
    static RenderThread* TryGet() { return s_Instance; }

    [[nodiscard]] std::stop_token GetStopToken() const { return m_Thread.get_stop_token(); }

    /// Rethrows an exception captured by the render thread, if any.
    void RethrowIfFailed();

    using Command = std::move_only_function<void()>;
    void Post(Command command);
    void PostAndWait(Command command);

private:
    void Run(const std::stop_token& stopToken);
    void DrainCommands();

private:
    VulkanContext& m_Context;
    RenderPacketRing& m_PacketRing;

    std::jthread m_Thread;
    std::thread::id m_ThreadID;

    std::mutex m_CommandMutex;
    std::condition_variable_any m_CommandWake;
    std::deque<Command> m_Commands;
    std::atomic<bool> m_HasCommands{ false };

    std::exception_ptr m_Exception;
    std::mutex m_ExceptionMutex;

    static RenderThread* s_Instance;
};

}
