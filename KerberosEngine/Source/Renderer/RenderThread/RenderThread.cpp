#include "RenderThread.hpp"

#include <future>
#include <memory>
#include <utility>

import Kerberos;

namespace Kerberos {

RenderThread* RenderThread::s_Instance = nullptr;

RenderThread::RenderThread(VulkanContext& context, RenderPacketRing& packetRing)
    : m_Context(context), m_PacketRing(packetRing)
{
}

RenderThread::~RenderThread()
{
    try
    {
        Stop();
    }
    catch (const std::exception& e)
    {
        Log::CoreError("Render thread shutdown failed: {}", e.what());
    }
}

void RenderThread::Start()
{
    KBRAssert(!m_Thread.joinable(), "Render thread is already running");
    KBRAssert(s_Instance == nullptr, "Another RenderThread instance is already active");

    s_Instance = this;
    m_Thread = std::jthread([this](const std::stop_token& stopToken) { Run(stopToken); });
}

void RenderThread::Stop()
{
    if (!m_Thread.joinable())
        return;

    m_Thread.request_stop();
    m_PacketRing.Abort();
    m_CommandWake.notify_all();

    m_Thread.join();

    if (s_Instance == this)
        s_Instance = nullptr;

    RethrowIfFailed();
}

void RenderThread::NotifyPacketPublished() const
{
    m_PacketRing.NotifyPublished();
}

bool RenderThread::IsCurrentThread() const
{
    return std::this_thread::get_id() == m_ThreadID;
}

bool RenderThread::IsRenderThread()
{
    return s_Instance != nullptr && s_Instance->IsCurrentThread();
}

void RenderThread::RethrowIfFailed()
{
    std::exception_ptr exception;
    {
        std::scoped_lock lock{ m_ExceptionMutex };
        exception = m_Exception;
        m_Exception = nullptr;
    }

    if (exception)
        std::rethrow_exception(exception);
}

void RenderThread::Post(Command command)
{
    {
        std::scoped_lock lock{ m_CommandMutex };
        m_Commands.push_back(std::move(command));
        m_HasCommands.store(true, std::memory_order_release);
    }

    m_PacketRing.Wake();
    m_CommandWake.notify_all();
}

void RenderThread::PostAndWait(Command command)
{
    if (IsCurrentThread())
    {
        command();
        return;
    }

    auto promise = std::make_shared<std::promise<void>>();
    std::future<void> future = promise->get_future();

    Post([promise, command = std::move(command)]() mutable
    {
        try
        {
            command();
            promise->set_value();
        }
        catch (...)
        {
            promise->set_exception(std::current_exception());
        }
    });

    future.get();
}

void RenderThread::Run(const std::stop_token& stopToken)
{
    m_ThreadID = std::this_thread::get_id();

    try
    {
        for (;;)
        {
            DrainCommands();

            bool wokeForCommand = false;
            const RenderPacket* packet = m_PacketRing.Acquire(stopToken, &wokeForCommand);
            if (packet == nullptr)
            {
                if (wokeForCommand)
                    continue;
                break;
            }

            m_Context.RecordSceneCommandBuffer(*packet);
            m_Context.SubmitScene(*packet);
            m_PacketRing.MarkRecorded(packet->FrameSlot);
        }

        DrainCommands();
    }
    catch (...)
    {
        {
            std::scoped_lock lock{ m_ExceptionMutex };
            m_Exception = std::current_exception();
        }

        m_PacketRing.Abort();
        Log::CoreError("Render thread stopped after an exception");
    }
}

void RenderThread::DrainCommands()
{
    std::deque<Command> commands;
    {
        std::scoped_lock lock{ m_CommandMutex };
        commands.swap(m_Commands);
        m_HasCommands.store(false, std::memory_order_release);
    }

    for (Command& command : commands)
    {
        command();
    }
}

}
