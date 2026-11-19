#pragma once

#include "Renderer/Terrain/GrassBaker.hpp"
#include "Core/Core.hpp"
#include "Core/UUID.hpp"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>

namespace Kerberos {

class Scene;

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

    [[nodiscard]] const std::unordered_map<UUID, GrassBakedField>& GetBakedFields() const
    {
        return m_BakedFields;
    }

    [[nodiscard]] const GrassBakedField* Find(UUID entity) const;

    /// Increments whenever the baked set or a baked field changes.
    [[nodiscard]] uint64_t GetRevision() const { return m_Revision; }

private:
    Ref<Scene> m_Scene;
    std::unordered_map<UUID, GrassBakedField> m_BakedFields;
    std::unordered_set<UUID> m_Dirty;
    bool m_ForceAll = true;
    uint64_t m_Revision = 0;
};

}
