#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Kerberos {

/// Writes an 8-bit RGBA image to a PNG file.
///
/// The data is written to a temporary file next to the destination and then
/// renamed, so a reader never observes a partially written screenshot. Parent
/// directories are created when needed.
///
/// @param path Destination PNG path.
/// @param width Image width in pixels.
/// @param height Image height in pixels.
/// @param rgba Tightly packed, top-down RGBA8 pixels.
/// @param error Receives a human readable reason on failure.
/// @return True when the image was written.
[[nodiscard]] bool WriteScreenshotPng(const std::filesystem::path& path,
                                      uint32_t width,
                                      uint32_t height,
                                      const std::vector<uint8_t>& rgba,
                                      std::string& error);

/// Swizzles tightly packed BGRA8 pixels into RGBA8.
[[nodiscard]] std::vector<uint8_t> BgraToRgba(const uint8_t* pixels, size_t pixelCount);

}
