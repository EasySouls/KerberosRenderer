#pragma once

#include "Core/Core.hpp"
#include "GPUBuffer.hpp"
#include "VirtualBufferSlab.hpp"

#include <optional>
#include <string>
#include <vector>
#include <array>
#include <mutex>

namespace Kerberos {

class DeferredReclaimer;
class VulkanContext;

/**
 * The pool owns slabs per class and per lifetime.
 * Growth appends a new slab, it never relocates.
 */
class VirtualBufferPool final
{
public:
    VirtualBufferPool() = default;
    ~VirtualBufferPool();
    
    void Initialize(VulkanContext& context, DeferredReclaimer& reclaimer, uint32_t frameSlotCount);
    void Shutdown();
    
    [[nodiscard]] std::optional<GPUBuffer> Allocate(BufferClass bufferClass, 
                                                    BufferLifetime lifetime, 
                                                    vk::DeviceSize size, 
                                                    uint32_t frameSlot = 0);
    
    
    /**
     * Persistent buffers only. Transient buffers are released by BeginFrameSlot(). 
     */
    void Release(const GPUBuffer& buffer, uint64_t retireValue) const;
    
    /**
     * Resets every transient slab belonging to the slot.
     * Call it only after frame has waited on VulkanContext::m_FramePendingValues[frameSlot].
     */
    void BeginFrameSlot(uint32_t frameSlot);
    
    [[nodiscard]] static void* Map(const GPUBuffer& buffer);
    static void Flush(const GPUBuffer& buffer, vk::DeviceSize offset, vk::DeviceSize size);
    
    [[nodiscard]] vk::DeviceSize AlignmentFor(BufferClass bufferClass) const;
    
    [[nodiscard]] std::string BuildStatsString() const;
    
private:
    struct ClassState
    {
        std::vector<Owner<VirtualBufferSlab>> PersistentSlabs;
        std::vector<std::vector<Owner<VirtualBufferSlab>>> TransientSlabsPerFrameSlot;
        
        vk::DeviceSize DefaultCapacity = 0;
        vk::BufferUsageFlags Usage{};
        bool HostVisible = false;
    };
    
    void Configure(BufferClass bufferClass, vk::BufferUsageFlags usage, vk::DeviceSize defaultCapacity, bool hostVisible);

    static GPUBuffer MakeBuffer(VirtualBufferSlab& slab, const VirtualBufferSlab::Slice& slice);
    
private:
    std::array<ClassState, static_cast<size_t>(BufferClass::Count)> m_ClassStates;
    VmaAllocator m_Allocator = nullptr;
    vk::Device m_Device = nullptr;
    vk::SharingMode m_SharingMode = vk::SharingMode::eExclusive;
    std::vector<uint32_t> m_SharingFamilies;
    DeferredReclaimer* m_Reclaimer = nullptr;
    mutable std::mutex m_Mutex;
    
    vk::DeviceSize m_UniformAlignment = 0;
    vk::DeviceSize m_StorageAlignment = 0;
    uint32_t m_FrameSlotCount = 0;
};

}