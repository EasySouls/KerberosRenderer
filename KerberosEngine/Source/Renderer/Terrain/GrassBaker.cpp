#include "GrassBaker.hpp"
#include "Profiling/TracyInstrumentation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace Kerberos {

namespace {

constexpr float kMinFieldSize = 1.0e-3f;
constexpr uint32_t kMaxChunksPerAxis = 4096;

uint32_t HashU32(uint32_t value)
{
    value ^= value >> 16;
    value *= 0x7FEB352Du;
    value ^= value >> 15;
    value *= 0x846CA68Bu;
    value ^= value >> 16;
    return value;
}

float HashTo01(const int32_t x, const int32_t z, const uint32_t seed)
{
    const uint32_t h = HashU32(static_cast<uint32_t>(x) ^
                               (static_cast<uint32_t>(z) * 0x9E3779B9u) ^
                               seed);
    return static_cast<float>(h & 0x00FFFFFFu) / 16777216.0f;
}

float SmoothStep(const float edge0, const float edge1, const float value)
{
    if (edge1 <= edge0)
        return value >= edge1 ? 1.0f : 0.0f;

    const float t = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float ValueNoise(const glm::vec2 position, const uint32_t seed)
{
    const glm::ivec2 cell(
        static_cast<int>(std::floor(position.x)),
        static_cast<int>(std::floor(position.y)));
    const glm::vec2 fraction = position - glm::vec2(cell);
    const glm::vec2 smooth = fraction * fraction * (3.0f - 2.0f * fraction);

    const float a = HashTo01(cell.x, cell.y, seed);
    const float b = HashTo01(cell.x + 1, cell.y, seed);
    const float c = HashTo01(cell.x, cell.y + 1, seed);
    const float d = HashTo01(cell.x + 1, cell.y + 1, seed);

    return glm::mix(glm::mix(a, b, smooth.x), glm::mix(c, d, smooth.x), smooth.y);
}

float Fbm(const glm::vec2 position, const uint32_t seed, const uint32_t octaves)
{
    const uint32_t count = std::clamp(octaves, 1u, 8u);
    float sum = 0.0f;
    float amplitude = 0.5f;
    float frequency = 1.0f;
    float normalization = 0.0f;

    for (uint32_t i = 0; i < count; ++i)
    {
        sum += amplitude * ValueNoise(position * frequency, seed + i * 1013u);
        normalization += amplitude;
        frequency *= 2.0f;
        amplitude *= 0.5f;
    }

    return normalization > 0.0f ? sum / normalization : 0.0f;
}

uint8_t ToUnorm8(const float value)
{
    return static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
}

uint32_t ComputeResolution(const float extent,
                           const float maxExtent,
                           const GrassBakeParams& params)
{
    const uint32_t minResolution = std::max(params.MinResolution, 1u);

    if (maxExtent <= kMinFieldSize || extent <= kMinFieldSize)
        return minResolution;

    const float normalized = extent / maxExtent;
    const auto resolved = static_cast<uint32_t>(
        std::lround(static_cast<float>(params.MaxResolution) * normalized));

    const uint32_t maxLimit = std::max(params.MaxResolutionLimit, minResolution);
    return std::clamp(resolved, minResolution, maxLimit);
}

struct BakeGrid
{
    uint32_t Width = 0;
    uint32_t Height = 0;
    std::vector<float> Heights;
    std::vector<uint8_t> Valid;
    std::vector<glm::vec3> Normals;
};

void SampleHeights(const GrassFieldFootprint& footprint,
                   const GrassGroundSampler& sampler,
                   const GrassBakeParams& params,
                   BakeGrid& grid)
{
    KBR_TRACY_FUNCTION();
    
    grid.Heights.assign(static_cast<size_t>(grid.Width) * grid.Height, 0.0f);
    grid.Valid.assign(static_cast<size_t>(grid.Width) * grid.Height, 0);

    const glm::vec2 invResolution(
        1.0f / static_cast<float>(grid.Width),
        1.0f / static_cast<float>(grid.Height));

    const uint32_t sampleCount = params.Supersample ? 4u : 1u;

    for (uint32_t z = 0; z < grid.Height; ++z)
    {
        for (uint32_t x = 0; x < grid.Width; ++x)
        {
            float heightSum = 0.0f;
            uint32_t validCount = 0;

            for (uint32_t sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
            {
                constexpr glm::vec2 subOffsets[4] = {
                    { 0.25f, 0.25f },
                    { 0.75f, 0.25f },
                    { 0.25f, 0.75f },
                    { 0.75f, 0.75f }
                };
                const glm::vec2 sub = params.Supersample
                                          ? subOffsets[sampleIndex]
                                          : glm::vec2(0.5f);

                const glm::vec2 uv =
                    (glm::vec2(static_cast<float>(x), static_cast<float>(z)) + sub) * invResolution;

                const glm::vec2 worldXZ = footprint.LocalUVToWorldXZ(uv);
                const GrassGroundSample sample = sampler.Sample(worldXZ);

                if (sample.IsValid)
                {
                    heightSum += sample.Height;
                    ++validCount;
                }
            }

            const size_t index = static_cast<size_t>(z) * grid.Width + x;
            if (validCount > 0)
            {
                grid.Heights[index] = heightSum / static_cast<float>(validCount);
                grid.Valid[index] = 1;
            }
        }
    }
}

void ComputeNormals(const GrassFieldFootprint& footprint, BakeGrid& grid)
{
    KBR_TRACY_FUNCTION();
    
    grid.Normals.assign(grid.Heights.size(), glm::vec3(0.0f, 1.0f, 0.0f));

    const float texelWorldX = footprint.Size.x / static_cast<float>(std::max(grid.Width, 1u));
    const float texelWorldZ = footprint.Size.y / static_cast<float>(std::max(grid.Height, 1u));

    const auto isInside = [&](const int x, const int z)
    {
        return x >= 0 && z >= 0 &&
               x < static_cast<int>(grid.Width) &&
               z < static_cast<int>(grid.Height);
    };

    const auto isValid = [&](const int x, const int z)
    {
        return isInside(x, z) &&
               grid.Valid[static_cast<size_t>(z) * grid.Width + x] != 0;
    };

    const auto heightAt = [&](const int x, const int z)
    {
        return grid.Heights[static_cast<size_t>(z) * grid.Width + x];
    };

    for (uint32_t z = 0; z < grid.Height; ++z)
    {
        for (uint32_t x = 0; x < grid.Width; ++x)
        {
            const size_t index = static_cast<size_t>(z) * grid.Width + x;
            if (!grid.Valid[index])
                continue;

            const int ix = static_cast<int>(x);
            const int iz = static_cast<int>(z);
            const float center = grid.Heights[index];

            const float left = isValid(ix - 1, iz) ? heightAt(ix - 1, iz) : center;
            const float right = isValid(ix + 1, iz) ? heightAt(ix + 1, iz) : center;
            const float up = isValid(ix, iz - 1) ? heightAt(ix, iz - 1) : center;
            const float down = isValid(ix, iz + 1) ? heightAt(ix, iz + 1) : center;

            const float dx = (right - left) / (2.0f * std::max(texelWorldX, 1.0e-6f));
            const float dz = (down - up) / (2.0f * std::max(texelWorldZ, 1.0e-6f));

            const glm::vec3 localNormal = glm::normalize(glm::vec3(-dx, 1.0f, -dz));

            glm::vec3 worldNormal(
                footprint.AxisX.x * localNormal.x + footprint.AxisZ.x * localNormal.z,
                localNormal.y,
                footprint.AxisX.y * localNormal.x + footprint.AxisZ.y * localNormal.z);

            const float lengthSq = glm::dot(worldNormal, worldNormal);
            grid.Normals[index] =
                lengthSq > 1.0e-12f ? worldNormal / std::sqrt(lengthSq)
                                    : glm::vec3(0.0f, 1.0f, 0.0f);
        }
    }
}

void ComputeDensity(const GrassBakeParams& params,
                    const BakeGrid& grid,
                    std::vector<uint8_t>& densityRGBA8)
{
    KBR_TRACY_FUNCTION();
    
    densityRGBA8.assign(grid.Heights.size() * 4, 0);

    const float slopeCos = std::cos(glm::radians(params.SlopeLimitDegrees));
    const float slopeEnd = std::min(1.0f, slopeCos + 0.05f);
    const float edgeFraction = std::max(params.EdgeFalloffFraction, 1.0e-4f);

    for (uint32_t z = 0; z < grid.Height; ++z)
    {
        for (uint32_t x = 0; x < grid.Width; ++x)
        {
            const size_t index = static_cast<size_t>(z) * grid.Width + x;
            const glm::vec2 uv(
                (static_cast<float>(x) + 0.5f) / static_cast<float>(grid.Width),
                (static_cast<float>(z) + 0.5f) / static_cast<float>(grid.Height));

            const float edgeDistance =
                std::min(std::min(uv.x, 1.0f - uv.x),
                         std::min(uv.y, 1.0f - uv.y));
            const float edge = SmoothStep(0.0f, edgeFraction, edgeDistance);
            const float slope = SmoothStep(slopeCos, slopeEnd, grid.Normals[index].y);

            const float noise = Fbm(
                uv * params.Size * params.DensityNoiseScale,
                params.Seed,
                params.DensityNoiseOctaves);
            const float noiseMask = 0.5f + 0.5f * noise;

            float density = edge * slope * noiseMask;
            if (!grid.Valid[index])
                density = 0.0f;

            densityRGBA8[index * 4 + 0] = ToUnorm8(density);
            densityRGBA8[index * 4 + 1] = ToUnorm8(HashTo01(static_cast<int32_t>(x), static_cast<int32_t>(z), params.Seed));
            densityRGBA8[index * 4 + 2] = 0;
            densityRGBA8[index * 4 + 3] = grid.Valid[index] ? 255 : 0;
        }
    }
}

void BuildChunks(const GrassFieldFootprint& footprint,
                 const GrassBakeParams& params,
                 const BakeGrid& grid,
                 const std::vector<uint8_t>& densityRGBA8,
                 std::vector<GrassChunk>& chunks,
                 uint32_t& totalCandidateBlades)
{
    KBR_TRACY_FUNCTION();
    
    const uint32_t chunkSize = std::max(params.ChunkSizeMeters, 1u);
    const float fieldX = std::max(params.Size.x, kMinFieldSize);
    const float fieldZ = std::max(params.Size.y, kMinFieldSize);

    const uint32_t chunksX = std::clamp(
        static_cast<uint32_t>(std::ceil(fieldX / static_cast<float>(chunkSize))),
        1u, kMaxChunksPerAxis);
    const uint32_t chunksZ = std::clamp(
        static_cast<uint32_t>(std::ceil(fieldZ / static_cast<float>(chunkSize))),
        1u, kMaxChunksPerAxis);

    chunks.clear();
    chunks.reserve(static_cast<size_t>(chunksX) * chunksZ);
    totalCandidateBlades = 0;

    for (uint32_t chunkZ = 0; chunkZ < chunksZ; ++chunkZ)
    {
        for (uint32_t chunkX = 0; chunkX < chunksX; ++chunkX)
        {
            const float u0 = static_cast<float>(chunkX * chunkSize) / fieldX;
            const float v0 = static_cast<float>(chunkZ * chunkSize) / fieldZ;
            const float u1 = std::min(1.0f, static_cast<float>((chunkX + 1) * chunkSize) / fieldX);
            const float v1 = std::min(1.0f, static_cast<float>((chunkZ + 1) * chunkSize) / fieldZ);

            if (u1 <= u0 || v1 <= v0)
                continue;

            const int x0 = std::clamp(
                static_cast<int>(std::floor(u0 * static_cast<float>(grid.Width))), 0, static_cast<int>(grid.Width) - 1);
            const int x1 = std::clamp(
                static_cast<int>(std::ceil(u1 * static_cast<float>(grid.Width))) - 1, x0, static_cast<int>(grid.Width) - 1);
            const int z0 = std::clamp(
                static_cast<int>(std::floor(v0 * static_cast<float>(grid.Height))), 0, static_cast<int>(grid.Height) - 1);
            const int z1 = std::clamp(
                static_cast<int>(std::ceil(v1 * static_cast<float>(grid.Height))) - 1, z0, static_cast<int>(grid.Height) - 1);

            float minHeight = std::numeric_limits<float>::max();
            float maxHeight = std::numeric_limits<float>::lowest();
            double densitySum = 0.0;
            uint32_t validCount = 0;

            for (int z = z0; z <= z1; ++z)
            {
                for (int x = x0; x <= x1; ++x)
                {
                    const size_t index = static_cast<size_t>(z) * grid.Width + x;
                    if (!grid.Valid[index])
                        continue;

                    minHeight = std::min(minHeight, grid.Heights[index]);
                    maxHeight = std::max(maxHeight, grid.Heights[index]);
                    densitySum += static_cast<double>(densityRGBA8[index * 4 + 0]) / 255.0;
                    ++validCount;
                }
            }

            if (validCount == 0)
                continue;

            const float averageDensity =
                static_cast<float>(densitySum / static_cast<double>(validCount));

            const glm::vec2 p00 = footprint.LocalUVToWorldXZ(glm::vec2(u0, v0));
            const glm::vec2 p10 = footprint.LocalUVToWorldXZ(glm::vec2(u1, v0));
            const glm::vec2 p01 = footprint.LocalUVToWorldXZ(glm::vec2(u0, v1));
            const glm::vec2 p11 = footprint.LocalUVToWorldXZ(glm::vec2(u1, v1));

            const glm::vec2 minXZ = glm::min(glm::min(p00, p10), glm::min(p01, p11));
            const glm::vec2 maxXZ = glm::max(glm::max(p00, p10), glm::max(p01, p11));

            const glm::vec3 boundsMin(minXZ.x, minHeight, minXZ.y);
            const glm::vec3 boundsMax(maxXZ.x, maxHeight, maxXZ.y);
            const glm::vec3 center = (boundsMin + boundsMax) * 0.5f;
            const float radius = glm::length(boundsMax - boundsMin) * 0.5f;

            const float area = glm::length(p10 - p00) * glm::length(p01 - p00);
            const float candidateBlades =
                std::round(averageDensity * params.Density * area);

            GrassChunk chunk;
            chunk.CenterAndRadius = glm::vec4(center, radius);
            chunk.BoundsMin = glm::vec4(boundsMin, averageDensity);
            chunk.BoundsMax = glm::vec4(boundsMax, 0.0f);
            chunk.Params = glm::vec4(
                static_cast<float>(HashU32(params.Seed ^
                                           (chunkX * 73856093u) ^
                                           (chunkZ * 19349663u)) & 0x00FFFFFFu),
                candidateBlades,
                params.Lod0Distance,
                params.Lod1Distance);

            chunks.push_back(chunk);
            totalCandidateBlades += static_cast<uint32_t>(
                std::max(0.0f, candidateBlades));
        }
    }
}

}

GrassBakedField BakeGrassField(const glm::mat4& worldTransform,
                               const GrassBakeParams& params,
                               GrassGroundSampler& sampler)
{
    KBR_TRACY_FUNCTION();
    
    const auto start = std::chrono::steady_clock::now();

    GrassBakedField result;

    if (params.Size.x <= kMinFieldSize || params.Size.y <= kMinFieldSize)
    {
        result.Error = "Grass bake failed: field size must be positive.";
        return result;
    }

    const GrassFieldFootprint footprint =
        GrassFieldFootprint::MakeFootprint(worldTransform, params.Size);

    if (footprint.Size.x <= kMinFieldSize || footprint.Size.y <= kMinFieldSize)
    {
        result.Error = "Grass bake failed: world footprint is degenerate.";
        return result;
    }

    sampler.Prepare(footprint);

    BakeGrid grid;
    const float maxExtent = std::max(params.Size.x, params.Size.y);
    grid.Width = ComputeResolution(params.Size.x, maxExtent, params);
    grid.Height = ComputeResolution(params.Size.y, maxExtent, params);

    if (grid.Width == 0 || grid.Height == 0)
    {
        result.Error = "Grass bake failed: invalid bake resolution.";
        return result;
    }

    SampleHeights(footprint, sampler, params, grid);

    const uint32_t validCount = static_cast<uint32_t>(std::ranges::count_if(grid.Valid,
                              [](const uint8_t value) { return value != 0; }));

    if (validCount == 0)
    {
        result.Error = "Grass bake failed: no valid ground samples.";
        return result;
    }

    ComputeNormals(footprint, grid);

    result.Heightfield.Width = grid.Width;
    result.Heightfield.Height = grid.Height;
    result.Heightfield.Footprint = footprint;
    result.Heightfield.Texels.resize(grid.Heights.size());

    float minHeight = std::numeric_limits<float>::max();
    float maxHeight = std::numeric_limits<float>::lowest();

    for (size_t i = 0; i < grid.Heights.size(); ++i)
    {
        if (!grid.Valid[i])
        {
            result.Heightfield.Texels[i] = glm::vec4(0.0f, 0.0f, 1.0f, 0.0f);
            continue;
        }

        minHeight = std::min(minHeight, grid.Heights[i]);
        maxHeight = std::max(maxHeight, grid.Heights[i]);
        result.Heightfield.Texels[i] = glm::vec4(
            grid.Heights[i],
            grid.Normals[i].x,
            grid.Normals[i].y,
            grid.Normals[i].z);
    }

    result.Heightfield.MinHeight = minHeight;
    result.Heightfield.MaxHeight = maxHeight;

    ComputeDensity(params, grid, result.DensityRGBA8);
    BuildChunks(footprint,
                params,
                grid,
                result.DensityRGBA8,
                result.Chunks,
                result.TotalCandidateBlades);

    if (result.Chunks.empty())
    {
        result.Error = "Grass bake failed: no chunks were produced.";
        return result;
    }

    const auto end = std::chrono::steady_clock::now();
    result.BakeMilliseconds =
        std::chrono::duration<double, std::milli>(end - start).count();
    result.Success = true;
    return result;
}

}
