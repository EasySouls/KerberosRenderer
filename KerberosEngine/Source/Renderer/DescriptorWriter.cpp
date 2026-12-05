#include "DescriptorWriter.hpp"

#include "VulkanContext.hpp"
#include "kbrpch.hpp"

import Kerberos;

namespace Kerberos {
DescriptorWriter::DescriptorWriter(const vk::raii::DescriptorSetLayout& layout, ShaderResourceSet& set)
{
    m_Layout = &layout;
    m_Set = &set;
    m_UseDescriptorBuffers = set.UsesDescriptorBuffer;
    if (m_UseDescriptorBuffers) {
        m_DescProps =
            VulkanContext::Get()
                .GetPhysicalDevice()
                .getProperties2<vk::PhysicalDeviceProperties2, vk::PhysicalDeviceDescriptorBufferPropertiesEXT>()
                .get<vk::PhysicalDeviceDescriptorBufferPropertiesEXT>();
    }
}

vk::DeviceSize DescriptorWriter::DescriptorBufferOffset(const uint32_t binding,
                                                        const uint32_t arrayElement,
                                                        const vk::DeviceSize descriptorSize) const
{
    return m_Layout->getBindingOffsetEXT(binding) + static_cast<vk::DeviceSize>(arrayElement) * descriptorSize;
}

void DescriptorWriter::WriteStorageBuffer(const uint32_t binding,
                                          const vk::Buffer& buffer,
                                          const vk::DeviceSize size,
                                          const vk::DeviceSize offset,
                                          const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.storageBufferDescriptorSize);

        const vk::DescriptorAddressInfoEXT addrInfo{ .address = device.getBufferAddress({ .buffer = buffer }) + offset,
                                                     .range = size,
                                                     .format = vk::Format::eUndefined };
        const vk::DescriptorGetInfoEXT getInfo{ .type = vk::DescriptorType::eStorageBuffer,
                                                .data = vk::DescriptorDataEXT(&addrInfo) };

        device.getDescriptorEXT(
            getInfo, m_DescProps.storageBufferDescriptorSize, static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else {
        m_BufferInfos.push_back({ .buffer = buffer, .offset = offset, .range = size });
        m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                             .dstBinding = binding,
                             .dstArrayElement = arrayElement,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eStorageBuffer,
                             .pImageInfo = nullptr,
                             .pBufferInfo = &m_BufferInfos.back(),
                             .pTexelBufferView = nullptr });
    }
}

void DescriptorWriter::WriteUniformBuffer(const uint32_t binding,
                                          const vk::Buffer& buffer,
                                          const vk::DeviceSize size,
                                          const vk::DeviceSize offset,
                                          const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.uniformBufferDescriptorSize);

        const vk::DescriptorAddressInfoEXT addrInfo{ .address = device.getBufferAddress({ .buffer = buffer }) + offset,
                                                     .range = size,
                                                     .format = vk::Format::eUndefined };
        const vk::DescriptorGetInfoEXT getInfo{ .type = vk::DescriptorType::eUniformBuffer,
                                                .data = vk::DescriptorDataEXT(&addrInfo) };

        device.getDescriptorEXT(
            getInfo, m_DescProps.uniformBufferDescriptorSize, static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else {
        m_BufferInfos.push_back({ .buffer = buffer, .offset = offset, .range = size });
        m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                             .dstBinding = binding,
                             .dstArrayElement = arrayElement,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eUniformBuffer,
                             .pImageInfo = nullptr,
                             .pBufferInfo = &m_BufferInfos.back(),
                             .pTexelBufferView = nullptr });
    }
}

void DescriptorWriter::WriteDynamicUniformBuffer(const uint32_t binding,
                                                 const vk::Buffer& buffer,
                                                 const vk::DeviceSize size,
                                                 const vk::DeviceSize offset,
                                                 const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    KBRAssert(!m_UseDescriptorBuffers,
              "Dynamic uniform buffers cannot be represented by descriptor buffers");

    m_BufferInfos.push_back({ .buffer = buffer, .offset = offset, .range = size });
    m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                         .dstBinding = binding,
                         .dstArrayElement = arrayElement,
                         .descriptorCount = 1,
                         .descriptorType = vk::DescriptorType::eUniformBufferDynamic,
                         .pImageInfo = nullptr,
                         .pBufferInfo = &m_BufferInfos.back(),
                         .pTexelBufferView = nullptr });
}

void DescriptorWriter::WriteSampledImage(const uint32_t binding,
                                         const vk::ImageView& imageView,
                                         const vk::ImageLayout layout,
                                         const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) 
    {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.sampledImageDescriptorSize);

        vk::DescriptorImageInfo imageInfo{ .sampler = nullptr, .imageView = imageView, .imageLayout = layout };
        const vk::DescriptorGetInfoEXT imageGetInfo{ .type = vk::DescriptorType::eSampledImage,
                                                     .data = vk::DescriptorDataEXT(&imageInfo) };

        device.getDescriptorEXT(imageGetInfo,
                                m_DescProps.sampledImageDescriptorSize,
                                static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else 
    {
        m_ImageInfos.push_back({ .sampler = nullptr, .imageView = imageView, .imageLayout = layout });
        m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                             .dstBinding = binding,
                             .dstArrayElement = arrayElement,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eSampledImage,
                             .pImageInfo = &m_ImageInfos.back(),
                             .pBufferInfo = nullptr,
                             .pTexelBufferView = nullptr });
    }
}

void DescriptorWriter::WriteStorageImage(const uint32_t binding,
                                         const vk::ImageView& imageView,
                                         const vk::ImageLayout layout,
                                         const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.storageImageDescriptorSize);

        vk::DescriptorImageInfo imageInfo{ .sampler = nullptr, .imageView = imageView, .imageLayout = layout };
        const vk::DescriptorGetInfoEXT imageGetInfo{ .type = vk::DescriptorType::eStorageImage,
                                                     .data = vk::DescriptorDataEXT(&imageInfo) };

        device.getDescriptorEXT(imageGetInfo,
                                m_DescProps.storageImageDescriptorSize,
                                static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else {
        m_ImageInfos.push_back({ .sampler = nullptr, .imageView = imageView, .imageLayout = layout });
        m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                             .dstBinding = binding,
                             .dstArrayElement = arrayElement,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eStorageImage,
                             .pImageInfo = &m_ImageInfos.back(),
                             .pBufferInfo = nullptr,
                             .pTexelBufferView = nullptr });
    }
}

void DescriptorWriter::WriteSampler(const uint32_t binding, const vk::Sampler& sampler, const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.samplerDescriptorSize);

        const vk::DescriptorGetInfoEXT imageGetInfo{ .type = vk::DescriptorType::eSampler,
                                                     .data = vk::DescriptorDataEXT(&sampler) };

        device.getDescriptorEXT(
            imageGetInfo, m_DescProps.samplerDescriptorSize, static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else {
        m_ImageInfos.push_back(
            { .sampler = sampler, .imageView = nullptr, .imageLayout = vk::ImageLayout::eUndefined });
        m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                             .dstBinding = binding,
                             .dstArrayElement = arrayElement,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eSampler,
                             .pImageInfo = &m_ImageInfos.back(),
                             .pBufferInfo = nullptr,
                             .pTexelBufferView = nullptr });
    }
}

void DescriptorWriter::WriteCombinedImageSampler(const uint32_t binding,
                                                 const vk::ImageView& imageView,
                                                 const vk::Sampler& sampler,
                                                 const vk::ImageLayout layout,
                                                 const uint32_t arrayElement)
{
    const vk::DescriptorImageInfo imageInfo{
        .sampler = sampler, 
        .imageView = imageView, 
        .imageLayout = layout 
    };
    WriteCombinedImageSampler(binding, imageInfo, arrayElement);
}

void DescriptorWriter::WriteCombinedImageSampler(const uint32_t binding,
                                                 const vk::DescriptorImageInfo& imageInfo,
                                                 const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.combinedImageSamplerDescriptorSize);

        const vk::DescriptorGetInfoEXT getInfo{ .type = vk::DescriptorType::eCombinedImageSampler,
                                                .data = vk::DescriptorDataEXT(&imageInfo) };

        device.getDescriptorEXT(getInfo,
                                m_DescProps.combinedImageSamplerDescriptorSize,
                                static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else {
        m_ImageInfos.push_back(imageInfo);
        m_Writes.push_back({ .dstSet = m_Set->DescriptorSet,
                             .dstBinding = binding,
                             .dstArrayElement = arrayElement,
                             .descriptorCount = 1,
                             .descriptorType = vk::DescriptorType::eCombinedImageSampler,
                             .pImageInfo = &m_ImageInfos.back(),
                             .pBufferInfo = nullptr,
                             .pTexelBufferView = nullptr });
    }
}

void DescriptorWriter::WriteAccelerationStructure(const uint32_t binding,
                                                  const vk::AccelerationStructureKHR& accelerationStructure,
                                                  const uint32_t arrayElement)
{
    KBR_TRACY_FUNCTION();

    auto& context = VulkanContext::Get();
    const auto& device = context.GetDevice();

    if (m_UseDescriptorBuffers) 
    {
        const vk::DeviceSize bindingOffset =
            DescriptorBufferOffset(binding, arrayElement, m_DescProps.accelerationStructureDescriptorSize);

        const vk::DeviceAddress address =
            device.getAccelerationStructureAddressKHR({ .accelerationStructure = accelerationStructure });
        const vk::DescriptorGetInfoEXT getInfo{ .type = vk::DescriptorType::eAccelerationStructureKHR,
                                                .data = vk::DescriptorDataEXT(address) };

        device.getDescriptorEXT(getInfo,
                                m_DescProps.accelerationStructureDescriptorSize,
                                static_cast<uint8_t*>(m_Set->MappedData) + bindingOffset);
    }
    else 
    {
        m_AccelerationStructureHandles.push_back(accelerationStructure);
        m_AccelerationStructureInfos.push_back({ 
            .accelerationStructureCount = 1, 
            .pAccelerationStructures = &m_AccelerationStructureHandles.back() 
        });
        m_Writes.push_back({ 
            .pNext = &m_AccelerationStructureInfos.back(),
            .dstSet = m_Set->DescriptorSet,
            .dstBinding = binding,
            .dstArrayElement = arrayElement,
            .descriptorCount = 1,
            .descriptorType = vk::DescriptorType::eAccelerationStructureKHR,
            .pImageInfo = nullptr,
            .pBufferInfo = nullptr,
            .pTexelBufferView = nullptr 
        });
    }
}

void DescriptorWriter::Flush()
{
    KBR_TRACY_FUNCTION();

    if (!m_UseDescriptorBuffers && !m_Writes.empty()) {
        VulkanContext::Get().GetDevice().updateDescriptorSets(m_Writes, nullptr);

        m_Writes.clear();
        m_BufferInfos.clear();
        m_ImageInfos.clear();
        m_AccelerationStructureHandles.clear();
        m_AccelerationStructureInfos.clear();
    }
}

} // namespace Kerberos
