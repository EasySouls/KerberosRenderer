#pragma once

#include "Vulkan.hpp"
#include "Renderer/Vertex.hpp"
#include "Scene/AABB.hpp"
#include "Assets/Asset.hpp"
#include "Buffer.hpp"

#include <atomic>
#include <vector>
#include <string>


namespace Kerberos
{
	class Mesh : public Asset
	{
	public:
		Mesh(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices);
		Mesh(const std::string& name, const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices);
		~Mesh() override;

		Mesh(const Mesh&) = delete;
		Mesh& operator=(const Mesh&) = delete;

		Mesh(Mesh&&) = delete;
		Mesh& operator=(Mesh&&) = delete;

		/**
		 * Builds a mesh and schedules its GPU upload. Meshes whose upload is still
		 * in flight report IsReady() == false and are skipped by the renderer.
		 * Construct meshes through these factories instead of CreateRef<Mesh>:
		 * the GPU buffers are pool slices, not owned copies, and the upload needs
		 * a live shared_ptr to keep the source data alive.
		 */
		[[nodiscard]] static Ref<Mesh> Create(const std::string& name,
		                                      const std::vector<Vertex>& vertices,
		                                      const std::vector<uint32_t>& indices);
		[[nodiscard]] static Ref<Mesh> Create(const std::vector<Vertex>& vertices,
		                                      const std::vector<uint32_t>& indices);

		[[nodiscard]] bool IsReady() const { return m_Ready.load(std::memory_order_acquire); }

		void Draw(vk::CommandBuffer commandBuffer) const;

		void SetDebugName(const std::string& name) const;

		static constexpr AssetType Type = AssetType::Mesh;
        AssetType GetType() override
        {
            return Type;
        }

		const std::vector<Vertex>& GetVertices() const { return m_Vertices; }
		const std::vector<uint32_t>& GetIndices() const { return m_Indices; }

		const VertexBuffer& GetVertexBuffer() const { return m_VertexBuffer; }
		const IndexBuffer& GetIndexBuffer() const { return m_IndexBuffer; }

		const AABB& GetBoundingBox() const { return m_BoundingBox; }

	private:
		void ScheduleUpload(const Ref<Mesh>& self);
		void UploadSynchronously();

	private:
		std::vector<Vertex> m_Vertices;
		std::vector<uint32_t> m_Indices;

		std::string m_Name;

		VertexBuffer m_VertexBuffer;
		IndexBuffer m_IndexBuffer;

		AABB m_BoundingBox;

		std::atomic<bool> m_Ready{ false };
	};
}
