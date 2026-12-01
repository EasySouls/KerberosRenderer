#include "TaskPool.hpp"

#include <algorithm>

namespace Kerberos {

TaskPool::TaskPool(const uint32_t workerCount)
{
    const uint32_t count = workerCount == 0
        ? std::max(1u, std::thread::hardware_concurrency() - 1)
        : workerCount;

    m_Workers.reserve(count);
    for (uint32_t i = 0; i < count; ++i)
        m_Workers.emplace_back([this](const std::stop_token& token) { Run(token); });
}

TaskPool::~TaskPool()
{
    Stop();
}

TaskPool& TaskPool::Get()
{
    static TaskPool instance{ 0 };
    return instance;
}

void TaskPool::Submit(PoolTask task)
{
    {
        std::scoped_lock lock{ m_Mutex };
        m_Tasks.push_back(std::move(task));
    }
    m_Wake.notify_one();
}

void TaskPool::WaitIdle()
{
    std::unique_lock lock{ m_Mutex };
    m_Idle.wait(lock, [this] { return m_Tasks.empty() && m_ActiveTasks == 0; });
}

void TaskPool::Stop()
{
    {
        std::scoped_lock lock{ m_Mutex };
        m_Stopping = true;
    }

    for (auto& worker : m_Workers)
    {
        worker.request_stop();
    }
    m_Wake.notify_all();
    m_Workers.clear();

    {
        std::scoped_lock lock{ m_Mutex };
        m_Stopping = false;
    }
}

void TaskPool::Run(const std::stop_token& stopToken)
{
    for (;;)
    {
        PoolTask task;
        {
            std::unique_lock lock{ m_Mutex };
            m_Wake.wait(lock, stopToken, [this] { return !m_Tasks.empty(); });

            if (m_Tasks.empty())
            {
                if (stopToken.stop_requested()) return;
                continue;
            }

            task = std::move(m_Tasks.front());
            m_Tasks.pop_front();
            ++m_ActiveTasks;
        }

        try
        {
            task();
        }
        catch (...)
        {
            // A task is responsible for delivering its own exception through a
            // promise, an escaping exception must not terminate the worker.
        }

        {
            std::scoped_lock lock{ m_Mutex };
            --m_ActiveTasks;
        }
        m_Idle.notify_all();
    }
}

}
