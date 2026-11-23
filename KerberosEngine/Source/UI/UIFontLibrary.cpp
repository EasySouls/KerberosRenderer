#include "kbrpch.hpp"
#include "UIFontLibrary.hpp"

#include "Core/EnginePaths.hpp"
#include "Project/Project.hpp"
#include "Renderer/TextureManager.hpp"

#include <algorithm>
#include <array>
#include <ranges>
#include <system_error>

import Kerberos;

namespace Kerberos {

namespace {

constexpr std::array<double, 7> FontEmBuckets = { 16.0, 20.0, 24.0, 32.0, 40.0, 48.0, 64.0 };

/// How often the cached font picker list rescans its directories. 
// The inspector draws the picker every frame, so it must not walk the filesystem
/// per frame
constexpr std::chrono::milliseconds FontFileRefreshInterval{ 500 };

std::string NormalizePathString(std::filesystem::path path)
{
    KBR_TRACY_FUNCTION();
    
	path.make_preferred();
	return path.generic_string();
}

bool IsFontFile(const std::filesystem::path& path)
{
	const std::string extension = path.extension().string();
	return extension == ".ttf" || extension == ".otf";
}

void CollectFontFiles(const std::filesystem::path& directory,
                      const std::filesystem::path& authoredRoot,
                      std::vector<std::string>& out)
{
    KBR_TRACY_FUNCTION();
    
	std::error_code error;
	if (!std::filesystem::exists(directory, error))
		return;

	for (const auto& entry : std::filesystem::recursive_directory_iterator(
	         directory, std::filesystem::directory_options::skip_permission_denied, error))
	{
		if (error)
			break;
		if (!entry.is_regular_file(error) || !IsFontFile(entry.path()))
			continue;

		std::error_code relativeError;
		const auto relative = std::filesystem::relative(entry.path(), authoredRoot, relativeError);
		if (relativeError)
			continue;

		out.push_back(NormalizePathString(relative));
	}
}

}

UIFontLibrary& UIFontLibrary::Get()
{
	static UIFontLibrary instance;
	return instance;
}

void UIFontLibrary::Initialize(TextureManager* textureManager)
{
	m_TextureManager = textureManager;
}

void UIFontLibrary::Shutdown()
{
	m_Families.clear();
	m_Fonts.clear();
	m_TextureIndices.clear();
	m_HasProject = false;
	m_ProjectDirectory.clear();
	m_FontFiles.clear();
	m_FontRoots.clear();
	m_FontRootStamps.clear();
	m_FontFilesScanned = false;
	m_NextFontFileCheck = {};
	m_TextureManager = nullptr;
}

std::string UIFontLibrary::DefaultFontPath()
{
	return "Fonts/Inter/Inter_18pt-Regular.ttf";
}

std::filesystem::path UIFontLibrary::ResolveFontPath(const std::string& authoredPath)
{
    KBR_TRACY_FUNCTION();
    
	if (authoredPath.empty())
		return ResolveFontPath(DefaultFontPath());

	std::filesystem::path path(authoredPath);
	std::error_code error;

	if (path.is_absolute())
		return std::filesystem::exists(path, error) ? path : std::filesystem::path{};

	if (const Ref<Project> project = Project::GetActive())
	{
		const std::filesystem::path projectPath = Project::GetAssetDirectory() / path;
		if (std::filesystem::exists(projectPath, error))
			return projectPath;
	}

	const std::filesystem::path enginePath = EnginePaths::Assets() / path;
	if (std::filesystem::exists(enginePath, error))
		return enginePath;

	return {};
}

std::string UIFontLibrary::MakeAuthoredPath(const std::filesystem::path& absolutePath)
{
    KBR_TRACY_FUNCTION();
    
	std::error_code error;

	if (const Ref<Project> project = Project::GetActive())
	{
		const auto relative = std::filesystem::relative(absolutePath, Project::GetAssetDirectory(), error);
		if (!error && !relative.empty() && relative.generic_string().rfind("..", 0) != 0)
			return NormalizePathString(relative);
	}

	const auto engineRelative = std::filesystem::relative(absolutePath, EnginePaths::Assets(), error);
	if (!error && !engineRelative.empty() && engineRelative.generic_string().rfind("..", 0) != 0)
		return NormalizePathString(engineRelative);

	return NormalizePathString(absolutePath);
}

void UIFontLibrary::EnsureProjectKey()
{
	const Ref<Project> project = Project::GetActive();
	const bool hasProject = project != nullptr;

	if (hasProject == m_HasProject &&
	    (!hasProject || Project::GetProjectDirectory() == m_ProjectDirectory))
	{
		return;
	}

	// Authored font paths resolve against the project asset directory and the
	// discovered file list is built from it, so both caches are stale. The fonts
	// themselves stay: they are keyed by resolved absolute path and their atlas
	// textures own bindless slots that TextureManager never releases.
	m_HasProject = hasProject;
	m_ProjectDirectory = hasProject ? Project::GetProjectDirectory() : std::filesystem::path{};

	for (Family& family : m_Families | std::views::values)
	{
		family.ResolvedPath.clear();
		family.ResolutionAttempted = false;
	}

	m_FontFilesScanned = false;
	m_NextFontFileCheck = {};
}

void UIFontLibrary::ScanFontFiles()
{
	KBR_TRACY_FUNCTION();

	std::vector<std::string> files;
	std::vector<std::filesystem::path> roots;

	if (const Ref<Project> project = Project::GetActive())
	{
		const auto projectAssetDirectory = Project::GetAssetDirectory();
		const auto projectFontsDirectory = projectAssetDirectory / "Fonts";

		roots.push_back(projectFontsDirectory);
		CollectFontFiles(projectFontsDirectory, projectAssetDirectory, files);

		// Projects without a Fonts directory fall back to their whole asset tree.
		if (files.empty())
		{
			roots.push_back(projectAssetDirectory);
			CollectFontFiles(projectAssetDirectory, projectAssetDirectory, files);
		}
	}

	const auto engineAssets = EnginePaths::Assets();
	const auto engineFontsDirectory = engineAssets / "Fonts";
	roots.push_back(engineFontsDirectory);
	CollectFontFiles(engineFontsDirectory, engineAssets, files);

	std::ranges::sort(files);
	files.erase(std::ranges::unique(files).begin(), files.end());

	m_FontFiles = std::move(files);

	m_FontRoots = std::move(roots);
	m_FontRootStamps.clear();
	m_FontRootStamps.reserve(m_FontRoots.size());
	for (const auto& root : m_FontRoots)
	{
		std::error_code error;
		const auto stamp = std::filesystem::last_write_time(root, error);
		// A missing directory keeps the default stamp so that creating it later
		// is detected as a change.
		m_FontRootStamps.push_back(error ? std::filesystem::file_time_type{} : stamp);
	}

	m_FontFilesScanned = true;
	m_NextFontFileCheck = std::chrono::steady_clock::now() + FontFileRefreshInterval;
}

bool UIFontLibrary::FontRootsChanged()
{
	const auto now = std::chrono::steady_clock::now();
	if (now < m_NextFontFileCheck)
		return false;

	m_NextFontFileCheck = now + FontFileRefreshInterval;

	for (size_t i = 0; i < m_FontRoots.size(); ++i)
	{
		std::error_code error;
		const auto stamp = std::filesystem::last_write_time(m_FontRoots[i], error);
		if (error || stamp != m_FontRootStamps[i])
			return true;
	}

	return false;
}

const std::vector<std::string>& UIFontLibrary::GetFontFiles()
{
	EnsureProjectKey();

	if (!m_FontFilesScanned || FontRootsChanged())
		ScanFontFiles();

	return m_FontFiles;
}

void UIFontLibrary::InvalidateFontFiles()
{
	m_FontFilesScanned = false;
	m_NextFontFileCheck = {};
}

size_t UIFontLibrary::SelectEmBucket(const float fontSize)
{
    KBR_TRACY_FUNCTION();

	static_assert(FontEmBuckets.size() == BucketCount,
	              "FontEmBuckets and UIFontLibrary::BucketCount must stay in sync");

	const double requested = std::clamp<double>(fontSize, 8.0, 96.0);
	for (size_t i = 0; i < FontEmBuckets.size(); ++i)
	{
		if (FontEmBuckets[i] >= requested)
			return i;
	}
	return FontEmBuckets.size() - 1;
}

Ref<Font> UIFontLibrary::Get(const std::string& authoredPath, const float fontSize)
{
    KBR_TRACY_FUNCTION();
    
	EnsureProjectKey();

	// One hash for the whole family. The em-size bucket then indexes its array,
	// so no `path#size` key is built per call.
	Family& family = m_Families[authoredPath];

	if (!family.ResolutionAttempted)
	{
		family.ResolutionAttempted = true;
		family.ResolvedPath = ResolveFontPath(authoredPath);

		if (family.ResolvedPath.empty())
		{
			Log::CoreWarn("UI font '{}' could not be resolved; falling back to the default UI font.",
			              authoredPath.empty() ? "<empty>" : authoredPath);
			family.ResolvedPath = ResolveFontPath(DefaultFontPath());
			if (family.ResolvedPath.empty())
			{
				KBRAssert(false, "Default UI font could not be resolved: {}", DefaultFontPath());
				return nullptr;
			}
		}
	}

	if (family.ResolvedPath.empty())
		return nullptr;

	const size_t bucket = SelectEmBucket(fontSize);
	Entry& entry = m_Fonts[family.ResolvedPath][bucket];
	if (entry.Font)
		return entry.Font;

	entry.Font = CreateRef<Font>(family.ResolvedPath.stem().string(), family.ResolvedPath,
	                             FontEmBuckets[bucket]);

	if (m_TextureManager && entry.Font->GetAtlasTexture())
	{
		entry.TextureIndex = m_TextureManager->RegisterTexture(entry.Font->GetAtlasTexture());
		m_TextureIndices[entry.Font.get()] = entry.TextureIndex;
	}

	return entry.Font;
}

uint32_t UIFontLibrary::GetTextureIndex(const Ref<Font>& font)
{
    KBR_TRACY_FUNCTION();
    
	if (!font)
		return 0;

	if (const auto it = m_TextureIndices.find(font.get()); it != m_TextureIndices.end())
		return it->second;

	if (m_TextureManager && font->GetAtlasTexture())
	{
		const uint32_t index = m_TextureManager->RegisterTexture(font->GetAtlasTexture());
		m_TextureIndices[font.get()] = index;
		return index;
	}

	return 0;
}

}
