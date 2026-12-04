#include "ScreenshotWriter.hpp"

#include "stb/stb_image_write.h"

#include <system_error>

namespace Kerberos {

bool WriteScreenshotPng(const std::filesystem::path& path,
                        const uint32_t width,
                        const uint32_t height,
                        const std::vector<uint8_t>& rgba,
                        std::string& error)
{
    error.clear();

    if (path.empty())
    {
        error = "Screenshot path is empty";
        return false;
    }
    if (width == 0 || height == 0)
    {
        error = "Screenshot size is zero";
        return false;
    }
    if (rgba.size() < static_cast<size_t>(width) * height * 4)
    {
        error = "Screenshot pixel buffer is too small";
        return false;
    }

    std::error_code errorCode;
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty())
    {
        std::filesystem::create_directories(parent, errorCode);
        if (errorCode)
        {
            error = "Could not create screenshot directory: " + errorCode.message();
            return false;
        }
    }

    std::filesystem::path temporaryPath = path;
    temporaryPath += ".tmp";

    const int stride = static_cast<int>(width * 4);
    if (stbi_write_png(temporaryPath.string().c_str(),
                       static_cast<int>(width),
                       static_cast<int>(height),
                       4,
                       rgba.data(),
                       stride) == 0)
    {
        error = "Could not encode PNG: " + path.string();
        std::filesystem::remove(temporaryPath, errorCode);
        return false;
    }

    std::filesystem::remove(path, errorCode);
    errorCode.clear();
    std::filesystem::rename(temporaryPath, path, errorCode);
    if (errorCode)
    {
        error = "Could not finalize screenshot: " + errorCode.message();
        std::filesystem::remove(temporaryPath, errorCode);
        return false;
    }

    return true;
}

std::vector<uint8_t> BgraToRgba(const uint8_t* pixels, const size_t pixelCount)
{
    std::vector<uint8_t> rgba(pixelCount * 4);
    for (size_t index = 0; index < pixelCount; ++index)
    {
        const uint8_t* source = pixels + index * 4;
        uint8_t* destination = rgba.data() + index * 4;
        destination[0] = source[2];
        destination[1] = source[1];
        destination[2] = source[0];
        destination[3] = source[3];
    }
    return rgba;
}

}
