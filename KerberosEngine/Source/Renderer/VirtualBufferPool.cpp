#include "VirtualBufferPool.hpp"

#include "VirtualBufferSlab.hpp"
#include "DeferredReclaimer.hpp"
#include "VulkanQueue.hpp"
#include "Core/ByteLiterals.hpp"
#include "VulkanContext.hpp"

#include <algorithm>
#include <format>
#include <sstream>

import Kerberos;

namespace Kerberos {

VirtualBufferPool::~VirtualBufferPool()
{
    Shutdown();
}

void VirtualBufferPool::Initialize(VulkanContext& context, DeferredReclaimer& reclaimer, const uint32_t frameSlotCount)
{
    m_Allocator = context.GetAllocator().get();
    m_Device = context.GetDevice();
    m_Reclaimer = &reclaimer;
    m_FrameSlotCount = frameSlotCount;
    
    const vk::PhysicalDeviceLimits& limits = context.GetProperties().properties.limits;
    
    m_StorageAlignment = std::max(vk::DeviceSize{ 16 },
                                    vk::DeviceSize{ limits.minStorageBufferOffsetAlignment });
    m_UniformAlignment = std::max(vk::DeviceSize{ 16 },
                                    vk::DeviceSize{ limits.minUniformBufferOffsetAlignment });
    
    const VulkanContext::QueueSelection& selection = context.GetQueueSelection();
    if (selection.SeparateTransfer)
    {
        // Shared slabs must be concurrent, ownership is per buffer, not per range.
        m_SharingMode = vk::SharingMode::eConcurrent;
        m_SharingFamilies = { selection.Graphics.FamilyIndex, selection.Transfer.FamilyIndex };
    }
    else
    {
        m_SharingMode = vk::SharingMode::eExclusive;
        m_SharingFamilies = { selection.Graphics.FamilyIndex };
    }
    
    const bool rayTracing = context.IsExtensionActive(vk::KHRAccelerationStructureExtensionName);
    const vk::BufferUsageFlags asInput = rayTracing
        ? vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR
        : vk::BufferUsageFlags{};
    
    Configure(BufferClass::VertexIndex, vk::BufferUsageFlagBits::eVertexBuffer |
                                        vk::BufferUsageFlagBits::eIndexBuffer |
                                        vk::BufferUsageFlagBits::eTransferDst |
                                        vk::BufferUsageFlagBits::eShaderDeviceAddress | asInput,
                                        256_MiB, false);
    Configure(BufferClass::Storage, vk::BufferUsageFlagBits::eStorageBuffer |
                                    vk::BufferUsageFlagBits::eTransferDst |
                                    vk::BufferUsageFlagBits::eTransferSrc |
                                    vk::BufferUsageFlagBits::eShaderDeviceAddress | asInput,
                                    256_MiB, false);
    Configure(BufferClass::StorageHost, vk::BufferUsageFlagBits::eStorageBuffer |
                                        vk::BufferUsageFlagBits::eTransferDst |
                                        vk::BufferUsageFlagBits::eTransferSrc |
                                        vk::BufferUsageFlagBits::eShaderDeviceAddress,
                                        64_MiB, true);
    Configure(BufferClass::Uniform, vk::BufferUsageFlagBits::eUniformBuffer |
                                    vk::BufferUsageFlagBits::eShaderDeviceAddress,
                                    16_MiB, true);
    Configure(BufferClass::Staging, 
        vk::BufferUsageFlagBits::eTransferSrc,
        64_MiB, true);
    
    for (ClassState& state : m_ClassStates)
    {
        state.TransientSlabsPerFrameSlot.resize(m_FrameSlotCount);
    }
}

void VirtualBufferPool::Shutdown()
{
    std::scoped_lock lock{ m_Mutex };

    for (ClassState& state : m_ClassStates)
    {
        state.PersistentSlabs.clear();
        for (auto& slabs : state.TransientSlabsPerFrameSlot)
        {
            slabs.clear();
        }
    }
}

std::optional<GPUBuffer> VirtualBufferPool::Allocate(
    const BufferClass bufferClass,
    const BufferLifetime lifetime,
    const vk::DeviceSize size,
    const uint32_t frameSlot)
{
    std::scoped_lock lock{ m_Mutex };
    
    if (lifetime == BufferLifetime::Transient && frameSlot >= m_FrameSlotCount)
    {
        return std::nullopt;
    }
    
    ClassState& state = m_ClassStates[static_cast<std::size_t>(bufferClass)];
    const vk::DeviceSize alignment = AlignmentFor(bufferClass);
    
    std::vector<Owner<VirtualBufferSlab>>& slabs = lifetime == BufferLifetime::Transient
        ? state.TransientSlabsPerFrameSlot[frameSlot]
        : state.PersistentSlabs;
    
    for (const auto& slab : slabs)
    {
        if (const auto slice = slab->Allocate(size, alignment))
            return MakeBuffer(*slab, *slice);
    }
    
    auto slab = CreateOwner<VirtualBufferSlab>();
    const vk::DeviceSize capacity = std::max(state.DefaultCapacity, size + alignment);
    if (!slab->Create(m_Allocator, m_Device, capacity, state.Usage, m_SharingMode, 
        m_SharingFamilies, lifetime, state.HostVisible))
    {
        return std::nullopt;
    }
    
    VulkanContext::Get().SetObjectDebugName(slab->Handle(),
    std::format("{} Slab {} ({} MiB)",
                ToString(bufferClass),
                slabs.size() + 1,
                capacity / (1024 * 1024)));
    
    // TODO: Name GPUBuffers when in a debug build

    const auto slice = slab->Allocate(size, alignment);
    if (!slice)
    {
        return std::nullopt;
    }
    slabs.push_back(std::move(slab));
    return MakeBuffer(*slabs.back(), *slice);
}

void VirtualBufferPool::Release(const GPUBuffer& buffer, const uint64_t retireValue) const
{
    if (!buffer.IsValid() || buffer.Owner == nullptr)
    {
        return;
    }
    
    VirtualBufferSlab* slab = buffer.Owner;
    
    const VirtualBufferSlab::Slice slice{
        .Handle = buffer.VirtualAllocation,
        .Offset = buffer.Offset,
        .Size = buffer.Size
    };
    
    m_Reclaimer->Enqueue(QueueRole::Graphics, retireValue,
        [this, slab, slice] 
        {
            std::scoped_lock lock{ m_Mutex };
            slab->Free(slice);
        });
}

void VirtualBufferPool::BeginFrameSlot(const uint32_t frameSlot)
{
    std::scoped_lock lock{ m_Mutex };
    
    for (ClassState& state : m_ClassStates)
    {
        if (frameSlot >= state.TransientSlabsPerFrameSlot.size())
            continue;
        
        if (state.TransientSlabsPerFrameSlot[frameSlot].empty())
            continue;
        
        for (const auto& slab : state.TransientSlabsPerFrameSlot[frameSlot])
        {
            slab->Reset();
        }
    }
}

void* VirtualBufferPool::Map(const GPUBuffer& buffer)
{
    KBRAssert(buffer.Owner != nullptr && buffer.Owner->IsHostVisible(),
              "Map() requires a host-visible pool slice");
    return static_cast<std::byte*>(buffer.Owner->MappedData()) + buffer.Offset;
}

void VirtualBufferPool::Flush(const GPUBuffer& buffer, const vk::DeviceSize offset, const vk::DeviceSize size)
{
    KBRAssert(buffer.Owner != nullptr, "Flush() requires a valid buffer");
    buffer.Owner->Flush(buffer.Offset + offset, size);
}

vk::DeviceSize VirtualBufferPool::AlignmentFor(const BufferClass bufferClass) const
{
    switch (bufferClass)
    {
        case BufferClass::VertexIndex:
            // bindVertexBuffers offsets must be a multiple of the attribute
            // component size, 16 covers every format the renderer uses.
            return 16;
        case BufferClass::Storage:
        case BufferClass::StorageHost:
            return m_StorageAlignment;
        case BufferClass::Uniform:
            return m_UniformAlignment;
        case BufferClass::Staging:
            return 16;
        default:
            KBRAssert("Unknown buffer class");
            return 16;
    }
}

std::string VirtualBufferPool::BuildStatsString() const
{
    static constexpr std::array<const char*, static_cast<std::size_t>(BufferClass::Count)> classNames{
        "VertexIndex", "Storage", "StorageHost", "Uniform", "Staging"
    };

    std::scoped_lock lock{ m_Mutex };

    std::stringstream ss;
    for (std::size_t classIndex = 0; classIndex < m_ClassStates.size(); ++classIndex)
    {
        const ClassState& state = m_ClassStates[classIndex];
        ss << classNames[classIndex] << "\n";
        ss << "  Persistent slabs: " << state.PersistentSlabs.size() << "\n";

        const auto appendSlab = [this, &ss](const VirtualBufferSlab& slab)
        {
            char* stats = nullptr;
            vmaBuildVirtualBlockStatsString(slab.Block(), &stats, VK_TRUE);

            ss << "    capacity " << slab.Capacity()
               << ", used " << slab.Used()
               << ", base " << std::format("{:#x}", slab.BaseAddress()) << "\n";
            if (stats != nullptr)
            {
                ss << "    " << stats << "\n";
                vmaFreeStatsString(m_Allocator, stats);
            }
        };

        for (const auto& slab : state.PersistentSlabs)
        {
            appendSlab(*slab);
        }

        for (std::size_t slot = 0; slot < state.TransientSlabsPerFrameSlot.size(); ++slot)
        {
            ss << "  Transient slot " << slot << ": "
               << state.TransientSlabsPerFrameSlot[slot].size() << " slabs\n";
            for (const auto& slab : state.TransientSlabsPerFrameSlot[slot])
            {
                appendSlab(*slab);
            }
        }
    }
    return ss.str();
}

void VirtualBufferPool::Configure(
    BufferClass bufferClass,
    const vk::BufferUsageFlags usage,
    const vk::DeviceSize defaultCapacity,
    const bool hostVisible)
{
    m_ClassStates[static_cast<std::size_t>(bufferClass)] = ClassState{
        .PersistentSlabs = {},
        .TransientSlabsPerFrameSlot = {},
        .DefaultCapacity = defaultCapacity,
        .Usage = usage,
        .HostVisible = hostVisible
    };
}

GPUBuffer VirtualBufferPool::MakeBuffer(VirtualBufferSlab& slab, const VirtualBufferSlab::Slice& slice)
{
    return GPUBuffer{
        .Buffer = slab.Handle(),
        .Offset = slice.Offset,
        .Size = slice.Size,
        .Range = GPUAddressRange{
            .Address = slab.BaseAddress() + slice.Offset,
            .Offset = slice.Offset,
            .Size = slice.Size
        },
        .Owner = &slab,
        .VirtualAllocation = slice.Handle
    };
}

}