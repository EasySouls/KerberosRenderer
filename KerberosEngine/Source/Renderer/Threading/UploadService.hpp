#pragma once

#include "TransferStream.hpp"
#include "StagingRing.hpp"
#include "Core/Core.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <stop_token>
#include <mutex>
#include <thread>
#include <atomic>

namespace Kerberos {

class UploadService final
{
public:
    using Job = std::move_only_function<void(TransferStream&)>;
    
    static UploadService& Get();
    
    ~UploadService();
    
    /**
     * Starts the service.
     * @return false, when there is no separate transfer queue.
     */
    bool Start();
    void Stop();
    void Enqueue(Job job);
    
    [[nodiscard]] bool IsRunning() const;
    
private:
    void Run(const std::stop_token& stopToken);
    
private:
    std::jthread m_Worker;
    std::mutex m_Mutex;
    std::condition_variable_any m_Wake;
    std::deque<Job> m_Jobs;
    std::atomic<bool> m_Running{ false };
    
    StagingRing m_StagingRing;
    Owner<TransferStream> m_Stream;
};

}