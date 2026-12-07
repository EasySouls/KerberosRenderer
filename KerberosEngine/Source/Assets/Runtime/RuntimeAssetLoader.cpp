#include "RuntimeAssetLoader.hpp"

#include "Assets/Formats/NativeAssetSerializer.hpp"
#include "Assets/Formats/AnimationFormat.hpp"
#include "Assets/Formats/SkeletonFormat.hpp"
#include "Assets/Importers/CubemapImporter.hpp"
#include "Assets/Importers/MaterialImporter.hpp"
#include "Assets/Prefab.hpp"
#include "AI/AIStateTreeAsset.hpp"
#include "Serialization/PrefabSerializer.hpp"
#include "Renderer/Mesh.hpp"
#include "Renderer/Animation/AnimationClip.hpp"
#include "Renderer/Animation/Skeleton.hpp"
#include "Renderer/Textures/Texture2D.hpp"
#include "Renderer/Textures/TextureCube.hpp"
#include "Renderer/Vertex.hpp"
#include "Profiling/Profilers.hpp"
#include "Renderer/Animation/SkeletalMesh.hpp"
#include "Application.hpp"
#include "Audio/AudioManager.hpp"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <utility>

#include <glm/gtc/quaternion.hpp>

import Kerberos;

namespace Kerberos {

namespace {

constexpr uint32_t MaxVertices = 16 * 1024 * 1024;
constexpr uint32_t MaxIndices = 32 * 1024 * 1024;

template<typename T>
bool Read(std::istream& stream, T& value)
{
	stream.read(reinterpret_cast<char*>(&value), sizeof(T));
	return stream.good();
}

Ref<Mesh> LoadMesh(AssetHandle handle, const std::filesystem::path& path)
{
	KBR_TRACY_FUNCTION();

	NativeMeshPayload native;
	if (NativeAssetSerializer::DeserializeMesh(path, native))
	{
		if (native.VertexStride != sizeof(Vertex) || native.VertexData.size() % sizeof(Vertex) != 0
			|| native.VertexData.size() / sizeof(Vertex) > MaxVertices
			|| native.Indices.size() > MaxIndices)
			return nullptr;
		std::vector<Vertex> vertices(native.VertexData.size() / sizeof(Vertex));
		if (!native.VertexData.empty())
			std::memcpy(vertices.data(), native.VertexData.data(), native.VertexData.size());
		auto mesh = Mesh::Create(path.stem().string(), vertices, native.Indices);
		mesh->GetHandle() = handle;
		return mesh;
	}

	// Legacy .kbrmesh files contain version, vertex count, index count,
	// followed by the four fields of each Vertex.
	std::ifstream stream(path, std::ios::binary | std::ios::ate);
	if (!stream)
		return nullptr;
	const auto end = stream.tellg();
	if (end < 0 || static_cast<uint64_t>(end) > 512ull * 1024ull * 1024ull)
		return nullptr;
	const uint64_t fileSize = static_cast<uint64_t>(end);
	stream.seekg(0);
	uint32_t version = 0, vertexCount = 0, indexCount = 0;
	if (!Read(stream, version) || !Read(stream, vertexCount) || !Read(stream, indexCount)
		|| version == 0 || vertexCount > MaxVertices || indexCount > MaxIndices)
		return nullptr;
	const uint64_t vertexBytes = static_cast<uint64_t>(vertexCount) *
		(sizeof(glm::vec3) + sizeof(glm::vec3) + sizeof(glm::vec4) + sizeof(glm::vec2));
	const uint64_t indexBytes = static_cast<uint64_t>(indexCount) * sizeof(uint32_t);
	if (12ull + vertexBytes + indexBytes != fileSize)
		return nullptr;
	std::vector<Vertex> vertices(vertexCount);
	for (auto& vertex : vertices)
		if (!Read(stream, vertex.Position) || !Read(stream, vertex.Normal)
			|| !Read(stream, vertex.Tangent) || !Read(stream, vertex.TexCoord))
			return nullptr;
	std::vector<uint32_t> indices(indexCount);
	if (indexBytes && !stream.read(reinterpret_cast<char*>(indices.data()), indexBytes))
		return nullptr;
	auto mesh = Mesh::Create(path.stem().string(), vertices, indices);
	mesh->GetHandle() = handle;
	return mesh;
}

Ref<SkeletalMesh> LoadSkeletalMesh(const AssetHandle handle, const std::filesystem::path& path)
{
    KBR_TRACY_FUNCTION();

    NativeMeshPayload native;
    if (NativeAssetSerializer::DeserializeSkeletalMesh(path, native))
    {
        if (native.VertexStride != sizeof(SkinVertex) || native.VertexData.size() % sizeof(SkinVertex) != 0 ||
            native.VertexData.size() / sizeof(SkinVertex) > MaxVertices || native.Indices.size() > MaxIndices)
            return nullptr;
        std::vector<SkinVertex> vertices(native.VertexData.size() / sizeof(SkinVertex));
        if (!native.VertexData.empty())
            std::memcpy(vertices.data(), native.VertexData.data(), native.VertexData.size());
        auto mesh = CreateRef<SkeletalMesh>(path.stem().string(), vertices, native.Indices);
        mesh->GetHandle() = handle;
        return mesh;
    }

	Log::CoreError("Failed to load skeletal mesh artifact: {}", path.string());
    return nullptr;
}

Ref<Skeleton> LoadSkeleton(const AssetHandle handle, const std::filesystem::path& path)
{
    KBR_TRACY_FUNCTION();

    SkeletonFile native;
    if (!NativeAssetSerializer::DeserializeSkeleton(path, native))
        return nullptr;

    std::vector<SkeletonJoint> joints;
    joints.reserve(native.Joints.size());
    for (const auto& source : native.Joints)
    {
        SkeletonJoint joint;
        joint.Name = source.Name;
        joint.Parent = source.ParentJoint;
        joint.SourceNode = source.SourceNode;
        joint.RestTranslation = source.RestTranslation;
        joint.RestRotation = source.RestRotation;
        joint.RestScale = source.RestScale;
        joint.InverseBind = source.InverseBind;
        joints.push_back(std::move(joint));
    }

    auto skeleton = CreateRef<Skeleton>(joints);
    skeleton->GetHandle() = handle;
    return skeleton;
}

Ref<AnimationClip> LoadAnimation(const AssetHandle handle, const std::filesystem::path& path)
{
    KBR_TRACY_FUNCTION();

    AnimationClipFile native;
    if (!NativeAssetSerializer::DeserializeAnimationClip(path, native))
        return nullptr;

    std::vector<AnimationTrack> tracks;
    tracks.reserve(native.Tracks.size());
    for (const auto& source : native.Tracks)
    {
        if (source.JointIndex < 0)
            continue;

        AnimationTrack track;
        track.Joint = static_cast<uint32_t>(source.JointIndex);
        track.Path = static_cast<AnimationPath>(source.Path);
        track.Interpolation = static_cast<AnimationInterpolation>(source.Interpolation);
        track.Times = source.Times;
        track.Values = source.Values;
        track.InTangents = source.InTangents;
        track.OutTangents = source.OutTangents;
        tracks.push_back(std::move(track));
    }

	std::vector<AnimationMarker> markers;
    markers.reserve(native.Markers.size());
    for (const auto& [Time, Name] : native.Markers)
    {
        markers.push_back({ .Time = Time, .Name = Name });
    }
    // Sort markers by time to ensure they are in chronological order
    std::ranges::sort(markers, [](const AnimationMarker& a, const AnimationMarker& b) {
        return a.Time < b.Time;
    });

    std::vector<AnimationEvent> events;
    events.reserve(native.Events.size());
    for (const AnimationEventFile& event : native.Events)
    {
        AnimationEvent runtimeEvent{
            .Time = event.Time,
            .Duration = event.Duration,
            .Name = event.Name,
            .Payload = event.Payload,
            .FireInEditor = event.FireInEditor,
            .MinTriggerWeight = event.MinTriggerWeight,
            .Flags = event.Flags,
        };

        runtimeEvent.Parameters.reserve(event.Parameters.size());
        for (const AnimationEventParameterFile& parameter : event.Parameters)
        {
            runtimeEvent.Parameters.push_back({
                .Name = parameter.Name,
                .Type = static_cast<AnimationEventParameterType>(parameter.Type),
                .BoolValue = parameter.BoolValue,
                .IntValue = parameter.IntValue,
                .FloatValue = parameter.FloatValue,
                .VectorValue = parameter.VectorValue,
                .StringValue = parameter.StringValue,
                .AssetValue = AssetHandle(parameter.AssetValue),
            });
        }

        events.push_back(std::move(runtimeEvent));
    }
    // Sort events by time to ensure they are in chronological order
    std::ranges::sort(events, [](const AnimationEvent& a, const AnimationEvent& b) { return a.Time < b.Time; });

    auto clip = CreateRef<AnimationClip>(native.Name, tracks, native.DurationSeconds,
                                         std::move(markers), std::move(events));
    clip->GetHandle() = handle;
    return clip;
}

AssetHandle FindSubasset(const AssetRegistry* registry, const AssetHandle rootHandle,
	const std::string& key)
{
	if (!registry)
		return AssetHandle::Invalid();

	for (const auto& [handle, metadata] : *registry)
	{
		if (metadata.RootSourceHandle == rootHandle && metadata.SubAssetKey == key)
			return handle;
	}
	return AssetHandle::Invalid();
}

Ref<Prefab> LoadNativePrefab(const AssetHandle handle, const AssetMetadata& metadata,
	const std::filesystem::path& path, const AssetRegistry* registry)
{
	NativeAssetRecord record;
	if (!NativeAssetSerializer::DeserializeRecord(path, record) || record.Kind != "prefab")
		return nullptr;

	GltfSceneManifest manifest;
	const auto manifestPath = path.parent_path() / (path.stem().string() + ".kbrscene");
	if (!NativeAssetSerializer::DeserializeSceneManifest(manifestPath, manifest))
		return nullptr;

	auto prefab = CreateRef<Prefab>();
	prefab->Format = PrefabFormat::Native;
	prefab->Name = path.stem().string();
	prefab->RootLocalIndex = InvalidPrefabLocalIndex;
	prefab->RequiresInstanceRoot = true;
	const AssetHandle rootHandle = metadata.RootSourceHandle.IsValid()
		? metadata.RootSourceHandle : handle;
	std::vector<PrefabLocalIndex> nodeLocalIndices;
	nodeLocalIndices.reserve(manifest.Nodes.size());
	prefab->Entities.reserve(manifest.Nodes.size() * 2);

	for (size_t i = 0; i < manifest.Nodes.size(); ++i)
	{
		const auto& node = manifest.Nodes[i];
		PrefabEntityData entity;
		entity.LocalIndex = static_cast<PrefabLocalIndex>(prefab->Entities.size());
		entity.Name = node.Name;
		entity.Tag = node.Name;
		entity.Transform.Translation = node.Translation;
		entity.Transform.Rotation = glm::eulerAngles(node.Rotation);
		entity.Transform.Scale = node.Scale;
		entity.Transform.WorldTransform = glm::mat4(1.0f);
		entity.Translation = node.Translation;
		entity.EulerRotation = entity.Transform.Rotation;
		nodeLocalIndices.push_back(entity.LocalIndex);
		prefab->Entities.push_back(std::move(entity));
	}

	struct SkinBuild
	{
		bool Valid = false;
		AssetHandle SkeletonAsset = AssetHandle::Invalid();
		PrefabLocalIndex SkeletonLocalIndex = InvalidPrefabLocalIndex;
		std::vector<PrefabLocalIndex> JointLocalIndices;
	};

	std::vector<SkinBuild> skinBuilds(manifest.Skins.size());
	for (size_t skinIndex = 0; skinIndex < manifest.Skins.size(); ++skinIndex)
	{
		const auto& sourceSkin = manifest.Skins[skinIndex];
		SkinBuild build;
		build.SkeletonAsset = FindSubasset(registry, rootHandle, "skeleton:" + std::to_string(skinIndex));
		if (!build.SkeletonAsset.IsValid())
		{
			Log::CoreError("Native prefab {} is missing skeleton subasset {}", path.string(), "skeleton:" + std::to_string(skinIndex));
			skinBuilds[skinIndex] = std::move(build);
			continue;
		}

		int32_t skeletonNode = sourceSkin.SkeletonNode;
		if ((skeletonNode < 0 || static_cast<size_t>(skeletonNode) >= nodeLocalIndices.size())
			&& !sourceSkin.JointNodes.empty())
			skeletonNode = sourceSkin.JointNodes.front();
		if (skeletonNode < 0 || static_cast<size_t>(skeletonNode) >= nodeLocalIndices.size())
		{
			Log::CoreError("Native prefab {} has a skin without a usable skeleton root node", path.string());
			skinBuilds[skinIndex] = std::move(build);
			continue;
		}

		build.SkeletonLocalIndex = nodeLocalIndices[static_cast<size_t>(skeletonNode)];
		build.JointLocalIndices.reserve(sourceSkin.JointNodes.size());
		for (const int32_t jointNode : sourceSkin.JointNodes)
		{
			if (jointNode < 0 || static_cast<size_t>(jointNode) >= nodeLocalIndices.size())
			{
				Log::CoreError("Native prefab {} has an invalid joint node {}", path.string(), jointNode);
				continue;
			}
			build.JointLocalIndices.push_back(nodeLocalIndices[static_cast<size_t>(jointNode)]);
		}

		for (size_t jointIndex = 0; jointIndex < build.JointLocalIndices.size(); ++jointIndex)
			prefab->Entities[build.JointLocalIndices[jointIndex]].JointIndex = static_cast<uint32_t>(jointIndex);

		auto& skeletonEntity = prefab->Entities[build.SkeletonLocalIndex];
		SkinComponentTemplate skinTemplate;
		skinTemplate.SkeletonAsset = build.SkeletonAsset;
		skinTemplate.JointEntityIndices = build.JointLocalIndices;
		skeletonEntity.Skin = std::move(skinTemplate);

		AnimatorComponentTemplate animator;
		animator.SkeletonEntityLocalIndex = build.SkeletonLocalIndex;
		for (const auto& key : sourceSkin.AnimationKeys)
		{
			const AssetHandle clipHandle = FindSubasset(registry, rootHandle, key);
			if (clipHandle.IsValid())
				animator.Clips.push_back(clipHandle);
			else
				Log::CoreWarn("Native prefab {} is missing animation subasset {}", path.string(), key);
		}
		animator.ActiveClip = animator.Clips.empty() ? -1 : 0;
		animator.AutoPlay = false;
		skeletonEntity.Animator = std::move(animator);

		build.Valid = true;
		skinBuilds[skinIndex] = std::move(build);
	}

	for (size_t i = 0; i < manifest.Nodes.size(); ++i)
	{
		const auto& node = manifest.Nodes[i];
		const PrefabLocalIndex nodeLocal = nodeLocalIndices[i];
		{
			auto& nodeEntity = prefab->Entities[nodeLocal];
			nodeEntity.ParentLocalIndex = node.ParentIndex >= 0
				&& static_cast<size_t>(node.ParentIndex) < nodeLocalIndices.size()
				? nodeLocalIndices[static_cast<size_t>(node.ParentIndex)]
				: InvalidPrefabLocalIndex;
			if (nodeEntity.ParentLocalIndex == InvalidPrefabLocalIndex
				&& prefab->RootLocalIndex == InvalidPrefabLocalIndex)
				prefab->RootLocalIndex = nodeEntity.LocalIndex;
		}

		for (const auto& primitive : node.Primitives)
		{
			PrefabEntityData primitiveEntity;
			primitiveEntity.LocalIndex = static_cast<PrefabLocalIndex>(prefab->Entities.size());
			primitiveEntity.Name = node.Name + "_Primitive_" + std::to_string(primitive.PrimitiveIndex);
			primitiveEntity.Tag = primitiveEntity.Name;
			primitiveEntity.ParentLocalIndex = nodeLocal;

			const AssetHandle materialHandle = primitive.MaterialIndex >= 0
				? FindSubasset(registry, rootHandle, "material:" + std::to_string(primitive.MaterialIndex))
				: AssetHandle::Invalid();
			if (primitive.MaterialIndex >= 0 && !materialHandle.IsValid())
				Log::CoreError("Native prefab {} is missing material subasset {}", path.string(), "material:" + std::to_string(primitive.MaterialIndex));

			bool skinned = primitive.Skinned;
			const size_t nodeSkinIndex = node.SkinIndex >= 0 ? static_cast<size_t>(node.SkinIndex) : 0;
			const SkinBuild* skin = nodeSkinIndex < skinBuilds.size() ? &skinBuilds[nodeSkinIndex] : nullptr;

			AssetHandle meshHandle = AssetHandle::Invalid();
			if (skinned)
			{
				const std::string skinnedKey = "skinnedmesh:" + std::to_string(primitive.MeshIndex)
					+ "_" + std::to_string(primitive.PrimitiveIndex);
				meshHandle = FindSubasset(registry, rootHandle, skinnedKey);
				if (!meshHandle.IsValid() || skin == nullptr || !skin->Valid)
				{
					if (!meshHandle.IsValid())
						Log::CoreError("Native prefab {} is missing skinned mesh subasset {}", path.string(), skinnedKey);
					else
						Log::CoreError("Native prefab {} cannot bind skinned primitive {}:{} (missing skin)",
							path.string(), primitive.MeshIndex, primitive.PrimitiveIndex);
					// Fall back to the static mesh artifact when one exists.
					meshHandle = FindSubasset(registry, rootHandle, "mesh:" + std::to_string(primitive.MeshIndex)
						+ "_" + std::to_string(primitive.PrimitiveIndex));
					skinned = false;
				}
			}
			else
			{
				meshHandle = FindSubasset(registry, rootHandle, "mesh:" + std::to_string(primitive.MeshIndex)
					+ "_" + std::to_string(primitive.PrimitiveIndex));
			}

			if (skinned)
			{
				SkinnedMeshComponentTemplate skinnedTemplate;
				skinnedTemplate.MeshAsset = meshHandle;
				skinnedTemplate.SkeletonAsset = skin->SkeletonAsset;
				skinnedTemplate.MaterialAsset = materialHandle;
				skinnedTemplate.SkeletonEntityLocalIndex = skin->SkeletonLocalIndex;
				primitiveEntity.SkinnedMesh = std::move(skinnedTemplate);
			}
			else
			{
				if (meshHandle.IsValid())
				{
					primitiveEntity.StaticMeshAsset = meshHandle;
					primitiveEntity.StaticMaterialAsset = materialHandle;
					primitiveEntity.HasStaticMesh = true;
				}
				else
				{
					Log::CoreError("Native prefab {} is missing mesh subasset {}", path.string(),
						"mesh:" + std::to_string(primitive.MeshIndex) + "_" + std::to_string(primitive.PrimitiveIndex));
				}
			}

			prefab->Entities.push_back(std::move(primitiveEntity));
		}
	}

	for (size_t i = 0; i < prefab->Entities.size(); ++i)
	{
		auto& entity = prefab->Entities[i];
		if (entity.ParentLocalIndex != InvalidPrefabLocalIndex && entity.ParentLocalIndex < prefab->Entities.size())
		{
			prefab->Entities[entity.ParentLocalIndex].Children.push_back(entity.LocalIndex);
		}
	}

	if (prefab->RootLocalIndex == InvalidPrefabLocalIndex && !prefab->Entities.empty())
	{
		prefab->RootLocalIndex = 0;
	}
	prefab->GetHandle() = handle;
	return prefab;
}

Ref<Texture2D> LoadTexture(const AssetHandle handle, const std::filesystem::path& path)
{
	auto texture = Texture2D::FromFile(path);
	if (texture)
		texture->GetHandle() = handle;
	return texture;
}

Ref<Material> LoadMaterial(const std::filesystem::path& path)
{
	// Compatibility reader for authored materials until native material artifacts
	// are emitted by the material pipeline.
	return MaterialImporter::ImportMaterial(path);
}

Ref<Material> LoadNativeMaterial(AssetHandle handle, const std::filesystem::path& path,
	const AssetRegistry* registry, const AssetHandle rootHandle, const std::filesystem::path& libraryRoot)
{
	NativeAssetRecord record;
	if (!NativeAssetSerializer::DeserializeRecord(path, record) || record.Kind != "material")
		return nullptr;

	auto material = CreateRef<Material>();
	material->GetHandle() = handle;
	material->Name = path.stem().string();
	// glTF 2.0 baseColorFactor and emissiveFactor are defined in linear space.
	material->ColorEncoding = ColorEncoding::Linear;

	int baseColorTexture = -1;
	int normalTexture = -1;
	int metallicRoughnessTexture = -1;
	int occlusionTexture = -1;
	int emissiveTexture = -1;
	bool alphaModeSpecified = false;

	std::istringstream stream(record.Data);
	std::string field;
	while (std::getline(stream, field, ';'))
	{
		const auto separator = field.find('=');
		if (separator == std::string::npos)
			continue;
		const std::string key = field.substr(0, separator);
		const std::string value = field.substr(separator + 1);
		if (key == "name")
			material->Name = value;
		else if (key == "metallic")
			material->Params.MetallicFactor = std::stof(value);
		else if (key == "roughness")
			material->Params.RoughnessFactor = std::stof(value);
		else if (key == "baseColor")
		{
			std::istringstream colors(value);
			std::string component;
			float* destination = &material->Params.AlbedoFactor.x;
			for (size_t i = 0; i < 4 && std::getline(colors, component, ','); ++i)
				destination[i] = std::stof(component);
		}
		else if (key == "emissive")
		{
			std::istringstream colors(value);
			std::string component;
			float* destination = &material->EmissiveColor.x;
			for (size_t i = 0; i < 3 && std::getline(colors, component, ','); ++i)
				destination[i] = std::stof(component);
			material->EmissiveIntensity = 1.0f;
			material->Params.Emissive = material->EmissiveColor;
		}
		else if (key == "alphaMode")
		{
			alphaModeSpecified = true;
			if (value == "MASK" || value == "Mask")
				material->AlphaMode = AlphaMode::Mask;
			else if (value == "BLEND" || value == "Blend")
				material->AlphaMode = AlphaMode::Blend;
			else
				material->AlphaMode = AlphaMode::Opaque;
		}
		else if (key == "alphaCutoff")
			material->AlphaCutoff = std::stof(value);
		else if (key == "baseColorTexture")
			baseColorTexture = std::stoi(value);
		else if (key == "normalTexture")
			normalTexture = std::stoi(value);
		else if (key == "metallicRoughnessTexture")
			metallicRoughnessTexture = std::stoi(value);
		else if (key == "occlusionTexture")
			occlusionTexture = std::stoi(value);
		else if (key == "emissiveTexture")
			emissiveTexture = std::stoi(value);
	}

	// Older native material records did not carry an alpha mode.
	// Preserve their previous behavior by treating base-color alpha below one as blended.
	if (!alphaModeSpecified && material->Params.AlbedoFactor.a < 1.0f)
		material->AlphaMode = AlphaMode::Blend;

	const auto loadTexture = [&](const int imageIndex) -> Ref<Texture2D>
	{
		if (imageIndex < 0)
			return nullptr;

		const AssetHandle textureHandle = FindSubasset(registry, rootHandle, "texture:" + std::to_string(imageIndex));
		if (!textureHandle.IsValid() || !registry)
		{
			Log::CoreWarn("Material '{}' references missing texture sub-asset '{}'", material->Name,
				"texture:" + std::to_string(imageIndex));
			return nullptr;
		}

		const AssetMetadata& textureMeta = registry->Get(textureHandle);
		std::filesystem::path texturePath = textureMeta.LibraryPath;
		if (texturePath.is_relative() && !libraryRoot.empty())
			texturePath = libraryRoot / texturePath;

		Ref<Texture2D> texture = LoadTexture(textureHandle, texturePath);
		if (!texture)
			Log::CoreWarn("Failed to load texture '{}' for material '{}'", texturePath.string(), material->Name);
		return texture;
	};

	material->AlbedoTexture = loadTexture(baseColorTexture);
	material->NormalTexture = loadTexture(normalTexture);
	material->MetallicTexture = loadTexture(metallicRoughnessTexture);
	material->RoughnessTexture = material->MetallicTexture;
	material->AOTexture = loadTexture(occlusionTexture);
	material->EmissiveTexture = loadTexture(emissiveTexture);

	return material;
}

}

Ref<Asset> RuntimeAssetLoader::Load(const AssetHandle handle,
	const AssetMetadata& metadata, const std::filesystem::path& path,
	const AssetRegistry* registry, const std::filesystem::path& libraryRoot)
{
	KBR_TRACY_FUNCTION();

	const AssetHandle rootHandle = metadata.RootSourceHandle.IsValid() ? metadata.RootSourceHandle : handle;

	switch (metadata.Type)
	{
		case AssetType::Texture2D:
			return LoadTexture(handle, path);
		case AssetType::TextureCube:
		{
			if (path.extension() == ".ktx2")
				return TextureCube::FromFile(path);

			Ref<TextureCube> cubemap = CubemapImporter::ImportCubemap(path);
			if (cubemap)
				cubemap->GetHandle() = handle;
			return cubemap;
		}
		case AssetType::Material:
		{
			NativeAssetRecord record;
			if (NativeAssetSerializer::DeserializeRecord(path, record))
				return LoadNativeMaterial(handle, path, registry, rootHandle, libraryRoot);
			return LoadMaterial(path);
		}
		case AssetType::Mesh:
			return LoadMesh(handle, path);
		case AssetType::Sound:
			return Application::Get().GetAudioManager()->Load(path);
	    case AssetType::Skeleton:
            return LoadSkeleton(handle, path);
        case AssetType::SkinnedMesh:
            return LoadSkeletalMesh(handle, path);
        case AssetType::Animation:
            return LoadAnimation(handle, path);
		case AssetType::AIStateTree:
		{
			std::string error;
			Ref<AI::AIStateTreeAsset> asset = AI::AIStateTreeAsset::Load(handle, path, &error);
			if (!asset)
				Log::CoreError("Failed to load AI state tree asset '{}': {}", path.string(), error);
			return asset;
		}
		case AssetType::Prefab:
		{
			NativeAssetRecord record;
			if (NativeAssetSerializer::DeserializeRecord(path, record))
				return record.Kind == "prefab"
					? LoadNativePrefab(handle, metadata, path, registry)
					: nullptr;

			// Authored YAML prefabs remain readable; generated native cache
			// prefabs are always recognized by the native record reader above.
			auto prefab = PrefabSerializer::DeserializePrefab(path);
			if (prefab)
				prefab->GetHandle() = handle;
			return prefab;
		}
		default:
            KBRAssert("Runtime asset type {} has no native loader: {}",
                      AssetTypeToString(metadata.Type),
                      path.string());
			Log::CoreError("Runtime asset type {} has no native loader: {}", AssetTypeToString(metadata.Type), path.string());
			return nullptr;
	}
}

}
