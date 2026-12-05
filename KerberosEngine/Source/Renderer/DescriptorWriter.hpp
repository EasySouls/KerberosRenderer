#pragma once

#include "ShaderResourceSet.hpp"
#include "Vulkan.hpp"

#include <deque>
#include <vector>

namespace Kerberos {
class DescriptorWriter
{
public:
    DescriptorWriter(const vk::raii::DescriptorSetLayout& layout, ShaderResourceSet& set);

    void WriteStorageBuffer(uint32_t binding, const vk::Buffer& buffer, vk::DeviceSize size, vk::DeviceSize offset = 0,
                            uint32_t arrayElement = 0);
    void WriteUniformBuffer(uint32_t binding, const vk::Buffer& buffer, vk::DeviceSize size, vk::DeviceSize offset = 0,
                            uint32_t arrayElement = 0);
    /// Dynamic uniform buffers are not representable in descriptor buffers, so
    /// the set must use the traditional backend.
    void WriteDynamicUniformBuffer(uint32_t binding, const vk::Buffer& buffer, vk::DeviceSize size,
                                   vk::DeviceSize offset = 0, uint32_t arrayElement = 0);
    void WriteSampledImage(uint32_t binding,
                           const vk::ImageView& imageView,
                           vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal,
                           uint32_t arrayElement = 0);
    void WriteStorageImage(uint32_t binding,
                           const vk::ImageView& imageView,
                           vk::ImageLayout layout = vk::ImageLayout::eGeneral,
                           uint32_t arrayElement = 0);
    void WriteSampler(uint32_t binding, const vk::Sampler& sampler, uint32_t arrayElement = 0);
    void WriteCombinedImageSampler(uint32_t binding,
                                   const vk::ImageView& imageView,
                                   const vk::Sampler& sampler,
                                   vk::ImageLayout layout = vk::ImageLayout::eShaderReadOnlyOptimal,
                                   uint32_t arrayElement = 0);
    void WriteCombinedImageSampler(uint32_t binding, const vk::DescriptorImageInfo& imageInfo,
                                   uint32_t arrayElement = 0);
    void WriteAccelerationStructure(uint32_t binding, const vk::AccelerationStructureKHR& accelerationStructure,
                                    uint32_t arrayElement = 0);

    void Flush();

private:
    [[nodiscard]] vk::DeviceSize DescriptorBufferOffset(uint32_t binding, uint32_t arrayElement,
                                                        vk::DeviceSize descriptorSize) const;

    bool m_UseDescriptorBuffers = false;
    const vk::raii::DescriptorSetLayout* m_Layout = nullptr;
    ShaderResourceSet* m_Set = nullptr;
    vk::PhysicalDeviceDescriptorBufferPropertiesEXT m_DescProps{};

    std::deque<vk::DescriptorBufferInfo> m_BufferInfos;
    std::deque<vk::DescriptorImageInfo> m_ImageInfos;
    std::deque<vk::AccelerationStructureKHR> m_AccelerationStructureHandles;
    std::deque<vk::WriteDescriptorSetAccelerationStructureKHR> m_AccelerationStructureInfos;
    std::vector<vk::WriteDescriptorSet> m_Writes;
};
} // namespace Kerberos
