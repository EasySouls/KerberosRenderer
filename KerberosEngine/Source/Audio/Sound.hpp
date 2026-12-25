#pragma once

#include "Core/Core.hpp"
#include "Assets/Asset.hpp"

#include <filesystem>
#include <string>

namespace Kerberos
{
	class Sound : public Asset
	{
	public:
		explicit Sound(std::string name, std::filesystem::path filepath)
			: m_Name(std::move(name)), m_Filepath(std::move(filepath))
		{
		}

		~Sound() override = default;

		Sound(const Sound& other) = default;
		Sound(Sound&& other) noexcept = default;
		Sound& operator=(const Sound& other) = default;
		Sound& operator=(Sound&& other) noexcept = default;

		const std::string& GetName() const { return m_Name; }
		const std::filesystem::path& GetFilepath() const { return m_Filepath; }

		static constexpr AssetType Type = AssetType::Sound;
		AssetType GetType() override
		{
			return Type;
		}

	private:
		std::string m_Name;
		std::filesystem::path m_Filepath;
	};
}
