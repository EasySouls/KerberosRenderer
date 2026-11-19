#include "HeightmapLoader.hpp"

#include "Renderer/Textures/KTX2Loader.hpp"

#include <ktx.h>
#include <vulkan/vulkan_core.h>

#include <algorithm>
#include <limits>
#include <memory>
#include <utility>

import Kerberos;

namespace Kerberos {

namespace {

struct KtxTextureDeleter
{
    void operator()(ktxTexture2* texture) const
    {
        if (texture)
            ktxTexture2_Destroy(texture);
    }
};

using KtxTexturePtr = std::unique_ptr<ktxTexture2, KtxTextureDeleter>;

float HalfToFloat(const uint16_t value)
{
    const uint32_t sign = static_cast<uint32_t>(value & 0x8000u) << 16;
    uint32_t exponent = static_cast<uint32_t>(value & 0x7C00u) >> 10;
    uint32_t mantissa = static_cast<uint32_t>(value & 0x03FFu);

    uint32_t bits = 0;
    if (exponent == 0)
    {
        if (mantissa == 0)
        {
            bits = sign;
        }
        else
        {
            exponent = 127 - 15 + 1;
            while ((mantissa & 0x0400u) == 0)
            {
                mantissa <<= 1;
                --exponent;
            }
            mantissa &= 0x03FFu;
            bits = sign | (exponent << 23) | (mantissa << 13);
        }
    }
    else if (exponent == 31)
    {
        bits = sign | 0x7F800000u | (mantissa << 13);
    }
    else
    {
        bits = sign | ((exponent + (127 - 15)) << 23) | (mantissa << 13);
    }

    float result = 0.0f;
    std::memcpy(&result, &bits, sizeof(float));
    return result;
}

struct ChannelFormat
{
    uint32_t BytesPerChannel = 0;
    uint32_t Channels = 1;
    bool IsHalf = false;
    bool IsUnorm = false;
};

bool ResolveChannelFormat(const uint32_t vkFormat, ChannelFormat& out)
{
    switch (vkFormat)
    {
    case VK_FORMAT_R8_UNORM:
        out = { 1, 1, false, true };
        return true;
    case VK_FORMAT_R16_UNORM:
        out = { 2, 1, false, true };
        return true;
    case VK_FORMAT_R16_SFLOAT:
        out = { 2, 1, true, false };
        return true;
    case VK_FORMAT_R32_SFLOAT:
        out = { 4, 1, false, false };
        return true;
    case VK_FORMAT_R8G8B8A8_UNORM:
        out = { 1, 4, false, true };
        return true;
    case VK_FORMAT_R16G16B16A16_UNORM:
        out = { 2, 4, false, true };
        return true;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        out = { 2, 4, true, false };
        return true;
    case VK_FORMAT_R32G32B32A32_SFLOAT:
        out = { 4, 4, false, false };
        return true;
    default:
        return false;
    }
}

float ReadChannel(const uint8_t* pixel, const ChannelFormat& format)
{
    switch (format.BytesPerChannel)
    {
    case 1:
        return format.IsUnorm
            ? static_cast<float>(*pixel) / 255.0f
            : static_cast<float>(*pixel);
    case 2:
    {
        uint16_t value = 0;
        std::memcpy(&value, pixel, sizeof(value));
        if (format.IsHalf)
            return HalfToFloat(value);
        if (format.IsUnorm)
            return static_cast<float>(value) / 65535.0f;
        return static_cast<float>(value);
    }
    case 4:
    {
        float value = 0.0f;
        std::memcpy(&value, pixel, sizeof(value));
        return value;
    }
    default:
        return 0.0f;
    }
}

}

bool HeightmapData::IsValid() const
{
    return Width > 0 && Height > 0 &&
           Values.size() == static_cast<size_t>(Width) * static_cast<size_t>(Height);
}

HeightmapData HeightmapLoader::LoadHeightmapKtx2(const std::filesystem::path& filepath)
{
    HeightmapData result;

    ktxTexture2* rawTexture = nullptr;
    if (!KTX2Loader::Load(filepath, &rawTexture) || !rawTexture)
    {
        Log::CoreError("Heightmap: failed to load KTX2 '{}'", filepath.string());
        return result;
    }

    const KtxTexturePtr texture(rawTexture);

    if (texture->numDimensions != 2 || texture->isArray || texture->isCubemap ||
        (texture->numLayers != 0 && texture->numLayers != 1))
    {
        Log::CoreError("Heightmap: '{}' must be a single-layer 2D texture", filepath.string());
        return result;
    }

    if (texture->supercompressionScheme != KTX_SS_NONE)
    {
        Log::CoreError("Heightmap: '{}' is supercompressed, import it as uncompressed "
                       "R16/R32 data",
                       filepath.string());
        return result;
    }

    if (texture->baseWidth == 0 || texture->baseHeight == 0)
    {
        Log::CoreError("Heightmap: '{}' has zero dimensions", filepath.string());
        return result;
    }

    ChannelFormat format;
    if (!ResolveChannelFormat(texture->vkFormat, format))
    {
        Log::CoreError("Heightmap: '{}' uses unsupported VkFormat {}, use uncompressed "
                       "R8/R16/R32",
                       filepath.string(),
                       texture->vkFormat);
        return result;
    }

    if (format.Channels != 1)
    {
        Log::CoreWarn("Heightmap: '{}' has {} channels, using the red channel",
                      filepath.string(),
                      format.Channels);
    }

    ktx_size_t imageOffset = 0;
    if (ktxTexture2_GetImageOffset(texture.get(), 0, 0, 0, &imageOffset) != KTX_SUCCESS)
    {
        Log::CoreError("Heightmap: failed to get the base image offset for '{}'",
                       filepath.string());
        return result;
    }

    const ktx_size_t imageSize = ktxTexture2_GetImageSize(texture.get(), 0);
    const uint32_t width = texture->baseWidth;
    const uint32_t height = texture->baseHeight;
    const uint32_t bytesPerPixel = format.BytesPerChannel * format.Channels;

    if (bytesPerPixel == 0 ||
        imageSize < static_cast<ktx_size_t>(width) * height * bytesPerPixel)
    {
        Log::CoreError("Heightmap: '{}' image data is too small", filepath.string());
        return result;
    }

    const size_t rowPitch = static_cast<size_t>(imageSize) / height;
    if (rowPitch < static_cast<size_t>(width) * bytesPerPixel)
    {
        Log::CoreError("Heightmap: '{}' row pitch {} is smaller than expected {}",
                       filepath.string(),
                       rowPitch,
                       static_cast<size_t>(width) * bytesPerPixel);
        return result;
    }

    result.Width = width;
    result.Height = height;
    result.Values.resize(static_cast<size_t>(width) * height);

    const uint8_t* base = texture->pData + imageOffset;
    float minValue = std::numeric_limits<float>::max();
    float maxValue = std::numeric_limits<float>::lowest();

    for (uint32_t y = 0; y < height; ++y)
    {
        const uint8_t* row = base + static_cast<size_t>(y) * rowPitch;
        for (uint32_t x = 0; x < width; ++x)
        {
            const float value = ReadChannel(row + static_cast<size_t>(x) * bytesPerPixel, format);
            result.Values[static_cast<size_t>(y) * width + x] = value;
            minValue = std::min(minValue, value);
            maxValue = std::max(maxValue, value);
        }
    }

    // Normalize row 0 to the top (north) row
    if (texture->orientation.y == KTX_ORIENT_Y_UP)
    {
        for (uint32_t y = 0; y < height / 2; ++y)
        {
            const uint32_t opposite = height - 1 - y;
            for (uint32_t x = 0; x < width; ++x)
            {
                std::swap(result.Values[static_cast<size_t>(y) * width + x],
                          result.Values[static_cast<size_t>(opposite) * width + x]);
            }
        }
    }

    if (format.IsUnorm)
    {
        result.MinValue = 0.0f;
        result.MaxValue = 1.0f;
    }
    else
    {
        result.MinValue = minValue;
        result.MaxValue = maxValue;
    }

    return result;
}

}
