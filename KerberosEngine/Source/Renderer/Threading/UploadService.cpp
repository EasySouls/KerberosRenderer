#include "UploadService.hpp"

#include "VulkanContext.hpp"
#include "Core/ByteLiterals.hpp"

import Kerberos;

namespace Kerberos {


UploadService& UploadService::Get()
{
    static UploadService instance;
    return instance;
}

UploadService::~UploadService()
{
    Stop();
}

bool UploadService::Start()
{
    if (m_Worker.joinable())
        return true;
    
    auto& context = VulkanContext::Get();
    
    if (!m_StagingRing.Initialize(context, 128_MiB, 8))
    {
        Log::CoreWarn("Upload service disabled: no separate transfer queue.");
        return false;
    }
    
    m_Stream = CreateOwner<TransferStream>(context, m_StagingRing);
    m_Running.store(true, std::memory_order_release);
    m_Worker = std::jthread([this](const std::stop_token& token) { Run(token); });
    return true;
}

void UploadService::Stop()
{
    m_Worker.request_stop();
    m_Wake.notify_all();
    if (m_Worker.joinable()) 
        m_Worker.join();
    m_Running.store(false, std::memory_order_release);
    m_Stream.reset();
    m_StagingRing.Shutdown();
}

void UploadService::Enqueue(Job job)
{
    {
        std::scoped_lock lock{ m_Mutex };
        m_Jobs.push_back(std::move(job));
    }
    m_Wake.notify_one();
}

bool UploadService::IsRunning() const
{
    return m_Running.load(std::memory_order_acquire);
}

void UploadService::Run(const std::stop_token& stopToken)
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock lock{ m_Mutex };
            m_Wake.wait(lock, stopToken, [this] { return !m_Jobs.empty(); });
            if (m_Jobs.empty())
            {
                if (stopToken.stop_requested())
                    return;
                
                continue;
            }
            job = std::move(m_Jobs.front());
            m_Jobs.pop_front();
        }
        
        try
        {
            m_Stream->Begin();
            job(*m_Stream);
            std::ignore = m_Stream->Submit();
        }
        catch (const std::exception& e)
        {
            Log::CoreError("Upload job failed: {}", e.what());
            m_Stream->Abort();
        }
    }
}

}