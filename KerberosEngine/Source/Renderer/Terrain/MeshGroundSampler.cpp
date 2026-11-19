#include "MeshGroundSampler.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Kerberos {

namespace {

constexpr float kEpsilon = 1.0e-6f;

glm::vec2 FootprintAabbMin(const GrassFieldFootprint& footprint)
{
    const glm::vec2 half = footprint.Size * 0.5f;
    return footprint.Center
        - glm::abs(footprint.AxisX) * half.x
        - glm::abs(footprint.AxisZ) * half.y;
}

glm::vec2 FootprintAabbMax(const GrassFieldFootprint& footprint)
{
    const glm::vec2 half = footprint.Size * 0.5f;
    return footprint.Center
        + glm::abs(footprint.AxisX) * half.x
        + glm::abs(footprint.AxisZ) * half.y;
}

bool RayTriangle(const glm::vec3& origin,
                 const glm::vec3& direction,
                 const glm::vec3& a,
                 const glm::vec3& b,
                 const glm::vec3& c,
                 float& outT)
{
    const glm::vec3 edge1 = b - a;
    const glm::vec3 edge2 = c - a;
    const glm::vec3 p = glm::cross(direction, edge2);
    const float determinant = glm::dot(edge1, p);

    if (std::abs(determinant) < kEpsilon)
        return false;

    const float inverseDeterminant = 1.0f / determinant;
    const glm::vec3 s = origin - a;
    const float u = glm::dot(s, p) * inverseDeterminant;
    if (u < 0.0f || u > 1.0f)
        return false;

    const glm::vec3 q = glm::cross(s, edge1);
    const float v = glm::dot(direction, q) * inverseDeterminant;
    if (v < 0.0f || u + v > 1.0f)
        return false;

    outT = glm::dot(edge2, q) * inverseDeterminant;
    return outT > kEpsilon;
}

}

struct MeshGroundSampler::Impl
{
    struct Triangle
    {
        glm::vec3 A{ 0.0f };
        glm::vec3 B{ 0.0f };
        glm::vec3 C{ 0.0f };
        glm::vec3 Normal{ 0.0f, 1.0f, 0.0f };
    };

    struct Grid
    {
        glm::vec2 Min{ 0.0f };
        float CellSize = 2.0f;
        glm::ivec2 Dims{ 0, 0 };
        std::vector<uint32_t> CellOffsets;
        std::vector<uint32_t> CellTriangles;
        float RayStartY = 0.0f;
        bool Built = false;
    };

    std::vector<GrassMeshInstance> Meshes;
    std::vector<Triangle> Triangles;
    Grid Grid;
};

MeshGroundSampler::MeshGroundSampler(std::vector<GrassMeshInstance> meshes)
    : m_Impl(std::make_unique<Impl>())
{
    m_Impl->Meshes = std::move(meshes);
}

MeshGroundSampler::~MeshGroundSampler() = default;

MeshGroundSampler::MeshGroundSampler(MeshGroundSampler&&) noexcept = default;

MeshGroundSampler& MeshGroundSampler::operator=(MeshGroundSampler&&) noexcept = default;

void MeshGroundSampler::Prepare(const GrassFieldFootprint& footprint)
{
    Impl& impl = *m_Impl;
    impl.Triangles.clear();
    impl.Grid = {};

    float maxTriangleY = std::numeric_limits<float>::lowest();

    for (const GrassMeshInstance& mesh : impl.Meshes)
    {
        if (mesh.WorldPositions.size() < 3 || mesh.WorldPositions.size() % 3 != 0)
            continue;

        for (size_t i = 0; i + 2 < mesh.WorldPositions.size(); i += 3)
        {
            const glm::vec3& a = mesh.WorldPositions[i + 0];
            const glm::vec3& b = mesh.WorldPositions[i + 1];
            const glm::vec3& c = mesh.WorldPositions[i + 2];

            glm::vec3 normal = glm::cross(b - a, c - a);
            const float normalLengthSq = glm::dot(normal, normal);
            if (normalLengthSq < kEpsilon * kEpsilon)
                continue;

            normal /= std::sqrt(normalLengthSq);
            if (normal.y < 0.0f)
                normal = -normal;

            impl.Triangles.push_back({ .A = a, .B = b, .C = c, .Normal = normal });
            maxTriangleY = std::max(maxTriangleY, std::max(a.y, std::max(b.y, c.y)));
        }
    }

    impl.Grid.Built = true;

    if (impl.Triangles.empty())
        return;

    const glm::vec2 footprintMin = FootprintAabbMin(footprint);
    const glm::vec2 footprintMax = FootprintAabbMax(footprint);

    impl.Grid.Min = footprintMin;
    impl.Grid.CellSize = std::max(0.5f, std::max(footprint.Size.x, footprint.Size.y) / 64.0f);
    impl.Grid.RayStartY = maxTriangleY + 1.0f;

    const glm::vec2 gridExtent = glm::max(footprintMax - footprintMin, glm::vec2(kEpsilon));
    impl.Grid.Dims = glm::ivec2(
        std::max(1, static_cast<int>(std::ceil(gridExtent.x / impl.Grid.CellSize))),
        std::max(1, static_cast<int>(std::ceil(gridExtent.y / impl.Grid.CellSize))));

    const size_t cellCount = static_cast<size_t>(impl.Grid.Dims.x) * impl.Grid.Dims.y;
    std::vector<uint32_t> counts(cellCount, 0);

    const auto cellRange = [&](const Impl::Triangle& triangle,
                               glm::ivec2& outMin,
                               glm::ivec2& outMax) -> bool
    {
        const glm::vec2 triMin(
            std::min(triangle.A.x, std::min(triangle.B.x, triangle.C.x)),
            std::min(triangle.A.z, std::min(triangle.B.z, triangle.C.z)));
        const glm::vec2 triMax(
            std::max(triangle.A.x, std::max(triangle.B.x, triangle.C.x)),
            std::max(triangle.A.z, std::max(triangle.B.z, triangle.C.z)));

        const glm::vec2 gridMax = impl.Grid.Min +
            glm::vec2(static_cast<float>(impl.Grid.Dims.x),
                      static_cast<float>(impl.Grid.Dims.y)) * impl.Grid.CellSize;

        if (triMax.x < impl.Grid.Min.x || triMin.x > gridMax.x ||
            triMax.y < impl.Grid.Min.y || triMin.y > gridMax.y)
        {
            return false;
        }

        outMin = glm::ivec2(
            static_cast<int>(std::floor((triMin.x - impl.Grid.Min.x) / impl.Grid.CellSize)),
            static_cast<int>(std::floor((triMin.y - impl.Grid.Min.y) / impl.Grid.CellSize)));
        outMax = glm::ivec2(
            static_cast<int>(std::floor((triMax.x - impl.Grid.Min.x) / impl.Grid.CellSize)),
            static_cast<int>(std::floor((triMax.y - impl.Grid.Min.y) / impl.Grid.CellSize)));

        outMin = glm::clamp(outMin, glm::ivec2(0), impl.Grid.Dims - glm::ivec2(1));
        outMax = glm::clamp(outMax, glm::ivec2(0), impl.Grid.Dims - glm::ivec2(1));
        return true;
    };

    for (const Impl::Triangle& triangle : impl.Triangles)
    {
        glm::ivec2 minCell;
        glm::ivec2 maxCell;
        if (!cellRange(triangle, minCell, maxCell))
            continue;

        for (int y = minCell.y; y <= maxCell.y; ++y)
        {
            for (int x = minCell.x; x <= maxCell.x; ++x)
                ++counts[static_cast<size_t>(y) * impl.Grid.Dims.x + x];
        }
    }

    impl.Grid.CellOffsets.resize(cellCount + 1);
    impl.Grid.CellOffsets[0] = 0;
    for (size_t i = 0; i < cellCount; ++i)
        impl.Grid.CellOffsets[i + 1] = impl.Grid.CellOffsets[i] + counts[i];

    impl.Grid.CellTriangles.resize(impl.Grid.CellOffsets.back());
    std::vector<uint32_t> cursor = impl.Grid.CellOffsets;

    for (uint32_t triangleIndex = 0; triangleIndex < impl.Triangles.size(); ++triangleIndex)
    {
        glm::ivec2 minCell;
        glm::ivec2 maxCell;
        if (!cellRange(impl.Triangles[triangleIndex], minCell, maxCell))
            continue;

        for (int y = minCell.y; y <= maxCell.y; ++y)
        {
            for (int x = minCell.x; x <= maxCell.x; ++x)
            {
                const size_t cellIndex = static_cast<size_t>(y) * impl.Grid.Dims.x + x;
                impl.Grid.CellTriangles[cursor[cellIndex]++] = triangleIndex;
            }
        }
    }
}

GrassGroundSample MeshGroundSampler::Sample(const glm::vec2 worldXZ) const
{
    const Impl& impl = *m_Impl;
    if (!impl.Grid.Built || impl.Grid.Dims.x <= 0 || impl.Grid.Dims.y <= 0 ||
        impl.Triangles.empty())
    {
        return {};
    }

    const glm::ivec2 cell(
        static_cast<int>(std::floor((worldXZ.x - impl.Grid.Min.x) / impl.Grid.CellSize)),
        static_cast<int>(std::floor((worldXZ.y - impl.Grid.Min.y) / impl.Grid.CellSize)));

    if (cell.x < 0 || cell.y < 0 || cell.x >= impl.Grid.Dims.x || cell.y >= impl.Grid.Dims.y)
        return {};

    const size_t cellIndex = static_cast<size_t>(cell.y) * impl.Grid.Dims.x + cell.x;
    const uint32_t begin = impl.Grid.CellOffsets[cellIndex];
    const uint32_t end = impl.Grid.CellOffsets[cellIndex + 1];

    const glm::vec3 origin(worldXZ.x, impl.Grid.RayStartY, worldXZ.y);
    constexpr glm::vec3 direction(0.0f, -1.0f, 0.0f);

    float bestT = std::numeric_limits<float>::max();
    const Impl::Triangle* bestTriangle = nullptr;

    for (uint32_t i = begin; i < end; ++i)
    {
        const Impl::Triangle& triangle = impl.Triangles[impl.Grid.CellTriangles[i]];
        float t = 0.0f;
        if (RayTriangle(origin, direction, triangle.A, triangle.B, triangle.C, t) && t < bestT)
        {
            bestT = t;
            bestTriangle = &triangle;
        }
    }

    if (!bestTriangle)
        return {};

    return { .Height = origin.y - bestT, .Normal = bestTriangle->Normal, .IsValid = true };
}

std::string_view MeshGroundSampler::GetName() const
{
    return "Mesh";
}

size_t MeshGroundSampler::GetTriangleCount() const
{
    return m_Impl ? m_Impl->Triangles.size() : 0;
}

}
