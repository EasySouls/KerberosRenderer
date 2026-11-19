#pragma once

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>
#include <vector>

namespace Kerberos::MeshTangents
{
	namespace Detail
	{
		inline bool IsFiniteVector(const glm::vec3& value)
		{
			return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
		}
	}

	/**
	 * Generates per-vertex tangents from positions, normals, UVs and triangle
	 * indices. Degenerate UV triangles and missing UVs fall back to an arbitrary
	 * basis orthogonal to the vertex normal.
	 *
	 * Shared by the glTF importer and the engine's procedural built-in meshes so
	 * both produce the same tangent handedness convention.
	 */
	template <typename TVertex>
	void Generate(std::vector<TVertex>& vertices, const std::vector<uint32_t>& indices)
	{
		if (vertices.empty())
			return;

		std::vector<glm::vec3> tangentAccumulation(vertices.size(), glm::vec3(0.0f));
		std::vector<glm::vec3> bitangentAccumulation(vertices.size(), glm::vec3(0.0f));
		std::vector<glm::vec3> normalAccumulation(vertices.size(), glm::vec3(0.0f));

		const size_t indexCount = indices.empty() ? vertices.size() : indices.size();
		const auto indexAt = [&](const size_t index) -> uint32_t
		{
			return indices.empty() ? static_cast<uint32_t>(index) : indices[index];
		};

		for (size_t i = 0; i + 2 < indexCount; i += 3)
		{
			const uint32_t i0 = indexAt(i);
			const uint32_t i1 = indexAt(i + 1);
			const uint32_t i2 = indexAt(i + 2);
			if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size())
				continue;

			const TVertex& v0 = vertices[i0];
			const TVertex& v1 = vertices[i1];
			const TVertex& v2 = vertices[i2];

			const glm::vec3 edge1 = v1.Position - v0.Position;
			const glm::vec3 edge2 = v2.Position - v0.Position;
			const glm::vec3 faceNormal = glm::cross(edge1, edge2);

			normalAccumulation[i0] += faceNormal;
			normalAccumulation[i1] += faceNormal;
			normalAccumulation[i2] += faceNormal;

			const glm::vec2 deltaUV1 = v1.TexCoord - v0.TexCoord;
			const glm::vec2 deltaUV2 = v2.TexCoord - v0.TexCoord;
			const float determinant = deltaUV1.x * deltaUV2.y - deltaUV2.x * deltaUV1.y;
			if (std::abs(determinant) <= 1e-8f)
				continue;

			const float inverseDeterminant = 1.0f / determinant;
			const glm::vec3 tangent =
				(edge1 * deltaUV2.y - edge2 * deltaUV1.y) * inverseDeterminant;
			const glm::vec3 bitangent =
				(edge2 * deltaUV1.x - edge1 * deltaUV2.x) * inverseDeterminant;

			tangentAccumulation[i0] += tangent;
			tangentAccumulation[i1] += tangent;
			tangentAccumulation[i2] += tangent;
			bitangentAccumulation[i0] += bitangent;
			bitangentAccumulation[i1] += bitangent;
			bitangentAccumulation[i2] += bitangent;
		}

		for (size_t i = 0; i < vertices.size(); ++i)
		{
			TVertex& vertex = vertices[i];

			glm::vec3 normal = vertex.Normal;
			if (!Detail::IsFiniteVector(normal) || glm::dot(normal, normal) <= 1e-8f)
				normal = normalAccumulation[i];
			if (!Detail::IsFiniteVector(normal) || glm::dot(normal, normal) <= 1e-8f)
				normal = glm::vec3(0.0f, 1.0f, 0.0f);
			normal = glm::normalize(normal);
			vertex.Normal = normal;

			glm::vec3 tangent = tangentAccumulation[i];
			tangent -= normal * glm::dot(normal, tangent);
			if (!Detail::IsFiniteVector(tangent) || glm::dot(tangent, tangent) <= 1e-8f)
			{
				const glm::vec3 axis = std::abs(normal.y) < 0.99f
					? glm::vec3(0.0f, 1.0f, 0.0f)
					: glm::vec3(1.0f, 0.0f, 0.0f);
				tangent = glm::normalize(glm::cross(axis, normal));
			}
			else
			{
				tangent = glm::normalize(tangent);
			}

			const glm::vec3 bitangent = bitangentAccumulation[i];
			const float handedness = glm::dot(glm::cross(normal, tangent), bitangent) < 0.0f ? -1.0f : 1.0f;
			vertex.Tangent = glm::vec4(tangent, handedness);
		}
	}
}
