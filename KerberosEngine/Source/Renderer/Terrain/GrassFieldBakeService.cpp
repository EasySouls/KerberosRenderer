#include "GrassFieldBakeService.hpp"

#include "Assets/AssetManager.hpp"
#include "Project/Project.hpp"
#include "Renderer/Mesh.hpp"
#include "Renderer/Terrain/GrassGroundSamplerFactory.hpp"
#include "Renderer/Textures/HeightmapLoader.hpp"
#include "Scene/Components.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"
#include "Scene/Components/TerrainComponents.hpp"

#include <memory>
#include <unordered_set>
#include <utility>

import Kerberos;

namespace Kerberos {

namespace {

GrassMeshInstance BuildWorldMeshInstance(const Ref<Mesh>& mesh, const glm::mat4& worldTransform)
{
    GrassMeshInstance instance;

    if (!mesh)
        return instance;

    const auto& vertices = mesh->GetVertices();
    const auto& indices = mesh->GetIndices();
    if (indices.empty())
        return instance;

    instance.WorldPositions.reserve(indices.size());

    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        const uint32_t i0 = indices[i + 0];
        const uint32_t i1 = indices[i + 1];
        const uint32_t i2 = indices[i + 2];

        if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size())
            continue;

        const auto transform = [&](const Vertex& vertex)
        {
            const glm::vec4 position = worldTransform * glm::vec4(vertex.Position, 1.0f);
            return glm::vec3(position);
        };

        instance.WorldPositions.push_back(transform(vertices[i0]));
        instance.WorldPositions.push_back(transform(vertices[i1]));
        instance.WorldPositions.push_back(transform(vertices[i2]));
    }

    return instance;
}

GrassBakedField BakeField(const GrassFieldComponent& field,
                          const TransformComponent& transform)
{
    GrassGroundSamplerDesc samplerDesc;
    samplerDesc.Source = field.GroundSource;
    samplerDesc.PlaneY = field.PlaneUseEntityHeight
        ? transform.WorldTransform[3].y
        : field.PlaneY;

    const glm::vec2 fieldCenter(transform.WorldTransform[3].x, transform.WorldTransform[3].z);

    const Ref<Project> project = Project::GetActive();
    if (project && project->GetAssetManager())
    {
        const bool wantsHeightmap =
            field.GroundSource == GrassGroundSource::Heightmap ||
            field.GroundSource == GrassGroundSource::Auto;

        if (wantsHeightmap && field.Heightmap.IsValid())
        {
            if (const auto artifactPath = AssetManager::GetArtifactPath(field.Heightmap))
            {
                samplerDesc.Heightmap = HeightmapLoader::LoadHeightmapKtx2(artifactPath.value());
            }
            else
            {
                Log::CoreWarn("Grass field heightmap asset {} has no imported artifact",
                              static_cast<uint64_t>(field.Heightmap));
            }

            samplerDesc.HeightmapDesc.Origin = fieldCenter - field.HeightmapWorldSize * 0.5f;
            samplerDesc.HeightmapDesc.WorldSize = field.HeightmapWorldSize;
            samplerDesc.HeightmapDesc.HeightScale = field.HeightScale;
            samplerDesc.HeightmapDesc.HeightOffset = field.HeightOffset;
            samplerDesc.HeightmapDesc.FlipY = field.HeightmapFlipY;
            samplerDesc.HeightmapDesc.ClampToEdge = field.HeightmapClampToEdge;
        }

        const bool wantsMesh =
            field.GroundSource == GrassGroundSource::Mesh ||
            field.GroundSource == GrassGroundSource::Auto;

        if (wantsMesh && field.GroundMesh.IsValid() && AssetManager::IsAssetHandleValid(field.GroundMesh))
        {
            const Ref<Mesh> mesh = AssetManager::GetAsset<Mesh>(field.GroundMesh);
            GrassMeshInstance instance = BuildWorldMeshInstance(mesh, transform.WorldTransform);
            if (!instance.WorldPositions.empty())
                samplerDesc.Meshes.push_back(std::move(instance));
        }
    }

    std::string samplerError;
    std::unique_ptr<GrassGroundSampler> sampler = CreateGroundSampler(std::move(samplerDesc), &samplerError);
    if (!sampler)
    {
        GrassBakedField result;
        result.Success = false;
        result.Error = samplerError;
        return result;
    }

    GrassBakeParams params;
    params.Size = field.Size;
    params.Seed = field.Seed;
    params.Density = field.Density;
    params.MaxResolution = field.BakeResolution;
    params.Lod0Distance = field.LOD0Distance;
    params.Lod1Distance = field.LOD1Distance;

    return BakeGrassField(transform.WorldTransform, params, *sampler);
}

GrassFieldRenderSettings BuildRenderSettings(const GrassFieldComponent& field)
{
    GrassFieldRenderSettings settings;
    settings.BladeHeight = field.BladeHeight;
    settings.BladeWidth = field.BladeWidth;
    settings.BladeCurvature = field.BladeCurvature;
    settings.BladeSegments = field.BladeSegments;
    settings.BaseColor = field.BaseColor;
    settings.TipColor = field.TipColor;
    settings.ColorVariation = field.ColorVariation;
    settings.WindStrength = field.WindStrength;
    settings.WindSpeed = field.WindSpeed;
    settings.GustStrength = field.GustStrength;
    settings.FlutterStrength = field.FlutterStrength;
    settings.WindDirection = glm::vec2(1.0f, 0.0f);
    settings.NoiseScale = 0.1f;
    settings.DensityScale = 1.0f;
    settings.LOD0Distance = field.LOD0Distance;
    settings.LOD1Distance = field.LOD1Distance;
    settings.CullDistance = field.CullDistance;

    return settings;
}

}

const GrassBakeData* GrassFieldBakeService::Find(const UUID entity) const
{
    const auto it = m_BakeData.find(entity);
    return it != m_BakeData.end() ? &it->second : nullptr;
}

void GrassFieldBakeService::Update(const Ref<Scene>& scene)
{
    if (!scene)
    {
        Reset();
        return;
    }

    if (m_Scene.get() != scene.get())
    {
        m_Scene = scene;
        m_BakeData.clear();
        m_Dirty.clear();
        m_ForceAll = true;
        ++m_Revision;
    }

    std::unordered_set<UUID> seen;
    bool changed = false;

    const auto view = scene->GetRegistry().view<GrassFieldComponent, TransformComponent>();
    for (const entt::entity handle : view)
    {
        Entity entity(handle, scene.get());
        const UUID id = entity.GetUUID();
        const auto& field = entity.GetComponent<GrassFieldComponent>();
        const auto& transform = entity.GetComponent<TransformComponent>();

        seen.insert(id);

        if (!field.Enabled)
        {
            changed = changed || m_BakeData.contains(id);
            if (m_BakeData.erase(id) > 0)
                changed = true;
            continue;
        }

        const bool dirty = m_ForceAll || m_Dirty.contains(id) || !m_BakeData.contains(id);
        if (!dirty)
            continue;

        GrassBakedField baked = BakeField(field, transform);
        
        if (baked.Success)
        {
            GrassFieldRenderSettings renderSettings = BuildRenderSettings(field);
            GrassBakeData bakeData{ .BakedField = std::move(baked), .RenderSettings = std::move(renderSettings) };
            
            m_BakeData[id] = std::move(bakeData);
            changed = true;
        }
        else
        {
            m_BakeData.erase(id);
            changed = true;
            Log::CoreError("Grass bake failed for entity {}: {}",
                           static_cast<uint64_t>(id),
                           baked.Error);
        }

        m_Dirty.erase(id);
    }

    for (auto it = m_BakeData.begin(); it != m_BakeData.end();)
    {
        if (!seen.contains(it->first))
        {
            it = m_BakeData.erase(it);
            changed = true;
        }
        else
        {
            ++it;
        }
    }

    m_ForceAll = false;

    if (changed)
        ++m_Revision;
}

void GrassFieldBakeService::Reset()
{
    if (m_Scene || !m_BakeData.empty())
        ++m_Revision;

    m_Scene.reset();
    m_BakeData.clear();
    m_Dirty.clear();
    m_ForceAll = true;
}

void GrassFieldBakeService::MarkDirty(const UUID entity)
{
    if (entity.IsValid())
        m_Dirty.insert(entity);
}

void GrassFieldBakeService::MarkAllDirty()
{
    m_ForceAll = true;
}

}
