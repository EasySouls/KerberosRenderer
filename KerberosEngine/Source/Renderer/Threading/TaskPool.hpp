#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace Kerberos {

class TaskPool final
{
public:
    using PoolTask = std::move_only_function<void()>;
    
    explicit TaskPool(uint32_t workerCount);
    ~TaskPool();
    
    TaskPool(const TaskPool& other) = delete;
    TaskPool(TaskPool&& other) noexcept = delete;
    TaskPool& operator=(const TaskPool& other) = delete;
    TaskPool& operator=(TaskPool&& other) noexcept = delete;
    
    /// Process-wide pool used for asset parsing/import work.
    [[nodiscard]] static TaskPool& Get();
    
    void Submit(PoolTask task);
    void WaitIdle();
    void Stop();
    
private:
    void Run(const std::stop_token& stopToken);
    
private:
    std::vector<std::jthread> m_Workers;
    std::mutex m_Mutex;
    std::condition_variable_any m_Wake;
    std::condition_variable_any m_Idle;
    std::deque<PoolTask> m_Tasks;
    uint32_t m_ActiveTasks = 0;
    bool m_Stopping = false;
};

}