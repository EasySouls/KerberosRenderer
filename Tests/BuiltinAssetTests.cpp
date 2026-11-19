#include "Assets/Builtin/BuiltinAssets.hpp"

#include "Assets/AssetRegistry.hpp"
#include "Assets/Formats/NativeAssetSerializer.hpp"
#include "Renderer/Vertex.hpp"

#include <gtest/gtest.h>

#include <glm/glm.hpp>

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace {

std::filesystem::path MakeBuiltinAssetTestRoot()
{
	return std::filesystem::temp_directory_path() / "KerberosBuiltinAssetTests";
}

void ValidateMeshPayload(const std::filesystem::path& path, const Kerberos::BuiltinAssets::MeshDefinition& definition)
{
	Kerberos::NativeMeshPayload payload;
	ASSERT_TRUE(Kerberos::NativeAssetSerializer::DeserializeMesh(path, payload)) << definition.Name;
	EXPECT_EQ(payload.Version, Kerberos::NativeAssetFormatVersion) << definition.Name;
	EXPECT_EQ(payload.VertexStride, sizeof(Kerberos::Vertex)) << definition.Name;
	ASSERT_FALSE(payload.VertexData.empty()) << definition.Name;
	ASSERT_FALSE(payload.Indices.empty()) << definition.Name;
	ASSERT_EQ(payload.VertexData.size() % sizeof(Kerberos::Vertex), 0u) << definition.Name;
	ASSERT_EQ(payload.Indices.size() % 3, 0u) << definition.Name;

	const size_t vertexCount = payload.VertexData.size() / sizeof(Kerberos::Vertex);
	std::vector<Kerberos::Vertex> vertices(vertexCount);
	std::memcpy(vertices.data(), payload.VertexData.data(), payload.VertexData.size());

	for (const Kerberos::Vertex& vertex : vertices)
	{
		EXPECT_TRUE(std::isfinite(vertex.Position.x) && std::isfinite(vertex.Position.y)
			&& std::isfinite(vertex.Position.z)) << definition.Name;
		EXPECT_NEAR(glm::length(vertex.Normal), 1.0f, 1e-3f) << definition.Name << " normal";
		EXPECT_NEAR(glm::length(glm::vec3(vertex.Tangent)), 1.0f, 1e-3f) << definition.Name << " tangent";
		EXPECT_NEAR(std::abs(vertex.Tangent.w), 1.0f, 1e-3f) << definition.Name << " handedness";
	}

	for (const uint32_t index : payload.Indices)
		EXPECT_LT(index, vertexCount) << definition.Name;

	// Every triangle must wind counter-clockwise around its vertex normals;
	// the renderer culls back faces based on this.
	for (size_t i = 0; i + 2 < payload.Indices.size(); i += 3)
	{
		const Kerberos::Vertex& v0 = vertices[payload.Indices[i + 0]];
		const Kerberos::Vertex& v1 = vertices[payload.Indices[i + 1]];
		const Kerberos::Vertex& v2 = vertices[payload.Indices[i + 2]];

		const glm::vec3 faceNormal = glm::cross(v1.Position - v0.Position, v2.Position - v0.Position);
		ASSERT_GT(glm::length(faceNormal), 1e-6f) << definition.Name << " degenerate triangle";

		const glm::vec3 averageNormal = glm::normalize(v0.Normal + v1.Normal + v2.Normal);
		EXPECT_GT(glm::dot(glm::normalize(faceNormal), averageNormal), 0.0f)
			<< definition.Name << " has a clockwise triangle";
	}
}

}

TEST(BuiltinAssets, RegistersBundledPrimitiveMeshes)
{
	const auto root = MakeBuiltinAssetTestRoot();
	std::error_code error;
	std::filesystem::remove_all(root, error);

	Kerberos::AssetRegistry registry;
	ASSERT_TRUE(Kerberos::BuiltinAssets::EnsureRegistered(registry, root));

	const auto definitions = Kerberos::BuiltinAssets::GetMeshDefinitions();
	ASSERT_EQ(definitions.size(), 7u);

	std::set<std::string> names;
	std::set<uint64_t> handles;
	for (const auto& definition : definitions)
	{
		EXPECT_TRUE(definition.Handle.IsValid()) << definition.Name;
		EXPECT_TRUE(names.insert(std::string(definition.Name)).second) << definition.Name;
		EXPECT_TRUE(handles.insert(static_cast<uint64_t>(definition.Handle)).second) << definition.Name;
		EXPECT_EQ(Kerberos::BuiltinAssets::GetMeshHandle(definition.Name), definition.Handle) << definition.Name;

		ASSERT_TRUE(registry.Contains(definition.Handle)) << definition.Name;
		const Kerberos::AssetMetadata& metadata = registry.Get(definition.Handle);
		EXPECT_EQ(metadata.Type, Kerberos::AssetType::Mesh) << definition.Name;
		EXPECT_EQ(metadata.SourceRoot, Kerberos::AssetSourceRoot::Engine) << definition.Name;
		EXPECT_EQ(metadata.Filepath, std::filesystem::path(definition.LibraryPath)) << definition.Name;
		EXPECT_EQ(metadata.LibraryPath, std::filesystem::path(definition.LibraryPath)) << definition.Name;
		EXPECT_EQ(metadata.RootSourceHandle, definition.Handle) << definition.Name;

		const std::filesystem::path artifactPath = root / definition.LibraryPath;
		ASSERT_TRUE(std::filesystem::is_regular_file(artifactPath)) << definition.Name;
		ValidateMeshPayload(artifactPath, definition);
	}

	// A second pass must be a no-op while the artifacts and entries are current.
	EXPECT_FALSE(Kerberos::BuiltinAssets::EnsureRegistered(registry, root));

	// A missing artifact is regenerated without duplicating the registry entry.
	const std::filesystem::path missingArtifact = root / definitions.front().LibraryPath;
	std::filesystem::remove(missingArtifact, error);
	ASSERT_FALSE(std::filesystem::exists(missingArtifact));

	EXPECT_TRUE(Kerberos::BuiltinAssets::EnsureRegistered(registry, root));
	EXPECT_TRUE(std::filesystem::is_regular_file(missingArtifact));
	EXPECT_EQ(registry.Count(), definitions.size());

	// A stale revision marker forces every artifact to regenerate.
	const std::filesystem::path revisionPath = root / "Builtin" / "Meshes" / "BuiltinMeshes.revision";
	ASSERT_TRUE(std::filesystem::is_regular_file(revisionPath));
	{
		std::ofstream stream(revisionPath, std::ios::trunc);
		ASSERT_TRUE(stream.good());
		stream << "0\n";
	}

	EXPECT_TRUE(Kerberos::BuiltinAssets::EnsureRegistered(registry, root));
	EXPECT_FALSE(Kerberos::BuiltinAssets::EnsureRegistered(registry, root));

	std::filesystem::remove_all(root, error);
}
