#pragma once

#include "Vulkan.hpp"
#include "PendingOwnershipTransfers.hpp"

#include <cstddef>
#include <functional>
#include <span>
#include <utility>
#include <vector>

namespace Kerberos {

struct GPUBuffer;
class StagingRing;

class VulkanContext;

class TransferStream final
{
public:
    TransferStream(VulkanContext& context, StagingRing& stagingRing);
    ~TransferStream() = default;
    
    TransferStream(const TransferStream& other) = delete;
    TransferStream(TransferStream&& other) noexcept = default;
    TransferStream& operator=(const TransferStream& other) = delete;
    TransferStream& operator=(TransferStream&& other) noexcept = delete;
    
    /**
     * Resets the transfer family command pool and begins a recording batch.
     */
    void Begin();
    
    void Upload(const GPUBuffer& destination, 
                vk::DeviceSize destinationOffset, 
                std::span<const std::byte> data, 
                vk::PipelineStageFlags2 dstStage, 
                vk::AccessFlags2 dstAccess);
    
    struct ImageUploadRegion
    {
        std::span<const std::byte> Data;
        vk::ImageSubresourceLayers Subresource;
        vk::Offset3D Offset;
        vk::Extent3D Extent;
    };
    
    void UploadImage(const vk::Image& destination, 
                     vk::ImageLayout finalLayout,
                     vk::PipelineStageFlags2 dstStage,
                     vk::AccessFlags2 dstAccess,
                     std::span<const ImageUploadRegion> regions);
    
    /**
     * Records QFOT release(s) and the final layout for an image that
     * is created by this batch and handed to graphics.
     */
    void ReleaseToGraphics(const vk::Image& image, const vk::ImageSubresourceRange& range, vk::ImageLayout currentLayout);

    /**
     * Invoked by Submit() after the timeline value has been stamped onto every
     * pending acquire and pushed. Use it to publish completion to the main
     * thread without racing the acquire records.
     */
    void OnSubmitted(std::move_only_function<void()> callback);

    /**
     * Ends a recording batch without submitting it. Called by UploadService
     * when a job throws mid-batch.
     */
    void Abort();

    [[nodiscard]] uint64_t Submit();
    
private:
    static constexpr std::size_t CommandBufferRingSize = 4;

    [[nodiscard]] vk::raii::CommandBuffer& CurrentCommandBuffer();

    VulkanContext& m_Context;
    StagingRing& m_StagingRing;
    vk::raii::CommandPool m_Pool = nullptr; 
    std::vector<vk::raii::CommandBuffer> m_CommandBuffers;
    std::vector<uint64_t> m_CommandBufferValues;
    std::size_t m_CommandBufferIndex = 0;
    std::vector<PendingBufferAcquire> m_BufferAcquires;
    std::vector<PendingImageAcquire> m_ImageAcquires;
    std::move_only_function<void()> m_OnSubmitted;
    bool m_Recording = false;
};

}