#pragma once

#include "Vulkan.hpp"
#include "Renderer/Vertex.hpp"
#include "Renderer/GPUBuffer.hpp"

void CreateBuffer(
	const vk::raii::Device& device,
	vk::DeviceSize size,
	vk::BufferUsageFlags usage,
	vk::MemoryPropertyFlags properties,
	vk::raii::Buffer& buffer,
	vk::raii::DeviceMemory& bufferMemory
);

namespace Kerberos {

enum class BufferMemoryUsage : std::uint8_t
{
	HostVisible,
	DeviceLocal
};

class VertexBuffer
{
public:
	explicit VertexBuffer(const std::vector<Vertex>& vertices);

    const GPUBuffer& GetSlice() const { return m_Slice; }
    vk::Buffer GetBuffer() const { return m_Slice.Buffer; }
    vk::DeviceSize GetOffset() const { return m_Slice.Offset; }
    vk::DeviceAddress GetDeviceAddress() const { return m_Slice.Address(); }

private:
	GPUBuffer m_Slice{};
};

class IndexBuffer
{
public:
	explicit IndexBuffer(const std::vector<uint32_t>& indices);

    const GPUBuffer& GetSlice() const { return m_Slice; }
    vk::Buffer GetBuffer() const { return m_Slice.Buffer; }
    vk::DeviceSize GetOffset() const { return m_Slice.Offset; }
    vk::DeviceAddress GetDeviceAddress() const { return m_Slice.Address(); }

private:
	GPUBuffer m_Slice{};
};

class UniformBuffer
{
public:
	explicit UniformBuffer(vk::DeviceSize bufferSize);

	const vk::raii::Buffer& GetBuffer() const { return m_Buffer; }
	const vk::raii::DeviceMemory& GetBufferMemory() const { return m_BufferMemory; }
	void* GetMappedData() const { return m_MappedData; }

private:
	vk::raii::Buffer m_Buffer = nullptr;
	vk::raii::DeviceMemory m_BufferMemory = nullptr;
	void* m_MappedData = nullptr;
};

class StorageBuffer
{
public:
	explicit StorageBuffer(vk::DeviceSize bufferSize, 
	                       vk::BufferUsageFlags extraUsage = {}, 
	                       BufferMemoryUsage memoryUsage = BufferMemoryUsage::HostVisible);

	const vk::raii::Buffer& GetBuffer() const { return m_Buffer; }
	const vk::raii::DeviceMemory& GetBufferMemory() const { return m_BufferMemory; }
	vk::DeviceSize GetBufferSize() const { return m_BufferSize; }
	void* GetMappedData() const { return m_MappedData; }

private:
	vk::raii::Buffer m_Buffer = nullptr;
	vk::raii::DeviceMemory m_BufferMemory = nullptr;
	vk::DeviceSize m_BufferSize = 0;
	void* m_MappedData = nullptr;
};

}