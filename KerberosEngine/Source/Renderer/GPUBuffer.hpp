#pragma once

#include "Vulkan.hpp"
#include "VMA/VMA.hpp"

#include <cstdint>
#include <string_view>

namespace Kerberos {

class VirtualBufferSlab;

struct GPUAddressRange
{
    vk::DeviceAddress Address = 0;
    vk::DeviceSize Offset = 0;
    vk::DeviceSize Size = 0;
    
    [[nodiscard]] bool IsValid() const
    {
        return Address != 0 && Size != 0;
    }

    [[nodiscard]] bool Contains(const GPUAddressRange& other) const
    {
        return Address <= other.Address && (Address + Size) >= (other.Address + other.Size);
    }
};

enum class BufferClass : std::uint8_t
{
    VertexIndex,    // Vertex | Index | Transfer_Dst
    Storage,        // Storage | Transfer_Dst | Transfer_Src, device local
    StorageHost,    // Storage | Transfer_Dst | Transfer_Src, host visible
    Uniform,        // Uniform, host visible
    Staging,        // Transfer_Src, host visible
    Count
};

inline std::string_view ToString(const BufferClass bufferClass)
{
    switch (bufferClass)
    {
        case BufferClass::VertexIndex: return "VertexIndex";
        case BufferClass::Storage: return "Storage";
        case BufferClass::StorageHost: return "StorageHost";
        case BufferClass::Uniform: return "Uniform";
        case BufferClass::Staging: return "Staging";
        case BufferClass::Count:
        default:
        return "Unknown";
    }
}

enum class BufferLifetime : std::uint8_t
{
    Persistent,     // Released explicitly, retired through the reclaimer 
    Transient       // Bump-allocated per frame slot, reset when slot completes
};

struct GPUBuffer
{
    vk::Buffer Buffer = nullptr;
    vk::DeviceSize Offset = 0;
    vk::DeviceSize Size = 0;
    GPUAddressRange Range{};
    VirtualBufferSlab* Owner = nullptr;
    VmaVirtualAllocation VirtualAllocation = nullptr;
#ifdef KBR_DEBUG
    const char* DebugName = nullptr;
#endif

    [[nodiscard]] bool IsValid() const { return Buffer != nullptr && Size != 0; }
    [[nodiscard]] vk::DeviceAddress Address() const { return Range.Address; }
};

}