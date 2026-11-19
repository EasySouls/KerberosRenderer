#pragma once

#include "Renderer/Terrain/GrassBaker.hpp"
#include "Core/Core.hpp"
#include "Core/UUID.hpp"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace Kerberos {

class Scene;

struct GrassFieldRenderSettings
{
    float BladeHeight = 0.6f;
    float BladeWidth = 0.03f;
    float BladeCurvature = 0.35f;
    uint32_t BladeSegments = 3;

    glm::vec4 BaseColor{ 0.05f, 0.12f, 0.03f, 1.0f };
    glm::vec4 TipColor{ 0.35f, 0.55f, 0.15f, 1.0f };
    float ColorVariation = 0.15f;

    glm::vec2 WindDirection{ 1.0f, 0.0f };
    float WindStrength = 0.35f;
    float WindSpeed = 1.0f;
    float GustStrength = 0.8f;
    float FlutterStrength = 0.15f;
    float NoiseScale = 0.1f;
    float DensityScale = 1.0f;

    float LOD0Distance = 35.0f;
    float LOD1Distance = 100.0f;
    float CullDistance = 150.0f;
};

struct GrassBakeData
{
    GrassBakedField BakedField;
    GrassFieldRenderSettings RenderSettings;
};

/// Owns the CPU bake cache for grass fields in one scene.
/// Source assets are resolved here, the renderer only consumes GrassBakedField.
class GrassFieldBakeService
{
public:
    /// Scans the scene and bakes fields that are new, dirty, or forced.
    void Update(const Ref<Scene>& scene);

    void Reset();

    /// Marks one field for rebake on the next Update.
    void MarkDirty(UUID entity);

    /// Marks every field for rebake on the next Update.
    void MarkAllDirty();

    [[nodiscard]] const std::unordered_map<UUID, GrassBakeData>& GetBakeData() const
    {
        return m_BakeData;
    }

    [[nodiscard]] const GrassBakeData* Find(UUID entity) const;
    
    /// Increments whenever the baked set or a baked field changes.
    [[nodiscard]] uint64_t GetRevision() const { return m_Revision; }

private:
    Ref<Scene> m_Scene;
    std::unordered_map<UUID, GrassBakeData> m_BakeData;
    std::unordered_set<UUID> m_Dirty;
    bool m_ForceAll = true;
    uint64_t m_Revision = 0;
};

}
