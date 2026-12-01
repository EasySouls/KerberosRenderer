#include "kbrpch.hpp"
#include "Mesh.hpp"

#include "Buffer.hpp"
#include "Utils.hpp"
#include "Application.hpp"
#include "Renderer/Threading/UploadService.hpp"

#include <cstddef>
#include <span>

namespace Kerberos
{
	Mesh::Mesh(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices)
		: m_Vertices(vertices), m_Indices(indices), m_VertexBuffer(vertices), m_IndexBuffer(indices)
	{
		KBR_TRACY_FUNCTION();

		AABB boundingBox;

		if (!vertices.empty())
		{
			boundingBox.Min = vertices.front().Position;
			boundingBox.Max = vertices.front().Position;

			for (const auto& vertex : vertices)
			{
				boundingBox.Min = glm::min(boundingBox.Min, vertex.Position);
				boundingBox.Max = glm::max(boundingBox.Max, vertex.Position);
			}
		}
		m_BoundingBox = boundingBox;
	}

	Mesh::Mesh(const std::string& name, const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices) 
		: Mesh(vertices, indices)
	{
		m_Name = name;
		SetDebugName(name);
	}

	Mesh::~Mesh()
	{
		const auto& context = VulkanContext::Get();
		const uint64_t retire = context.GetQueue(QueueRole::Graphics).LastSubmittedValue();

		if (m_VertexBuffer.GetSlice().IsValid())
			context.GetVirtualBufferPool().Release(m_VertexBuffer.GetSlice(), retire);
		if (m_IndexBuffer.GetSlice().IsValid())
			context.GetVirtualBufferPool().Release(m_IndexBuffer.GetSlice(), retire);
	}

	Ref<Mesh> Mesh::Create(const std::string& name,
	                       const std::vector<Vertex>& vertices,
	                       const std::vector<uint32_t>& indices)
	{
		Ref<Mesh> mesh = CreateRef<Mesh>(name, vertices, indices);
		mesh->ScheduleUpload(mesh);
		return mesh;
	}

	Ref<Mesh> Mesh::Create(const std::vector<Vertex>& vertices,
	                       const std::vector<uint32_t>& indices)
	{
		Ref<Mesh> mesh = CreateRef<Mesh>(vertices, indices);
		mesh->ScheduleUpload(mesh);
		return mesh;
	}

	void Mesh::ScheduleUpload(const Ref<Mesh>& self)
	{
		const bool hasVertices = m_VertexBuffer.GetSlice().IsValid();
		const bool hasIndices = m_IndexBuffer.GetSlice().IsValid();

		if (!hasVertices && !hasIndices)
		{
			m_Ready.store(true, std::memory_order_release);
			return;
		}

		if (!UploadService::Get().IsRunning())
		{
		    // We are before the upload thread started, so we have to 
		    // upload the data synchronously using the graphics queue.
			Application* app = Application::TryGet();
			if (app != nullptr && !app->IsMainThread())
			{
				Application::Get().SubmitToMainThreadQueue([self]
				{
					self->UploadSynchronously();
				});
				return;
			}

			UploadSynchronously();
			return;
		}

		const std::span<const std::byte> vertexBytes = std::as_bytes(std::span{ m_Vertices });
		const std::span<const std::byte> indexBytes = std::as_bytes(std::span{ m_Indices });

		UploadService::Get().Enqueue([self, vertexBytes, indexBytes](TransferStream& stream)
		{
			constexpr auto vertexStages =
				vk::PipelineStageFlagBits2::eVertexAttributeInput |
				vk::PipelineStageFlagBits2::eVertexShader;
			constexpr auto indexStages = vk::PipelineStageFlagBits2::eIndexInput;

			if (!vertexBytes.empty())
			{
				stream.Upload(self->m_VertexBuffer.GetSlice(), 0, vertexBytes,
				              vertexStages, vk::AccessFlagBits2::eVertexAttributeRead);
			}

			if (!indexBytes.empty())
			{
				stream.Upload(self->m_IndexBuffer.GetSlice(), 0, indexBytes,
				              indexStages, vk::AccessFlagBits2::eIndexRead);
			}

			stream.OnSubmitted([self]
			{
				Application::Get().SubmitToMainThreadQueue([self]
				{
					self->m_Ready.store(true, std::memory_order_release);
				});
			});
		});
	}

	void Mesh::UploadSynchronously()
	{
		auto& context = VulkanContext::Get();

		if (m_VertexBuffer.GetSlice().IsValid())
		{
			context.UploadBufferSync(m_VertexBuffer.GetSlice(), std::as_bytes(std::span{ m_Vertices }));
		}

		if (m_IndexBuffer.GetSlice().IsValid())
		{
			context.UploadBufferSync(m_IndexBuffer.GetSlice(), std::as_bytes(std::span{ m_Indices }));
		}

		m_Ready.store(true, std::memory_order_release);
	}

    void Mesh::Draw(const vk::CommandBuffer commandBuffer) const 
	{
		KBR_TRACY_FUNCTION();

		if (!m_VertexBuffer.GetSlice().IsValid() || !m_IndexBuffer.GetSlice().IsValid()
			|| m_Indices.empty())
		{
			return;
		}

		commandBuffer.bindVertexBuffers(0, m_VertexBuffer.GetBuffer(), { m_VertexBuffer.GetOffset() });
		commandBuffer.bindIndexBuffer(m_IndexBuffer.GetBuffer(), m_IndexBuffer.GetOffset(), vk::IndexType::eUint32);
		commandBuffer.drawIndexed(static_cast<uint32_t>(m_Indices.size()), 1, 0, 0, 0);
	}

	void Mesh::SetDebugName([[maybe_unused]] const std::string& name) const
	{
		// const auto& context = VulkanContext::Get();
		//
		// context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkBuffer>(m_VertexBuffer.GetBuffer())),
		// 						   vk::ObjectType::eBuffer, 
		// 						   name + "_VertexBuffer");
		//
		// context.SetObjectDebugName(reinterpret_cast<uint64_t>(static_cast<VkBuffer>(m_IndexBuffer.GetBuffer())),
		// 						   vk::ObjectType::eBuffer,
		// 						   name + "_IndexBuffer");
	}
}
