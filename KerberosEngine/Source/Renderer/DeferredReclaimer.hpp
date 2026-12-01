#pragma once 

#include "Renderer/VulkanQueue.hpp"

#include <functional>
#include <mutex>
#include <vector>

namespace Kerberos {

class VulkanContext;

class DeferredReclaimer final
{
public:
    using ReleaseFunction = std::move_only_function<void()>;
    
    void Enqueue(QueueRole retireOnQueue, uint64_t value, ReleaseFunction&& releaseFunc);
    
    void Collect(const VulkanContext& context);
    
    void Flush();
    
    [[nodiscard]] size_t PendingCount() const;
    
private:
    struct Entry
    {
        QueueRole Queue = QueueRole::Graphics;
        uint64_t Value = 0;
        ReleaseFunction Release;
    };
    
    std::vector<Entry> m_Entries;
    mutable std::mutex m_Mutex;
};

}