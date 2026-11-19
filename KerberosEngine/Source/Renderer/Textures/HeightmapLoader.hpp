#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

namespace Kerberos {

/// CPU-side heightmap data. Row 0 is normalized to the top/north row.
struct HeightmapData
{
    uint32_t Width = 0;
    uint32_t Height = 0;

    std::vector<float> Values;

    float MinValue = 0.0f;
    float MaxValue = 1.0f;

    [[nodiscard]] bool IsValid() const;
};

class HeightmapLoader
{
public:
    /**
     * Reads uncompressed pixel data from a KTX2 heightmap.
     * Supports R8/R16/R32 single-channel formats and their RGBA variants
     * (the red channel is used). Supercompressed/BasisU heightmaps are rejected.
     */
    [[nodiscard]] static HeightmapData LoadHeightmapKtx2(const std::filesystem::path& filepath);
};

}
