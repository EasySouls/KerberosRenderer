#include "Renderer/Terrain/GrassBaker.hpp"
#include "Renderer/Terrain/GrassFieldBakeService.hpp"
#include "Renderer/Terrain/GrassFieldFootprint.hpp"
#include "Renderer/Terrain/GrassGroundSampler.hpp"
#include "Renderer/Terrain/GrassGroundSamplerFactory.hpp"
#include "Renderer/Terrain/GrassHeightField.hpp"
#include "Renderer/Terrain/HeightmapGroundSampler.hpp"
#include "Renderer/Terrain/MeshGroundSampler.hpp"
#include "Renderer/Terrain/PlaneGroundSampler.hpp"
#include "Renderer/Textures/HeightmapLoader.hpp"
#include "Scene/Components.hpp"
#include "Scene/Entity.hpp"
#include "Scene/Scene.hpp"
#include "Scene/Components/TerrainComponents.hpp"
#include "Serialization/SceneSerializer.hpp"

#include <gtest/gtest.h>

#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstring>
#include <limits>
#include <string_view>
#include <vector>

import Kerberos;

using namespace Kerberos;

namespace
{
    HeightmapData MakeHeightmap(const std::vector<float>& values,
                                const uint32_t width,
                                const uint32_t height)
    {
        HeightmapData data;
        data.Width = width;
        data.Height = height;
        data.Values = values;
        return data;
    }

    HeightmapGroundSamplerDesc MakeHeightmapDesc()
    {
        HeightmapGroundSamplerDesc desc;
        desc.Origin = glm::vec2(-10.0f, -10.0f);
        desc.WorldSize = glm::vec2(20.0f, 20.0f);
        return desc;
    }

    std::vector<glm::vec3> MakeQuad(const float minX,
                                    const float maxX,
                                    const float minZ,
                                    const float maxZ,
                                    const float y)
    {
        return {
            { minX, y, minZ }, { maxX, y, minZ }, { maxX, y, maxZ },
            { minX, y, minZ }, { maxX, y, maxZ }, { minX, y, maxZ }
        };
    }

    std::vector<glm::vec3> MakeSlopedQuad(const float minX,
                                         const float maxX,
                                         const float minZ,
                                         const float maxZ,
                                         const float minY,
                                         const float maxY)
    {
        return {
            { minX, minY, minZ }, { maxX, minY, minZ }, { maxX, maxY, maxZ },
            { minX, minY, minZ }, { maxX, maxY, maxZ }, { minX, maxY, maxZ }
        };
    }

    class SlopeSampler final : public GrassGroundSampler
    {
    public:
        explicit SlopeSampler(const float gradient)
            : m_Gradient(gradient)
        {
        }

        void Prepare(const GrassFieldFootprint&) override {}

        [[nodiscard]] GrassGroundSample Sample(const glm::vec2 worldXZ) const override
        {
            return { .Height = worldXZ.x * m_Gradient, .Normal = glm::vec3(0.0f, 1.0f, 0.0f), .IsValid = true };
        }

        [[nodiscard]] std::string_view GetName() const override { return "Slope"; }

    private:
        float m_Gradient = 0.0f;
    };

    class InvalidSampler final : public GrassGroundSampler
    {
    public:
        void Prepare(const GrassFieldFootprint&) override {}
        [[nodiscard]] GrassGroundSample Sample(glm::vec2) const override { return {}; }
        [[nodiscard]] std::string_view GetName() const override { return "Invalid"; }
    };

    GrassBakeParams MakeBakeParams()
    {
        GrassBakeParams params;
        params.Size = glm::vec2(20.0f, 20.0f);
        params.Seed = 1234;
        params.Density = 20.0f;
        params.MaxResolution = 32;
        params.Supersample = false;
        params.ChunkSizeMeters = 8;
        return params;
    }

    constexpr glm::mat4 kIdentity{ 1.0f };
}

TEST(GrassFieldFootprint, MapsLocalUVToWorldAndBack)
{
    GrassFieldFootprint footprint;
    footprint.Center = glm::vec2(10.0f, 20.0f);
    footprint.Size = glm::vec2(20.0f, 10.0f);

    const glm::vec2 center = footprint.LocalUVToWorldXZ(glm::vec2(0.5f, 0.5f));
    EXPECT_NEAR(center.x, 10.0f, 1.0e-5f);
    EXPECT_NEAR(center.y, 20.0f, 1.0e-5f);

    const glm::vec2 minCorner = footprint.LocalUVToWorldXZ(glm::vec2(0.0f, 0.0f));
    EXPECT_NEAR(minCorner.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(minCorner.y, 15.0f, 1.0e-5f);

    const glm::vec2 maxCorner = footprint.LocalUVToWorldXZ(glm::vec2(1.0f, 1.0f));
    EXPECT_NEAR(maxCorner.x, 20.0f, 1.0e-5f);
    EXPECT_NEAR(maxCorner.y, 25.0f, 1.0e-5f);

    const glm::vec2 uv = footprint.WorldXZToLocalUV(glm::vec2(0.0f, 15.0f));
    EXPECT_NEAR(uv.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(uv.y, 0.0f, 1.0e-5f);

    EXPECT_TRUE(footprint.ContainsWorldXZ(glm::vec2(10.0f, 20.0f)));
    EXPECT_FALSE(footprint.ContainsWorldXZ(glm::vec2(-1.0f, 20.0f)));
}

TEST(GrassFieldFootprint, SupportsYawAndScale)
{
    const glm::mat4 world =
        glm::translate(glm::mat4(1.0f), glm::vec3(5.0f, 0.0f, 7.0f)) *
        glm::rotate(glm::mat4(1.0f), glm::radians(90.0f), glm::vec3(0.0f, 1.0f, 0.0f)) *
        glm::scale(glm::mat4(1.0f), glm::vec3(2.0f));

    const GrassFieldFootprint footprint =
        GrassFieldFootprint::MakeFootprint(world, glm::vec2(10.0f, 10.0f));

    EXPECT_NEAR(footprint.Center.x, 5.0f, 1.0e-5f);
    EXPECT_NEAR(footprint.Center.y, 7.0f, 1.0e-5f);
    EXPECT_NEAR(footprint.Size.x, 20.0f, 1.0e-5f);
    EXPECT_NEAR(footprint.Size.y, 20.0f, 1.0e-5f);

    // +90 degrees around Y maps local +X to world -Z and local +Z to world +X.
    EXPECT_NEAR(footprint.AxisX.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(footprint.AxisX.y, -1.0f, 1.0e-5f);
    EXPECT_NEAR(footprint.AxisZ.x, 1.0f, 1.0e-5f);
    EXPECT_NEAR(footprint.AxisZ.y, 0.0f, 1.0e-5f);

    const glm::vec2 worldPoint = footprint.LocalUVToWorldXZ(glm::vec2(1.0f, 0.5f));
    EXPECT_NEAR(worldPoint.x, 5.0f, 1.0e-5f);
    EXPECT_NEAR(worldPoint.y, -3.0f, 1.0e-5f);
}

TEST(GrassHeightField, BilinearSampling)
{
    GrassHeightField heightfield;
    heightfield.Width = 2;
    heightfield.Height = 2;
    heightfield.Texels = {
        { 0.0f, 0.0f, 1.0f, 0.0f },
        { 1.0f, 0.0f, 1.0f, 0.0f },
        { 2.0f, 0.0f, 1.0f, 0.0f },
        { 3.0f, 0.0f, 1.0f, 0.0f }
    };

    EXPECT_NEAR(heightfield.SampleHeightNormal(glm::vec2(0.0f, 0.0f)).x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(heightfield.SampleHeightNormal(glm::vec2(1.0f, 1.0f)).x, 3.0f, 1.0e-5f);
    EXPECT_NEAR(heightfield.SampleHeightNormal(glm::vec2(0.5f, 0.5f)).x, 1.5f, 1.0e-5f);

    const glm::vec3 normal = heightfield.SampleNormal(glm::vec2(0.5f, 0.5f));
    EXPECT_NEAR(normal.x, 0.0f, 1.0e-5f);
    EXPECT_NEAR(normal.y, 1.0f, 1.0e-5f);
    EXPECT_NEAR(normal.z, 0.0f, 1.0e-5f);
}

TEST(GrassGroundSampler, PlaneIsConstant)
{
    const PlaneGroundSampler sampler(5.0f);

    const GrassGroundSample a = sampler.Sample(glm::vec2(-100.0f, 50.0f));
    const GrassGroundSample b = sampler.Sample(glm::vec2(100.0f, -50.0f));

    EXPECT_TRUE(a.IsValid);
    EXPECT_TRUE(b.IsValid);
    EXPECT_NEAR(a.Height, 5.0f, 1.0e-5f);
    EXPECT_NEAR(b.Height, 5.0f, 1.0e-5f);
    EXPECT_NEAR(a.Normal.y, 1.0f, 1.0e-5f);
}

TEST(GrassGroundSampler, HeightmapSamplesWorldSpace)
{
    const HeightmapGroundSampler sampler(
        MakeHeightmap({ 0.0f, 1.0f, 2.0f, 3.0f }, 2, 2),
        MakeHeightmapDesc());

    EXPECT_NEAR(sampler.Sample(glm::vec2(-10.0f, -10.0f)).Height, 0.0f, 1.0e-5f);
    EXPECT_NEAR(sampler.Sample(glm::vec2(0.0f, 0.0f)).Height, 1.5f, 1.0e-5f);
    EXPECT_NEAR(sampler.Sample(glm::vec2(10.0f, 10.0f)).Height, 3.0f, 1.0e-5f);
}

TEST(GrassGroundSampler, HeightmapSupportsFlipScaleAndClamp)
{
    HeightmapGroundSamplerDesc desc = MakeHeightmapDesc();

    {
        HeightmapGroundSampler sampler(
            MakeHeightmap({ 0.0f, 1.0f, 2.0f, 3.0f }, 2, 2), desc);
        EXPECT_NEAR(sampler.Sample(glm::vec2(10.0f, 10.0f)).Height, 3.0f, 1.0e-5f);
    }

    desc.FlipY = true;
    {
        HeightmapGroundSampler sampler(
            MakeHeightmap({ 0.0f, 1.0f, 2.0f, 3.0f }, 2, 2), desc);
        EXPECT_NEAR(sampler.Sample(glm::vec2(-10.0f, -10.0f)).Height, 2.0f, 1.0e-5f);
        EXPECT_NEAR(sampler.Sample(glm::vec2(10.0f, 10.0f)).Height, 1.0f, 1.0e-5f);
    }

    desc.FlipY = false;
    desc.HeightScale = 2.0f;
    desc.HeightOffset = 5.0f;
    {
        HeightmapGroundSampler sampler(
            MakeHeightmap({ 0.0f, 1.0f, 2.0f, 3.0f }, 2, 2), desc);
        EXPECT_NEAR(sampler.Sample(glm::vec2(-10.0f, -10.0f)).Height, 5.0f, 1.0e-5f);
        EXPECT_NEAR(sampler.Sample(glm::vec2(10.0f, 10.0f)).Height, 11.0f, 1.0e-5f);
    }

    desc.HeightScale = 1.0f;
    desc.HeightOffset = 0.0f;
    desc.ClampToEdge = false;
    {
        HeightmapGroundSampler sampler(
            MakeHeightmap({ 0.0f, 1.0f, 2.0f, 3.0f }, 2, 2), desc);
        EXPECT_FALSE(sampler.Sample(glm::vec2(-20.0f, 0.0f)).IsValid);
        EXPECT_FALSE(sampler.Sample(glm::vec2(0.0f, 20.0f)).IsValid);
    }
}

TEST(GrassGroundSampler, MeshRaycastsAndFindsHoles)
{
    std::vector<GrassMeshInstance> meshes;
    meshes.push_back({ MakeQuad(-5.0f, 5.0f, -5.0f, 5.0f, 2.0f) });

    MeshGroundSampler sampler(std::move(meshes));
    GrassFieldFootprint footprint;
    footprint.Size = glm::vec2(20.0f, 20.0f);
    sampler.Prepare(footprint);

    const GrassGroundSample hit = sampler.Sample(glm::vec2(0.0f, 0.0f));
    EXPECT_TRUE(hit.IsValid);
    EXPECT_NEAR(hit.Height, 2.0f, 1.0e-4f);
    EXPECT_NEAR(hit.Normal.y, 1.0f, 1.0e-4f);

    const GrassGroundSample miss = sampler.Sample(glm::vec2(6.0f, 0.0f));
    EXPECT_FALSE(miss.IsValid);
}

TEST(GrassGroundSampler, MeshUsesHighestSurface)
{
    std::vector<GrassMeshInstance> meshes;
    meshes.push_back({ MakeQuad(-5.0f, 5.0f, -5.0f, 5.0f, 1.0f) });
    meshes.push_back({ MakeQuad(-5.0f, 5.0f, -5.0f, 5.0f, 3.0f) });

    MeshGroundSampler sampler(std::move(meshes));
    GrassFieldFootprint footprint;
    footprint.Size = glm::vec2(20.0f, 20.0f);
    sampler.Prepare(footprint);

    const GrassGroundSample hit = sampler.Sample(glm::vec2(0.0f, 0.0f));
    EXPECT_TRUE(hit.IsValid);
    EXPECT_NEAR(hit.Height, 3.0f, 1.0e-4f);
}

TEST(GrassGroundSampler, MeshReadsSlope)
{
    std::vector<GrassMeshInstance> meshes;
    meshes.push_back({ MakeSlopedQuad(-5.0f, 5.0f, -5.0f, 5.0f, 0.0f, 2.0f) });

    MeshGroundSampler sampler(std::move(meshes));
    GrassFieldFootprint footprint;
    footprint.Size = glm::vec2(20.0f, 20.0f);
    sampler.Prepare(footprint);

    const GrassGroundSample hit = sampler.Sample(glm::vec2(0.0f, 0.0f));
    EXPECT_TRUE(hit.IsValid);
    EXPECT_NEAR(hit.Height, 1.0f, 1.0e-3f);
    EXPECT_LT(hit.Normal.z, 0.0f);
}

TEST(GrassBaker, MatchesAcrossGroundSources)
{
    const GrassBakeParams params = MakeBakeParams();

    PlaneGroundSampler plane(5.0f);
    HeightmapGroundSampler heightmap(
        MakeHeightmap(std::vector<float>(16, 5.0f), 4, 4),
        MakeHeightmapDesc());

    std::vector<GrassMeshInstance> meshes;
    meshes.push_back({ MakeQuad(-10.0f, 10.0f, -10.0f, 10.0f, 5.0f) });
    MeshGroundSampler mesh(std::move(meshes));

    const GrassBakedField planeResult = BakeGrassField(kIdentity, params, plane);
    const GrassBakedField heightmapResult = BakeGrassField(kIdentity, params, heightmap);
    const GrassBakedField meshResult = BakeGrassField(kIdentity, params, mesh);

    ASSERT_TRUE(planeResult.Success) << planeResult.Error;
    ASSERT_TRUE(heightmapResult.Success) << heightmapResult.Error;
    ASSERT_TRUE(meshResult.Success) << meshResult.Error;

    ASSERT_EQ(planeResult.Heightfield.Texels.size(), heightmapResult.Heightfield.Texels.size());
    ASSERT_EQ(planeResult.Heightfield.Texels.size(), meshResult.Heightfield.Texels.size());
    ASSERT_EQ(planeResult.DensityRGBA8.size(), heightmapResult.DensityRGBA8.size());
    ASSERT_EQ(planeResult.DensityRGBA8.size(), meshResult.DensityRGBA8.size());
    ASSERT_EQ(planeResult.Chunks.size(), heightmapResult.Chunks.size());
    ASSERT_EQ(planeResult.Chunks.size(), meshResult.Chunks.size());

    for (size_t i = 0; i < planeResult.Heightfield.Texels.size(); ++i)
    {
        EXPECT_NEAR(planeResult.Heightfield.Texels[i].x, 5.0f, 1.0e-4f);
        EXPECT_NEAR(heightmapResult.Heightfield.Texels[i].x, 5.0f, 1.0e-4f);
        EXPECT_NEAR(meshResult.Heightfield.Texels[i].x, 5.0f, 1.0e-4f);

        EXPECT_NEAR(planeResult.Heightfield.Texels[i].y, 0.0f, 1.0e-4f);
        EXPECT_NEAR(planeResult.Heightfield.Texels[i].z, 1.0f, 1.0e-4f);
        EXPECT_NEAR(heightmapResult.Heightfield.Texels[i].z, 1.0f, 1.0e-4f);
        EXPECT_NEAR(meshResult.Heightfield.Texels[i].z, 1.0f, 1.0e-4f);

        EXPECT_EQ(planeResult.DensityRGBA8[i * 4 + 0], heightmapResult.DensityRGBA8[i * 4 + 0]);
        EXPECT_EQ(planeResult.DensityRGBA8[i * 4 + 0], meshResult.DensityRGBA8[i * 4 + 0]);
        EXPECT_EQ(planeResult.DensityRGBA8[i * 4 + 3], heightmapResult.DensityRGBA8[i * 4 + 3]);
        EXPECT_EQ(planeResult.DensityRGBA8[i * 4 + 3], meshResult.DensityRGBA8[i * 4 + 3]);
    }

    for (size_t i = 0; i < planeResult.Chunks.size(); ++i)
    {
        EXPECT_NEAR(planeResult.Chunks[i].CenterAndRadius.x, heightmapResult.Chunks[i].CenterAndRadius.x, 1.0e-4f);
        EXPECT_NEAR(planeResult.Chunks[i].CenterAndRadius.y, meshResult.Chunks[i].CenterAndRadius.y, 1.0e-4f);
        EXPECT_NEAR(planeResult.Chunks[i].BoundsMin.y, heightmapResult.Chunks[i].BoundsMin.y, 1.0e-4f);
        EXPECT_NEAR(planeResult.Chunks[i].BoundsMax.y, meshResult.Chunks[i].BoundsMax.y, 1.0e-4f);
        EXPECT_NEAR(planeResult.Chunks[i].Params.y, heightmapResult.Chunks[i].Params.y, 0.5f);
        EXPECT_NEAR(planeResult.Chunks[i].Params.y, meshResult.Chunks[i].Params.y, 0.5f);
    }
}

TEST(GrassBaker, ComputesNormalsFromSlope)
{
    const GrassBakeParams params = MakeBakeParams();
    SlopeSampler sampler(0.5f);

    const GrassBakedField result = BakeGrassField(kIdentity, params, sampler);
    ASSERT_TRUE(result.Success) << result.Error;

    const glm::vec3 normal = result.Heightfield.SampleNormal(glm::vec2(0.5f, 0.5f));
    const glm::vec3 expected = glm::normalize(glm::vec3(-0.5f, 1.0f, 0.0f));

    EXPECT_NEAR(normal.x, expected.x, 0.05f);
    EXPECT_NEAR(normal.y, expected.y, 0.05f);
    EXPECT_NEAR(normal.z, expected.z, 0.05f);
}

TEST(GrassBaker, SlopeLimitReducesDensity)
{
    GrassBakeParams params = MakeBakeParams();

    PlaneGroundSampler flat(0.0f);
    SlopeSampler steep(10.0f);

    const GrassBakedField flatResult = BakeGrassField(kIdentity, params, flat);
    const GrassBakedField steepResult = BakeGrassField(kIdentity, params, steep);

    ASSERT_TRUE(flatResult.Success) << flatResult.Error;
    ASSERT_TRUE(steepResult.Success) << steepResult.Error;

    const size_t centerIndex =
        (static_cast<size_t>(params.MaxResolution) / 2) * params.MaxResolution +
        params.MaxResolution / 2;

    EXPECT_GT(flatResult.DensityRGBA8[centerIndex * 4 + 0], 0);
    EXPECT_EQ(steepResult.DensityRGBA8[centerIndex * 4 + 0], 0);
}

TEST(GrassBaker, BuildsChunks)
{
    GrassBakeParams params = MakeBakeParams();
    params.ChunkSizeMeters = 8;

    PlaneGroundSampler sampler(0.0f);
    const GrassBakedField result = BakeGrassField(kIdentity, params, sampler);

    ASSERT_TRUE(result.Success) << result.Error;

    // 20 / 8 -> 3 chunks per axis.
    EXPECT_EQ(result.Chunks.size(), 9u);
    EXPECT_GT(result.TotalCandidateBlades, 0u);

    for (const GrassChunk& chunk : result.Chunks)
    {
        EXPECT_GT(chunk.CenterAndRadius.w, 0.0f);
        EXPECT_LE(chunk.BoundsMin.x, chunk.BoundsMax.x);
        EXPECT_LE(chunk.BoundsMin.z, chunk.BoundsMax.z);
        EXPECT_LE(chunk.BoundsMin.y, chunk.BoundsMax.y);
        EXPECT_GE(chunk.BoundsMin.w, 0.0f);
        EXPECT_LE(chunk.BoundsMin.w, 1.0f);
        EXPECT_GE(chunk.Params.y, 0.0f);
        EXPECT_GE(chunk.Params.x, 0.0f);
        EXPECT_LT(chunk.Params.x, 16777216.0f);
        EXPECT_NEAR(chunk.Params.z, params.Lod0Distance, 1.0e-4f);
        EXPECT_NEAR(chunk.Params.w, params.Lod1Distance, 1.0e-4f);
    }
}

TEST(GrassBaker, IsDeterministic)
{
    GrassBakeParams params = MakeBakeParams();
    PlaneGroundSampler sampler(2.5f);

    const GrassBakedField first = BakeGrassField(kIdentity, params, sampler);
    const GrassBakedField second = BakeGrassField(kIdentity, params, sampler);

    ASSERT_TRUE(first.Success) << first.Error;
    ASSERT_TRUE(second.Success) << second.Error;

    ASSERT_EQ(first.Heightfield.Texels.size(), second.Heightfield.Texels.size());
    ASSERT_EQ(first.DensityRGBA8.size(), second.DensityRGBA8.size());
    ASSERT_EQ(first.Chunks.size(), second.Chunks.size());

    EXPECT_EQ(std::memcmp(first.Heightfield.Texels.data(),
                          second.Heightfield.Texels.data(),
                          first.Heightfield.Texels.size() * sizeof(glm::vec4)),
              0);
    EXPECT_EQ(std::memcmp(first.DensityRGBA8.data(),
                          second.DensityRGBA8.data(),
                          first.DensityRGBA8.size()),
              0);
    EXPECT_EQ(std::memcmp(first.Chunks.data(),
                          second.Chunks.data(),
                          first.Chunks.size() * sizeof(GrassChunk)),
              0);
}

TEST(GrassBaker, FailsWithoutValidSamples)
{
    InvalidSampler sampler;
    const GrassBakedField result = BakeGrassField(kIdentity, MakeBakeParams(), sampler);

    EXPECT_FALSE(result.Success);
    EXPECT_FALSE(result.Error.empty());
    EXPECT_TRUE(result.Chunks.empty());
}

TEST(GrassBaker, LeavesHolesWithoutDensity)
{
    GrassBakeParams params = MakeBakeParams();

    std::vector<GrassMeshInstance> meshes;
    meshes.push_back({ MakeQuad(-10.0f, 0.0f, -10.0f, 10.0f, 0.0f) });
    MeshGroundSampler sampler(std::move(meshes));

    const GrassBakedField result = BakeGrassField(kIdentity, params, sampler);
    ASSERT_TRUE(result.Success) << result.Error;

    const uint32_t width = result.Heightfield.Width;
    const uint32_t height = result.Heightfield.Height;

    // Left half has ground.
    const size_t leftIndex = static_cast<size_t>(height / 2) * width + width / 4;
    EXPECT_EQ(result.DensityRGBA8[leftIndex * 4 + 3], 255);
    EXPECT_GT(result.DensityRGBA8[leftIndex * 4 + 0], 0);

    // Right half has no ground.
    const size_t rightIndex = static_cast<size_t>(height / 2) * width + (width * 3) / 4;
    EXPECT_EQ(result.DensityRGBA8[rightIndex * 4 + 3], 0);
    EXPECT_EQ(result.DensityRGBA8[rightIndex * 4 + 0], 0);
}

TEST(GrassGroundSamplerFactory, AutoPrefersHeightmap)
{
    GrassGroundSamplerDesc desc;
    desc.Source = GrassGroundSource::Auto;
    desc.Heightmap = MakeHeightmap({ 0.0f, 1.0f, 2.0f, 3.0f }, 2, 2);
    desc.HeightmapDesc = MakeHeightmapDesc();
    desc.Meshes.push_back({ MakeQuad(-10.0f, 10.0f, -10.0f, 10.0f, 0.0f) });

    std::string error;
    const std::unique_ptr<GrassGroundSampler> sampler =
        CreateGroundSampler(std::move(desc), &error);
    ASSERT_NE(sampler, nullptr) << error;
    EXPECT_EQ(sampler->GetName(), "Heightmap");
}

TEST(GrassGroundSamplerFactory, AutoUsesMeshWithoutHeightmap)
{
    GrassGroundSamplerDesc desc;
    desc.Source = GrassGroundSource::Auto;
    desc.Meshes.push_back({ MakeQuad(-10.0f, 10.0f, -10.0f, 10.0f, 0.0f) });

    std::string error;
    const std::unique_ptr<GrassGroundSampler> sampler =
        CreateGroundSampler(std::move(desc), &error);
    ASSERT_NE(sampler, nullptr) << error;
    EXPECT_EQ(sampler->GetName(), "Mesh");
}

TEST(GrassGroundSamplerFactory, AutoFallsBackToPlane)
{
    GrassGroundSamplerDesc desc;
    desc.Source = GrassGroundSource::Auto;
    desc.PlaneY = 7.0f;

    std::string error;
    const std::unique_ptr<GrassGroundSampler> sampler =
        CreateGroundSampler(std::move(desc), &error);
    ASSERT_NE(sampler, nullptr) << error;
    EXPECT_EQ(sampler->GetName(), "Plane");

    const GrassGroundSample sample = sampler->Sample(glm::vec2(0.0f));
    EXPECT_TRUE(sample.IsValid);
    EXPECT_NEAR(sample.Height, 7.0f, 1.0e-5f);
}

TEST(GrassGroundSamplerFactory, ExplicitMissingHeightmapFails)
{
    GrassGroundSamplerDesc desc;
    desc.Source = GrassGroundSource::Heightmap;

    std::string error;
    const std::unique_ptr<GrassGroundSampler> sampler =
        CreateGroundSampler(std::move(desc), &error);

    EXPECT_EQ(sampler, nullptr);
    EXPECT_FALSE(error.empty());
}

TEST(GrassFieldBakeService, BakesPlaneField)
{
    const Ref<Scene> scene = CreateRef<Scene>();
    Entity entity = scene->CreateEntity("Grass Field");

    GrassFieldComponent& field = entity.AddComponent<GrassFieldComponent>();
    field.GroundSource = GrassGroundSource::Plane;
    field.PlaneUseEntityHeight = false;
    field.PlaneY = 3.0f;
    field.Size = glm::vec2(20.0f, 20.0f);
    field.BakeResolution = 32;
    field.Seed = 7;

    GrassFieldBakeService service;
    service.Update(scene);

    const auto& bakedFields = service.GetBakeData();
    ASSERT_EQ(bakedFields.size(), 1u);

    const auto it = bakedFields.find(entity.GetUUID());
    ASSERT_NE(it, bakedFields.end());
    ASSERT_TRUE(it->second.BakedField.Success) << it->second.BakedField.Error;
    EXPECT_FALSE(it->second.BakedField.Chunks.empty());

    const glm::vec4 center = it->second.BakedField.Heightfield.SampleWorld(glm::vec2(0.0f));
    EXPECT_NEAR(center.x, 3.0f, 1.0e-4f);
    EXPECT_NEAR(center.z, 1.0f, 1.0e-4f);
}

TEST(GrassFieldBakeService, SkipsDisabledFields)
{
    const Ref<Scene> scene = CreateRef<Scene>();
    Entity entity = scene->CreateEntity("Disabled Grass");

    GrassFieldComponent& field = entity.AddComponent<GrassFieldComponent>();
    field.GroundSource = GrassGroundSource::Plane;
    field.Enabled = false;

    GrassFieldBakeService service;
    service.Update(scene);

    EXPECT_TRUE(service.GetBakeData().empty());
}

TEST(GrassFieldBakeService, MarkDirtyRebakes)
{
    const Ref<Scene> scene = CreateRef<Scene>();
    Entity entity = scene->CreateEntity("Grass Field");

    GrassFieldComponent& field = entity.AddComponent<GrassFieldComponent>();
    field.GroundSource = GrassGroundSource::Plane;
    field.PlaneUseEntityHeight = false;
    field.PlaneY = 1.0f;
    field.Size = glm::vec2(10.0f, 10.0f);
    field.BakeResolution = 16;

    GrassFieldBakeService service;
    service.Update(scene);
    const uint64_t firstRevision = service.GetRevision();

    service.MarkDirty(entity.GetUUID());
    service.Update(scene);

    EXPECT_GT(service.GetRevision(), firstRevision);
}

TEST(GrassFieldBakeService, SerializesGrassFieldComponent)
{
    const Ref<Scene> sourceScene = CreateRef<Scene>();
    Entity entity = sourceScene->CreateEntity("Grass Field");

    GrassFieldComponent& field = entity.AddComponent<GrassFieldComponent>();
    field.Size = glm::vec2(12.0f, 34.0f);
    field.Density = 31.0f;
    field.GroundSource = GrassGroundSource::Heightmap;
    field.PlaneUseEntityHeight = false;
    field.PlaneY = 7.5f;
    field.HeightmapWorldSize = glm::vec2(80.0f, 90.0f);
    field.HeightScale = 2.5f;
    field.HeightOffset = 1.25f;
    field.HeightmapFlipY = false;
    field.HeightmapClampToEdge = false;
    field.BakeResolution = 256;
    field.Seed = 42;
    field.Enabled = false;

    const std::string blob = SceneSerializer::SerializeEntitySubtree(sourceScene, entity);

    const Ref<Scene> targetScene = CreateRef<Scene>();
    const Entity restored = SceneSerializer::DeserializeEntitySubtree(targetScene, blob);

    ASSERT_TRUE(restored);
    ASSERT_TRUE(restored.HasComponent<GrassFieldComponent>());

    const GrassFieldComponent& restoredField = restored.GetComponent<GrassFieldComponent>();
    EXPECT_EQ(restoredField.Size, field.Size);
    EXPECT_FLOAT_EQ(restoredField.Density, field.Density);
    EXPECT_EQ(restoredField.GroundSource, GrassGroundSource::Heightmap);
    EXPECT_FALSE(restoredField.PlaneUseEntityHeight);
    EXPECT_FLOAT_EQ(restoredField.PlaneY, field.PlaneY);
    EXPECT_EQ(restoredField.HeightmapWorldSize, field.HeightmapWorldSize);
    EXPECT_FLOAT_EQ(restoredField.HeightScale, field.HeightScale);
    EXPECT_FLOAT_EQ(restoredField.HeightOffset, field.HeightOffset);
    EXPECT_FALSE(restoredField.HeightmapFlipY);
    EXPECT_FALSE(restoredField.HeightmapClampToEdge);
    EXPECT_EQ(restoredField.BakeResolution, field.BakeResolution);
    EXPECT_EQ(restoredField.Seed, field.Seed);
    EXPECT_FALSE(restoredField.Enabled);
}

TEST(GrassFieldBakeService, SerializesGrassInteractorVelocitySettings)
{
    const Ref<Scene> sourceScene = CreateRef<Scene>();
    Entity entity = sourceScene->CreateEntity("Grass Interactor");

    GrassInteractorComponent& interactor = entity.AddComponent<GrassInteractorComponent>();
    interactor.Radius = 1.25f;
    interactor.Height = 2.1f;
    interactor.Strength = 1.75f;
    interactor.AffectWhenStill = false;
    interactor.Velocity = glm::vec3(1.5f, -0.25f, 3.25f);
    interactor.AutoCalculateVelocity = false;
    interactor.UseRigidbodyForVelocityCalculation = true;
    interactor.RigidbodyEntity = Kerberos::UUID(123456);

    const std::string blob = SceneSerializer::SerializeEntitySubtree(sourceScene, entity);

    const Ref<Scene> targetScene = CreateRef<Scene>();
    const Entity restored = SceneSerializer::DeserializeEntitySubtree(targetScene, blob);

    ASSERT_TRUE(restored);
    ASSERT_TRUE(restored.HasComponent<GrassInteractorComponent>());

    const GrassInteractorComponent& restoredInteractor =
        restored.GetComponent<GrassInteractorComponent>();
    EXPECT_FLOAT_EQ(restoredInteractor.Radius, interactor.Radius);
    EXPECT_FLOAT_EQ(restoredInteractor.Height, interactor.Height);
    EXPECT_FLOAT_EQ(restoredInteractor.Strength, interactor.Strength);
    EXPECT_FALSE(restoredInteractor.AffectWhenStill);
    EXPECT_EQ(restoredInteractor.Velocity, interactor.Velocity);
    EXPECT_FALSE(restoredInteractor.AutoCalculateVelocity);
    EXPECT_TRUE(restoredInteractor.UseRigidbodyForVelocityCalculation);
    EXPECT_TRUE(restoredInteractor.RigidbodyEntity == interactor.RigidbodyEntity);
}
