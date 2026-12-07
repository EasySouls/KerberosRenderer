#include "PrefabPipelineImporter.hpp"

#include "Profiling/Profilers.hpp"
#include "Serialization/PrefabSerializer.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace Kerberos
{
	namespace
	{
		std::string NormalizeExtension(std::string extension)
		{
			if (!extension.empty() && extension.front() != '.')
				extension.insert(extension.begin(), '.');

			std::ranges::transform(extension, extension.begin(), [](const unsigned char value)
			{
				return static_cast<char>(std::tolower(value));
			});
			return extension;
		}
	}

	bool PrefabPipelineImporter::SupportsExtension(const std::string_view extension) const
	{
		return NormalizeExtension(std::string(extension)) == ".kbrprefab";
	}

	ImportResult PrefabPipelineImporter::Import(const ImportContext& context)
	{
		KBR_TRACY_FUNCTION();

		std::string error;
		if (!PrefabSerializer::ValidatePrefab(context.SourceAbsolutePath, &error))
		{
			throw std::runtime_error("Failed to import prefab '" +
				context.SourceAbsolutePath.string() + "': " + error);
		}

		ImportResult result;
		result.SourceHandle = context.Meta.SourceHandle.IsValid() ? context.Meta.SourceHandle : AssetHandle();

		std::error_code ec;
		std::filesystem::path relative =
			std::filesystem::relative(context.SourceAbsolutePath, context.AssetRootAbsolutePath, ec);
		if (ec || relative.empty() || relative.is_absolute() || *relative.begin() == "..")
			relative = context.SourceAbsolutePath.filename();

		const std::filesystem::path artifactAbsolute = context.CacheRootAbsolutePath / relative;
		std::filesystem::create_directories(artifactAbsolute.parent_path(), ec);
		if (ec)
			throw std::runtime_error("Failed to create prefab cache directory: " + ec.message());

		if (!std::filesystem::copy_file(context.SourceAbsolutePath, artifactAbsolute,
				std::filesystem::copy_options::overwrite_existing, ec) || ec)
		{
			throw std::runtime_error("Failed to copy prefab '" + context.SourceAbsolutePath.string() +
				"' into the cache: " + ec.message());
		}

		result.SourceLibraryPath = relative;
		return result;
	}

	ImporterType PrefabPipelineImporter::Type() const
	{
		return ImporterType::Prefab;
	}

	uint32_t PrefabPipelineImporter::Version() const
	{
		return 1;
	}

	AssetType PrefabPipelineImporter::SourceAssetType() const
	{
		return AssetType::Prefab;
	}
}
