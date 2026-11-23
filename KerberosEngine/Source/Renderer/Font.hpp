#pragma once 

#include "Core/Core.hpp"
#include "Textures/Texture2D.hpp"

#include <array>
#include <filesystem>
#include <string>
#include <unordered_map>

namespace Kerberos
{
	struct MSDFData;

	struct FontMetrics
	{
		float Ascender = 0.0f;
		float Descender = 0.0f;
		float LineHeight = 0.0f;
	};

	class Font
	{
	public:
		/// Precomputed per-character metrics, filled once after the atlas is
		/// packed. Layout reads these instead of querying the glyph maps.
		struct GlyphData
		{
			bool Has = false;
			double Advance = 0.0;
			/// Quad plane bounds in em units, y-up around the baseline.
			double PlaneLeft = 0.0;
			double PlaneBottom = 0.0;
			double PlaneRight = 0.0;
			double PlaneTop = 0.0;
			/// Atlas cell bounds as row/column indices (rows are stored y-up).
			double AtlasLeft = 0.0;
			double AtlasBottom = 0.0;
			double AtlasRight = 0.0;
			double AtlasTop = 0.0;

			bool IsVisible() const { return PlaneRight > PlaneLeft && PlaneTop > PlaneBottom; }
		};

		explicit Font(std::string name, const std::filesystem::path& filepath, double emSize = 40.0);
		~Font();

		Font(const Font& other) = delete;
		Font(Font&& other) noexcept = default;
		Font& operator=(const Font& other) = delete;
		Font& operator=(Font&& other) noexcept = default;

		Ref<Texture2D> GetAtlasTexture() const { return m_AtlasTexture; }
		FontMetrics GetMetrics() const;
		const std::string& GetName() const { return m_Name; }
		const std::filesystem::path& GetFilepath() const { return m_Filepath; }
		/// Atlas em size this font was rasterized at. Used to pick a crisp size bucket.
		double GetEmSize() const { return m_EmSize; }

		/// Metrics for `c`. 
		/// Characters outside the rasterized charset return `Has == false`.
		const GlyphData& GetGlyphData(char c) const;
		
		/// Kerning adjustment for the pair, 0 when the pair is not kerned.
		double GetKerning(char left, char right) const;

		bool HasCharacter(char c) const;
		void GetQuadAtlasBounds(char character, double& al, double& ab, double& ar, double& at) const;
		void GetQuadPlaneBounds(char character, double& pl, double& pb, double& pr, double& pt) const;
		double GetAdvance(char character) const;
		void GetNextAdvance(double& advance, char character, char nextCharacter) const;
		
		void BuildGlyphTable();

	private:
		static constexpr size_t GlyphCount = 256;
	
		std::string m_Name;
		std::filesystem::path m_Filepath;
		double m_EmSize = 40.0;

		MSDFData* m_MSDFData = nullptr;
		Ref<Texture2D> m_AtlasTexture;

		std::array<GlyphData, GlyphCount> m_Glyphs{};
		/// Packed (left << 8 | right) character pair -> kerning adjustment in em units.
		std::unordered_map<uint32_t, float> m_Kerning;
	};
}
