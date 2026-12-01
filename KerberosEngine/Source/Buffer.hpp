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
	~UniformBuffer();

	UniformBuffer(const UniformBuffer&) = delete;
	UniformBuffer& operator=(const UniformBuffer&) = delete;
	UniformBuffer(UniformBuffer&& other) noexcept;
	UniformBuffer& operator=(UniformBuffer&&) = delete;

	[[nodiscard]] vk::Buffer GetBuffer() const { return m_Slice.Buffer; }
	[[nodiscard]] vk::DeviceSize GetOffset() const { return m_Slice.Offset; }
	[[nodiscard]] vk::DeviceSize GetBufferSize() const { return m_Slice.Size; }
	[[nodiscard]] void* GetMappedData() const;
	
	void Flush(vk::DeviceSize offset = 0, vk::DeviceSize size = vk::WholeSize) const;

private:
	GPUBuffer m_Slice{};
};

class StorageBuffer
{
public:
	explicit StorageBuffer(vk::DeviceSize bufferSize, 
	                       vk::BufferUsageFlags extraUsage = {}, 
	                       BufferMemoryUsage memoryUsage = BufferMemoryUsage::HostVisible);
	~StorageBuffer();

	StorageBuffer(const StorageBuffer&) = delete;
	StorageBuffer& operator=(const StorageBuffer&) = delete;
	StorageBuffer(StorageBuffer&& other) noexcept;
	StorageBuffer& operator=(StorageBuffer&&) = delete;

	[[nodiscard]] vk::Buffer GetBuffer() const { return m_Slice.Buffer; }
	[[nodiscard]] vk::DeviceSize GetOffset() const { return m_Slice.Offset; }
	[[nodiscard]] vk::DeviceSize GetBufferSize() const { return m_Slice.Size; }
	[[nodiscard]] void* GetMappedData() const;
	void Flush(vk::DeviceSize offset = 0, vk::DeviceSize size = vk::WholeSize) const;

private:
	GPUBuffer m_Slice{};
	bool m_HostVisible = false;
};

}