#include "DeferredReclaimer.hpp"

#include "VulkanContext.hpp"

#include <array>

namespace Kerberos {

void DeferredReclaimer::Enqueue(const QueueRole retireOnQueue, const uint64_t value, ReleaseFunction&& releaseFunc)
{
    std::scoped_lock lock{ m_Mutex };
    
    m_Entries.push_back(Entry{
        .Queue = retireOnQueue,
        .Value = value,
        .Release = std::move(releaseFunc)
    });
}

void DeferredReclaimer::Collect(const VulkanContext& context)
{
    std::array<uint64_t, QueueRoleCount> completed{};
    for (const QueueRole role : { QueueRole::Graphics, QueueRole::Compute, QueueRole::Transfer })
    {
        const VulkanQueue& queue = context.GetQueue(role);
        if (queue.IsValid())
        {
            completed[static_cast<std::size_t>(role)] = queue.CompletedValue();
        }
    }
    
    std::vector<Entry> ready;
    {
        std::scoped_lock lock{ m_Mutex };
        std::erase_if(m_Entries, [&](Entry& entry)
        {
            if (completed[static_cast<std::size_t>(entry.Queue)] < entry.Value)
            {
                return false;
            }
            
            ready.push_back(std::move(entry));
            return true;
        });
    }
    
    for (Entry& entry : ready)
    {
        entry.Release();
    }
}

void DeferredReclaimer::Flush()
{
    std::vector<Entry> ready;
    {
        std::scoped_lock lock{ m_Mutex };
        ready = std::move(m_Entries);
        m_Entries.clear();
    }
    
    for (Entry& entry : ready)
    {
        entry.Release();
    }
}

size_t DeferredReclaimer::PendingCount() const
{
    std::scoped_lock lock{ m_Mutex };
    
    return m_Entries.size();
}

}