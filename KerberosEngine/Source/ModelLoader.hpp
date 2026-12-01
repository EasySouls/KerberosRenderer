#pragma once

#include "Renderer/Mesh.hpp"

#include <filesystem>

namespace Kerberos
{
	enum GLTFLoadingFlags : uint8_t
	{
		None = 0,
		FlipY = 1 << 0,
		GenerateNormals = 1 << 1,
		GenerateTangents = 1 << 2,
	};

	class ModelLoader
	{
	public:
		[[nodiscard]] static Ref<Mesh> LoadModel(const std::filesystem::path& path, GLTFLoadingFlags flags = GLTFLoadingFlags::None);
	};
}