#include "BuiltinAssets.hpp"

#include "Assets/Formats/MeshTangents.hpp"
#include "Assets/Formats/NativeAssetSerializer.hpp"
#include "Renderer/Vertex.hpp"

#include <glm/gtc/constants.hpp>

#include <array>
#include <cmath>
#include <fstream>
#include <utility>
#include <vector>

import Kerberos;

namespace Kerberos {

namespace {

struct MeshData
{
	std::vector<Vertex> Vertices;
	std::vector<uint32_t> Indices;
};

Vertex MakeVertex(const glm::vec3& position, const glm::vec3& normal, const glm::vec2& texCoord)
{
	return Vertex{
		.Position = position,
		.Normal = normal,
		.Tangent = glm::vec4(0.0f),
		.TexCoord = texCoord,
	};
}

void AppendQuad(MeshData& mesh, const std::array<glm::vec3, 4>& corners, const glm::vec3& normal)
{
	constexpr std::array<glm::vec2, 4> texCoords = {
		glm::vec2(0.0f, 0.0f),
		glm::vec2(1.0f, 0.0f),
		glm::vec2(1.0f, 1.0f),
		glm::vec2(0.0f, 1.0f),
	};

	const auto base = static_cast<uint32_t>(mesh.Vertices.size());
	for (size_t i = 0; i < corners.size(); ++i)
		mesh.Vertices.push_back(MakeVertex(corners[i], normal, texCoords[i]));

	// Corners are ordered counter-clockwise as seen from the outside, which
	// matches the glTF/mesh winding convention the renderer expects.
	mesh.Indices.insert(mesh.Indices.end(), {
		base, base + 1, base + 2,
		base, base + 2, base + 3,
	});
}

MeshData BuildCube()
{
	struct Face
	{
		glm::vec3 Normal;
		glm::vec3 U;
		glm::vec3 V;
	};

	// U x V == Normal, so the quad corners wind counter-clockwise from the
	// outside and the generated tangents land on the U axis.
	const std::array<Face, 6> faces = {{
		{ .Normal = glm::vec3( 1.0f,  0.0f,  0.0f), .U = glm::vec3( 0.0f, 0.0f, -1.0f), .V = glm::vec3(0.0f, 1.0f, 0.0f) },
		{ .Normal = glm::vec3(-1.0f,  0.0f,  0.0f), .U = glm::vec3( 0.0f, 0.0f,  1.0f), .V = glm::vec3(0.0f, 1.0f, 0.0f) },
		{ .Normal = glm::vec3( 0.0f,  1.0f,  0.0f), .U = glm::vec3( 1.0f, 0.0f,  0.0f), .V = glm::vec3(0.0f, 0.0f, -1.0f) },
		{ .Normal = glm::vec3( 0.0f, -1.0f,  0.0f), .U = glm::vec3( 1.0f, 0.0f,  0.0f), .V = glm::vec3(0.0f, 0.0f,  1.0f) },
		{ .Normal = glm::vec3( 0.0f,  0.0f,  1.0f), .U = glm::vec3( 1.0f, 0.0f,  0.0f), .V = glm::vec3(0.0f, 1.0f, 0.0f) },
		{ .Normal = glm::vec3( 0.0f,  0.0f, -1.0f), .U = glm::vec3(-1.0f, 0.0f,  0.0f), .V = glm::vec3(0.0f, 1.0f, 0.0f) },
	}};

	MeshData mesh;
	mesh.Vertices.reserve(faces.size() * 4);
	mesh.Indices.reserve(faces.size() * 6);

	for (const Face& face : faces)
	{
		const glm::vec3 center = face.Normal * 0.5f;
		const std::array<glm::vec3, 4> corners = {
			center - face.U * 0.5f - face.V * 0.5f,
			center + face.U * 0.5f - face.V * 0.5f,
			center + face.U * 0.5f + face.V * 0.5f,
			center - face.U * 0.5f + face.V * 0.5f,
		};
		AppendQuad(mesh, corners, face.Normal);
	}

	return mesh;
}

MeshData BuildPlane()
{
    constexpr glm::vec3 normal(0.0f, 1.0f, 0.0f);
    constexpr glm::vec3 u(1.0f, 0.0f, 0.0f);
    constexpr glm::vec3 v(0.0f, 0.0f, -1.0f);

	MeshData mesh;
    constexpr std::array<glm::vec3, 4> corners = {
		-u * 0.5f - v * 0.5f,
		u * 0.5f - v * 0.5f,
		u * 0.5f + v * 0.5f,
		-u * 0.5f + v * 0.5f,
	};
	AppendQuad(mesh, corners, normal);
	return mesh;
}

MeshData BuildSphere()
{
	constexpr int segments = 32;
	constexpr int rings = 16;

    MeshData mesh;
	mesh.Vertices.reserve(static_cast<size_t>(rings + 1) * (segments + 1));
	mesh.Indices.reserve(static_cast<size_t>(rings) * segments * 6);

	for (int ring = 0; ring <= rings; ++ring)
	{
		const float v = static_cast<float>(ring) / static_cast<float>(rings);
		const float phi = glm::pi<float>() * v;
		const float sinPhi = std::sin(phi);
		const float cosPhi = std::cos(phi);

		for (int segment = 0; segment <= segments; ++segment)
		{
            constexpr float radius = 0.5f;
		    
            const float u = static_cast<float>(segment) / static_cast<float>(segments);
			const float theta = glm::two_pi<float>() * u;
			const glm::vec3 normal(sinPhi * std::cos(theta), cosPhi, sinPhi * std::sin(theta));
			mesh.Vertices.push_back(MakeVertex(normal * radius, normal, glm::vec2(u, 1.0f - v)));
		}
	}

	for (int ring = 0; ring < rings; ++ring)
	{
		for (int segment = 0; segment < segments; ++segment)
		{
			const uint32_t a = static_cast<uint32_t>(ring * (segments + 1) + segment);
			const uint32_t b = a + 1;
			const uint32_t c = a + static_cast<uint32_t>(segments + 1);
			const uint32_t d = c + 1;

			// Poles collapse to a single geometric point, so skip the
			// degenerate triangle on the top and bottom rings.
			if (ring > 0)
				mesh.Indices.insert(mesh.Indices.end(), { a, b, d });
			if (ring < rings - 1)
				mesh.Indices.insert(mesh.Indices.end(), { a, d, c });
		}
	}

	return mesh;
}

MeshData BuildCylinder()
{
	constexpr int segments = 32;
	constexpr float radius = 0.5f;
	constexpr float halfHeight = 0.5f;

	MeshData mesh;
	mesh.Vertices.reserve(static_cast<size_t>(segments + 1) * 2 + static_cast<size_t>(segments + 1) * 2);
	mesh.Indices.reserve(static_cast<size_t>(segments) * 12);

	// Side wall.
	for (int segment = 0; segment <= segments; ++segment)
	{
		const float u = static_cast<float>(segment) / static_cast<float>(segments);
		const float theta = glm::two_pi<float>() * u;
		const glm::vec3 normal(std::cos(theta), 0.0f, std::sin(theta));

		mesh.Vertices.push_back(MakeVertex(
			glm::vec3(normal.x * radius, -halfHeight, normal.z * radius), normal, glm::vec2(u, 0.0f)));
		mesh.Vertices.push_back(MakeVertex(
			glm::vec3(normal.x * radius, halfHeight, normal.z * radius), normal, glm::vec2(u, 1.0f)));
	}

	for (int segment = 0; segment < segments; ++segment)
	{
		const uint32_t bottom = static_cast<uint32_t>(segment * 2);
		const uint32_t top = bottom + 1;
		const uint32_t nextBottom = bottom + 2;
		const uint32_t nextTop = bottom + 3;

		mesh.Indices.insert(mesh.Indices.end(), {
			bottom, top, nextTop,
			bottom, nextTop, nextBottom,
		});
	}

	const auto appendCap = [&mesh](const float y, const bool faceUp)
	{
		const glm::vec3 normal(0.0f, faceUp ? 1.0f : -1.0f, 0.0f);
		const auto center = static_cast<uint32_t>(mesh.Vertices.size());
		mesh.Vertices.push_back(MakeVertex(glm::vec3(0.0f, y, 0.0f), normal, glm::vec2(0.5f, 0.5f)));

		const auto ringStart = static_cast<uint32_t>(mesh.Vertices.size());
		for (int segment = 0; segment <= segments; ++segment)
		{
			const float theta = glm::two_pi<float>() * static_cast<float>(segment) / static_cast<float>(segments);
			const float cosTheta = std::cos(theta);
			const float sinTheta = std::sin(theta);
			mesh.Vertices.push_back(MakeVertex(
				glm::vec3(cosTheta * radius, y, sinTheta * radius), normal,
				glm::vec2(0.5f + cosTheta * 0.5f, 0.5f + sinTheta * 0.5f)));
		}

		for (int segment = 0; segment < segments; ++segment)
		{
			const uint32_t current = ringStart + static_cast<uint32_t>(segment);
			const uint32_t next = current + 1;
			if (faceUp)
				mesh.Indices.insert(mesh.Indices.end(), { center, next, current });
			else
				mesh.Indices.insert(mesh.Indices.end(), { center, current, next });
		}
	};

	appendCap(halfHeight, true);
	appendCap(-halfHeight, false);
	return mesh;
}

MeshData BuildCone()
{
	constexpr int segments = 32;
	constexpr float radius = 0.5f;
	constexpr float halfHeight = 0.5f;

	MeshData mesh;
	mesh.Vertices.reserve(static_cast<size_t>(segments + 1) * 2);
	mesh.Indices.reserve(static_cast<size_t>(segments) * 6);

	// Side wall. The outward normal tilts away from the axis by the cone
	// slope. A single apex vertex keeps the fan free of degenerate quads.
	for (int segment = 0; segment <= segments; ++segment)
	{
		const float u = static_cast<float>(segment) / static_cast<float>(segments);
		const float theta = glm::two_pi<float>() * u;
		const float cosTheta = std::cos(theta);
		const float sinTheta = std::sin(theta);
		const glm::vec3 normal = glm::normalize(
			glm::vec3(cosTheta * (2.0f * halfHeight), radius, sinTheta * (2.0f * halfHeight)));

		mesh.Vertices.push_back(MakeVertex(
			glm::vec3(cosTheta * radius, -halfHeight, sinTheta * radius), normal, glm::vec2(u, 0.0f)));
	}

	const auto apex = static_cast<uint32_t>(mesh.Vertices.size());
	mesh.Vertices.push_back(MakeVertex(
		glm::vec3(0.0f, halfHeight, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f), glm::vec2(0.5f, 1.0f)));

	for (int segment = 0; segment < segments; ++segment)
	{
		const uint32_t base = static_cast<uint32_t>(segment);
		mesh.Indices.insert(mesh.Indices.end(), { base, apex, base + 1 });
	}

	// Bottom cap.
    constexpr glm::vec3 capNormal(0.0f, -1.0f, 0.0f);
	const auto center = static_cast<uint32_t>(mesh.Vertices.size());
	mesh.Vertices.push_back(MakeVertex(glm::vec3(0.0f, -halfHeight, 0.0f), capNormal, glm::vec2(0.5f, 0.5f)));

	const auto ringStart = static_cast<uint32_t>(mesh.Vertices.size());
	for (int segment = 0; segment <= segments; ++segment)
	{
		const float theta = glm::two_pi<float>() * static_cast<float>(segment) / static_cast<float>(segments);
		const float cosTheta = std::cos(theta);
		const float sinTheta = std::sin(theta);
		mesh.Vertices.push_back(MakeVertex(
			glm::vec3(cosTheta * radius, -halfHeight, sinTheta * radius), capNormal,
			glm::vec2(0.5f + cosTheta * 0.5f, 0.5f + sinTheta * 0.5f)));
	}

	for (int segment = 0; segment < segments; ++segment)
	{
		const uint32_t current = ringStart + static_cast<uint32_t>(segment);
		const uint32_t next = current + 1;
		mesh.Indices.insert(mesh.Indices.end(), { center, current, next });
	}

	return mesh;
}

MeshData BuildCapsule()
{
	constexpr int segments = 32;
	constexpr int capRings = 8;
	constexpr float radius = 0.5f;
	constexpr float cylinderHalfHeight = 0.5f;

	struct Row
	{
		float Height;
		float Radial;
		float NormalRadial;
		float NormalY;
	};

	std::vector<Row> rows;
	rows.reserve(static_cast<size_t>(capRings + 1) * 2);

	// Top hemisphere, from the pole to the cylinder seam.
	for (int ring = 0; ring <= capRings; ++ring)
	{
		const float phi = glm::half_pi<float>() * static_cast<float>(ring) / static_cast<float>(capRings);
		const float sinPhi = std::sin(phi);
		rows.push_back({
			.Height = cylinderHalfHeight + radius * std::cos(phi),
			.Radial = radius * sinPhi,
			.NormalRadial = sinPhi,
			.NormalY = std::cos(phi),
		});
	}

	// Bottom hemisphere, from the cylinder seam to the pole.
	for (int ring = 0; ring <= capRings; ++ring)
	{
		const float phi = glm::half_pi<float>()
			+ glm::half_pi<float>() * static_cast<float>(ring) / static_cast<float>(capRings);
		const float sinPhi = std::sin(phi);
		rows.push_back({
			.Height = -cylinderHalfHeight + radius * std::cos(phi),
			.Radial = radius * sinPhi,
			.NormalRadial = sinPhi,
			.NormalY = std::cos(phi),
		});
	}

	MeshData mesh;
	mesh.Vertices.reserve(rows.size() * (segments + 1));
	mesh.Indices.reserve((rows.size() - 1) * segments * 6);

	for (size_t ring = 0; ring < rows.size(); ++ring)
	{
		const Row& row = rows[ring];
		const float v = 1.0f - static_cast<float>(ring) / static_cast<float>(rows.size() - 1);

		for (int segment = 0; segment <= segments; ++segment)
		{
			const float u = static_cast<float>(segment) / static_cast<float>(segments);
			const float theta = glm::two_pi<float>() * u;
			const float cosTheta = std::cos(theta);
			const float sinTheta = std::sin(theta);

			const glm::vec3 normal(
				row.NormalRadial * cosTheta, row.NormalY, row.NormalRadial * sinTheta);
			mesh.Vertices.push_back(MakeVertex(
				glm::vec3(row.Radial * cosTheta, row.Height, row.Radial * sinTheta),
				normal, glm::vec2(u, v)));
		}
	}

    constexpr auto rowStride = static_cast<uint32_t>(segments + 1);
	for (size_t ring = 0; ring + 1 < rows.size(); ++ring)
	{
		for (int segment = 0; segment < segments; ++segment)
		{
			const uint32_t a = static_cast<uint32_t>(ring) * rowStride + static_cast<uint32_t>(segment);
			const uint32_t b = a + 1;
			const uint32_t c = a + rowStride;
			const uint32_t d = c + 1;

			if (ring > 0)
				mesh.Indices.insert(mesh.Indices.end(), { a, b, d });
			if (ring + 2 < rows.size())
				mesh.Indices.insert(mesh.Indices.end(), { a, d, c });
		}
	}

	return mesh;
}

MeshData BuildTorus()
{
	constexpr int majorSegments = 48;
	constexpr int minorSegments = 24;

    MeshData mesh;
	mesh.Vertices.reserve(static_cast<size_t>(majorSegments + 1) * (minorSegments + 1));
	mesh.Indices.reserve(static_cast<size_t>(majorSegments) * minorSegments * 6);

	for (int major = 0; major <= majorSegments; ++major)
	{
		const float u = static_cast<float>(major) / static_cast<float>(majorSegments);
		const float theta = glm::two_pi<float>() * u;
		const float cosTheta = std::cos(theta);
		const float sinTheta = std::sin(theta);

		for (int minor = 0; minor <= minorSegments; ++minor)
		{
            constexpr float minorRadius = 0.15f;
            constexpr float majorRadius = 0.35f;
		    
            const float v = static_cast<float>(minor) / static_cast<float>(minorSegments);
			const float phi = glm::two_pi<float>() * v;
			const float cosPhi = std::cos(phi);
			const float sinPhi = std::sin(phi);

			const glm::vec3 normal(cosPhi * cosTheta, sinPhi, cosPhi * sinTheta);
			const glm::vec3 position(
				(majorRadius + minorRadius * cosPhi) * cosTheta,
				minorRadius * sinPhi,
				(majorRadius + minorRadius * cosPhi) * sinTheta);
			mesh.Vertices.push_back(MakeVertex(position, normal, glm::vec2(u, v)));
		}
	}

    constexpr auto rowStride = static_cast<uint32_t>(minorSegments + 1);
	for (int major = 0; major < majorSegments; ++major)
	{
		for (int minor = 0; minor < minorSegments; ++minor)
		{
			const uint32_t a = static_cast<uint32_t>(major) * rowStride + static_cast<uint32_t>(minor);
			const uint32_t b = a + rowStride;
			const uint32_t c = a + 1;
			const uint32_t d = b + 1;

			mesh.Indices.insert(mesh.Indices.end(), {
				a, c, d,
				a, d, b,
			});
		}
	}

	return mesh;
}

using MeshBuilder = MeshData (*)();

struct BuiltinMeshEntry
{
	uint64_t HandleValue;
	const char* Name;
	const char* LibraryPath;
	MeshBuilder Build;
};

// Handles are fixed for the lifetime of the asset format so saved scenes
// keep resolving the same mesh. 0x4B42524D45534800 is a "KBRMESH" prefix.
const std::array<BuiltinMeshEntry, 7> BuiltinMeshEntries = {{
	{ .HandleValue = 0x4B42524D45534801ull, .Name = "Cube", .LibraryPath = "Builtin/Meshes/Cube.kbrmesh", .Build = BuildCube },
	{ .HandleValue = 0x4B42524D45534802ull, .Name = "Sphere", .LibraryPath = "Builtin/Meshes/Sphere.kbrmesh", .Build = BuildSphere },
	{ .HandleValue = 0x4B42524D45534803ull, .Name = "Plane", .LibraryPath = "Builtin/Meshes/Plane.kbrmesh", .Build = BuildPlane },
	{ .HandleValue = 0x4B42524D45534804ull, .Name = "Cylinder", .LibraryPath = "Builtin/Meshes/Cylinder.kbrmesh", .Build = BuildCylinder },
	{ .HandleValue = 0x4B42524D45534805ull, .Name = "Cone", .LibraryPath = "Builtin/Meshes/Cone.kbrmesh", .Build = BuildCone },
	{ .HandleValue = 0x4B42524D45534806ull, .Name = "Capsule", .LibraryPath = "Builtin/Meshes/Capsule.kbrmesh", .Build = BuildCapsule },
	{ .HandleValue = 0x4B42524D45534807ull, .Name = "Torus", .LibraryPath = "Builtin/Meshes/Torus.kbrmesh", .Build = BuildTorus },
}};

// Bump when a mesh definition or builder changes so existing engine caches
// regenerate even though the native format version did not change.
constexpr uint32_t BuiltinMeshRevision = 1;
constexpr std::string_view BuiltinRevisionFileName = "Builtin/Meshes/BuiltinMeshes.revision";

bool IsRevisionCurrent(const std::filesystem::path& revisionPath)
{
	std::ifstream stream(revisionPath);
	uint32_t revision = 0;
	return static_cast<bool>(stream >> revision) && revision == BuiltinMeshRevision;
}

bool WriteRevision(const std::filesystem::path& revisionPath)
{
	std::ofstream stream(revisionPath, std::ios::trunc);
	if (!stream)
		return false;

	stream << BuiltinMeshRevision << '\n';
	return stream.good();
}

bool IsArtifactCurrent(const std::filesystem::path& artifactPath)
{
	std::error_code error;
	if (!std::filesystem::is_regular_file(artifactPath, error) || error)
		return false;

	NativeMeshPayload payload;
	return NativeAssetSerializer::DeserializeMesh(artifactPath, payload)
		&& payload.Version == NativeAssetFormatVersion
		&& payload.VertexStride == sizeof(Vertex)
		&& !payload.VertexData.empty()
		&& !payload.Indices.empty();
}

bool WriteArtifact(const BuiltinMeshEntry& entry, const std::filesystem::path& artifactPath)
{
	std::error_code error;
	std::filesystem::create_directories(artifactPath.parent_path(), error);
	if (error)
	{
		Log::CoreError("Could not create the bundled mesh directory {}: {}",
			artifactPath.parent_path().string(), error.message());
		return false;
	}

	MeshData mesh = entry.Build();
	MeshTangents::Generate(mesh.Vertices, mesh.Indices);

	NativeMeshPayload payload{
		.VertexStride = sizeof(Vertex),
	};
	payload.VertexData.resize(mesh.Vertices.size() * sizeof(Vertex));
	std::memcpy(payload.VertexData.data(), mesh.Vertices.data(), payload.VertexData.size());
	payload.Indices = std::move(mesh.Indices);

	if (!NativeAssetSerializer::SerializeMesh(payload, artifactPath))
	{
		Log::CoreError("Could not write the bundled mesh artifact {}", artifactPath.string());
		return false;
	}

	Log::CoreInfo("Wrote bundled mesh artifact {}", artifactPath.string());
	return true;
}

}

std::span<const BuiltinAssets::MeshDefinition> BuiltinAssets::GetMeshDefinitions()
{
	static const std::vector<MeshDefinition> definitions = []()
	{
		std::vector<MeshDefinition> result;
		result.reserve(BuiltinMeshEntries.size());
		for (const BuiltinMeshEntry& entry : BuiltinMeshEntries)
		{
			result.push_back({
				.Handle = AssetHandle(entry.HandleValue),
				.Name = entry.Name,
				.LibraryPath = entry.LibraryPath,
			});
		}
		return result;
	}();

	return definitions;
}

AssetHandle BuiltinAssets::GetMeshHandle(const std::string_view name)
{
	for (const BuiltinMeshEntry& entry : BuiltinMeshEntries)
	{
		if (name == entry.Name)
			return AssetHandle(entry.HandleValue);
	}
	return AssetHandle::Invalid();
}

bool BuiltinAssets::EnsureRegistered(AssetRegistry& registry, const std::filesystem::path& engineCacheRoot)
{
	if (engineCacheRoot.empty())
	{
		Log::CoreWarn("Cannot register bundled assets without an engine cache root");
		return false;
	}

	bool changed = false;

	const std::filesystem::path revisionPath = engineCacheRoot / BuiltinRevisionFileName;
	const bool revisionCurrent = IsRevisionCurrent(revisionPath);
	bool artifactsWritten = revisionCurrent;

	for (const BuiltinMeshEntry& entry : BuiltinMeshEntries)
	{
		const AssetHandle handle(entry.HandleValue);
		const std::filesystem::path libraryPath(entry.LibraryPath);
		const std::filesystem::path artifactPath = engineCacheRoot / libraryPath;

		if (!revisionCurrent || !IsArtifactCurrent(artifactPath))
		{
			if (!WriteArtifact(entry, artifactPath))
				continue;
			changed = true;
			artifactsWritten = true;
		}

		const AssetMetadata metadata{
			.Type = AssetType::Mesh,
			.SourceRoot = AssetSourceRoot::Engine,
			.Filepath = libraryPath,
			.LibraryPath = libraryPath,
			.RootSourceHandle = handle,
			.ParentHandle = AssetHandle::Invalid(),
			.SubAssetKey = {},
			.ImportVersion = NativeAssetFormatVersion,
			.Dependencies = {},
		};

		bool entryChanged = !registry.Contains(handle);
		if (!entryChanged)
		{
			const AssetMetadata& existing = registry.Get(handle);
			entryChanged = existing.Type != metadata.Type
				|| existing.SourceRoot != metadata.SourceRoot
				|| existing.Filepath != metadata.Filepath
				|| existing.LibraryPath != metadata.LibraryPath
				|| existing.RootSourceHandle != metadata.RootSourceHandle
				|| existing.ImportVersion != metadata.ImportVersion;
		}

		if (entryChanged)
		{
			registry.Add(handle, metadata);
			changed = true;
		}
	}

	if (!revisionCurrent && artifactsWritten)
	{
		std::error_code error;
		std::filesystem::create_directories(revisionPath.parent_path(), error);
		if (error || !WriteRevision(revisionPath))
			Log::CoreWarn("Could not write the bundled mesh revision marker {}", revisionPath.string());
	}

	return changed;
}

}
