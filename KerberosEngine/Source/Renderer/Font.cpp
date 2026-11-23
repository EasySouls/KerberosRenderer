#include "Font.hpp"
#include "Core/Core.hpp"

#include "Core/Timer.hpp"

#undef INFINITE
#include "Profiling/Profilers.hpp"

#ifdef _MSC_VER
	#pragma warning(push)
	#pragma warning(disable : 4505)
#endif

#include <msdfgen.h>
#include "ext/import-font.h"
#include <msdf-atlas-gen/msdf-atlas-gen.h>
#include <msdf-atlas-gen/msdf-atlas-gen/FontGeometry.h>
#include <msdf-atlas-gen/msdf-atlas-gen/GlyphGeometry.h>
#include "msdf-atlas-gen/AtlasGenerator.h"

#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <algorithm>
#include <thread>

import Kerberos;

namespace Kerberos
{
	struct MSDFData
	{
		std::vector<msdf_atlas::GlyphGeometry> Glyphs;
		msdf_atlas::FontGeometry FontGeometry;
	};

	template<typename T, typename S, int N, msdf_atlas::GeneratorFunction<S, N> GenFunc>
	static Ref<Texture2D> GenerateAtlas(const std::vector<msdf_atlas::GlyphGeometry>& glyphs, int width, int height)
	{
		KBR_TRACY_FUNCTION();

#ifdef _MSC_VER
	#pragma warning(push)
	#pragma warning(disable : 4458)
#endif
		msdf_atlas::ImmediateAtlasGenerator<S, N, GenFunc, msdf_atlas::BitmapAtlasStorage<T, N>> generator(width, height);
#ifdef _MSC_VER
	#pragma warning(pop)
#endif

		msdf_atlas::GeneratorAttributes genAttributes;
		genAttributes.config.overlapSupport = true;
		genAttributes.scanlinePass = true;
		generator.setAttributes(genAttributes);
		generator.setThreadCount(std::max(1u, std::thread::hardware_concurrency() - 1));

		generator.generate(glyphs.data(), static_cast<int>(glyphs.size()));

		const msdfgen::BitmapConstRef<T, N> bitmap = generator.atlasStorage();

		TextureSpecification spec;
		spec.Width = bitmap.width;
		spec.Height = bitmap.height;
		spec.Format = ImageFormat::RGBA8;
		spec.GenerateMips = false;

		// Uploaded as generated. msdf-atlas-gen stores bitmap rows y-up (row 0 is
		// the bottom of the atlas), so V grows upward and UITextLayout maps the
		// quad's top edge to the glyph's upper atlas row. Flipping the rows here or
		// swapping the V bounds there mirrors every glyph inside its own cell.
		Buffer textureBuffer;
		const uint64_t bufferSize = static_cast<uint64_t>(bitmap.width) * bitmap.height * sizeof(T) * N;
		textureBuffer.Allocate(bufferSize);
		std::memcpy(textureBuffer.Data, bitmap.pixels, bufferSize);

		const Ref<Texture2D> atlasTexture = Texture2D::FromBuffer(spec, textureBuffer);

		return atlasTexture;
	}

	Font::Font(std::string name, const std::filesystem::path& filepath, const double emSize)
		: m_Name(std::move(name)), m_Filepath(filepath), m_EmSize(emSize), m_MSDFData(new MSDFData{})
	{
		KBR_TRACY_FUNCTION();

		Timer timer("Font::Font", [&](const TimerData& data) {
			Log::CoreInfo("Timer: Loading font {0} from {1} took {2}ms", m_Name, filepath.string(), data.DurationMs);
		});

		if (!std::filesystem::exists(filepath))
		{
			KBRAssert(false, "Font file does not exist: {0}", filepath.string());
			return;
		}

		msdfgen::FreetypeHandle* ft = msdfgen::initializeFreetype();
		if (!ft)
		{
			KBRAssert(false, "Could not initialize FreeType library!");
			return;
		}

		const std::string filepathStr = filepath.string();
		msdfgen::FontHandle* font = msdfgen::loadFont(ft, filepathStr.c_str());
		if (!font)
		{
			KBRAssert(false, "Could not load font: {0}", filepath.string());
			msdfgen::deinitializeFreetype(ft);
			return;
		}

		struct CharsetRange
		{
			uint32_t Start;
			uint32_t End;
		};

		static constexpr uint32_t ranges[] = { 0x0020, 0x00FF, 0 }; // Basic Latin

		static constexpr CharsetRange charsetRanges[] = {
			{.Start = 0x0020, .End = 0x007E }, // Basic Latin
			{.Start = 0x00A0, .End = 0x00FF }, // Latin-1 Supplement
		};

		msdf_atlas::Charset charset;
		for (const auto& [Start, End] : charsetRanges)
		{
			for (uint32_t c = Start; c <= End; ++c)
			{
				charset.add(c);
			}
		}

		constexpr double fontScale = 1.0f;

		m_MSDFData->FontGeometry = msdf_atlas::FontGeometry(&m_MSDFData->Glyphs);
		int glyphsLoaded = m_MSDFData->FontGeometry.loadCharset(font, fontScale, charset);
		Log::CoreDebug("{} glyphs loaded from font {}", glyphsLoaded, m_Name);

		msdf_atlas::TightAtlasPacker atlasPacker;
		atlasPacker.setPixelRange(2.0);
		atlasPacker.setMiterLimit(1.0);
		atlasPacker.setSpacing(1);
		atlasPacker.setDimensionsConstraint(msdf_atlas::DimensionsConstraint::POWER_OF_TWO_RECTANGLE);
		atlasPacker.setOriginPixelAlignment(true);
		double atlasEmSize = m_EmSize;
		atlasPacker.setScale(atlasEmSize);

		int remaining = atlasPacker.pack(m_MSDFData->Glyphs.data(), static_cast<int>(m_MSDFData->Glyphs.size()));
		KBRAssert(remaining == 0, "Could not pack all glyphs into the atlas! {} glyphs remaining", remaining);

		int width, height;
		atlasPacker.getDimensions(width, height);
		atlasEmSize = atlasPacker.getScale();

		BuildGlyphTable();

		constexpr uint64_t lcgMultiplier = 6364136223846793005ull;
		constexpr uint64_t lcgIncrement = 1442695040888963407ull;

		constexpr bool expensiveEdgeColoring = true;
		constexpr uint64_t coloringSeed = 0x12345678abcdef00ull;
		if (expensiveEdgeColoring)
		{
			const int threadCount = static_cast<int>(std::max(1u, std::thread::hardware_concurrency() - 1));
			msdf_atlas::Workload([&glyphs = m_MSDFData->Glyphs](const int i, int) -> bool {
				const uint64_t glyphSeed = (lcgMultiplier * (coloringSeed ^ i) + lcgIncrement) * !!coloringSeed;
				glyphs[i].edgeColoring(&msdfgen::edgeColoringInkTrap, 3.0, glyphSeed);
				return true;
			},
								 static_cast<int>(m_MSDFData->Glyphs.size())
			).finish(threadCount);
		}
		else
		{
			uint64_t glyphSeed = coloringSeed;
			for (msdf_atlas::GlyphGeometry& glyph : m_MSDFData->Glyphs)
			{
				glyph.edgeColoring(&msdfgen::edgeColoringInkTrap, 3.0, glyphSeed);
				glyphSeed = glyphSeed * lcgMultiplier + lcgIncrement;
			}
		}

		m_AtlasTexture = GenerateAtlas<uint8_t, float, 4, msdf_atlas::mtsdfGenerator>(m_MSDFData->Glyphs, width, height);

		msdfgen::destroyFont(font);
		msdfgen::deinitializeFreetype(ft);
	}

	Font::~Font()
	{
		delete m_MSDFData;
	}

	void Font::BuildGlyphTable()
	{
		for (GlyphData& data : m_Glyphs)
			data = GlyphData{};
		m_Kerning.clear();

		std::unordered_map<int, unsigned> codepointsByIndex;
		codepointsByIndex.reserve(m_MSDFData->Glyphs.size());

		for (const msdf_atlas::GlyphGeometry& glyph : m_MSDFData->FontGeometry.getGlyphs())
		{
			const unsigned codepoint = glyph.getCodepoint();
			codepointsByIndex.emplace(glyph.getIndex(), codepoint);

			if (codepoint == 0 || codepoint >= GlyphCount)
				continue;

			GlyphData& data = m_Glyphs[codepoint];
			data.Has = true;
			data.Advance = glyph.getAdvance();
			glyph.getQuadPlaneBounds(data.PlaneLeft, data.PlaneBottom, data.PlaneRight, data.PlaneTop);
			glyph.getQuadAtlasBounds(data.AtlasLeft, data.AtlasBottom, data.AtlasRight, data.AtlasTop);
		}

		// msdf-atlas-gen keys kerning by font glyph index.
		// Translate the pairs to the byte characters the layout works with.
		for (const auto& [pair, adjustment] : m_MSDFData->FontGeometry.getKerning())
		{
			const auto left = codepointsByIndex.find(pair.first);
			const auto right = codepointsByIndex.find(pair.second);
			if (left == codepointsByIndex.end() || right == codepointsByIndex.end())
				continue;
			if (left->second == 0 || right->second == 0 ||
			    left->second >= GlyphCount || right->second >= GlyphCount)
				continue;

			const uint32_t key = (static_cast<uint32_t>(left->second) << 8) | static_cast<uint32_t>(right->second);
			m_Kerning.emplace(key, static_cast<float>(adjustment));
		}
	}

	const Font::GlyphData& Font::GetGlyphData(const char c) const
	{
		return m_Glyphs[static_cast<unsigned char>(c)];
	}

	double Font::GetKerning(const char left, const char right) const
	{
		const uint32_t key = (static_cast<uint32_t>(static_cast<unsigned char>(left)) << 8) |
		                     static_cast<uint32_t>(static_cast<unsigned char>(right));
		if (const auto it = m_Kerning.find(key); it != m_Kerning.end())
			return static_cast<double>(it->second);
		return 0.0;
	}

	FontMetrics Font::GetMetrics() const
	{
		const auto& msdfMetrics = m_MSDFData->FontGeometry.getMetrics();

		FontMetrics metrics;
		metrics.Ascender = static_cast<float>(msdfMetrics.ascenderY);
		metrics.Descender = static_cast<float>(msdfMetrics.descenderY);
		metrics.LineHeight = static_cast<float>(msdfMetrics.lineHeight);
		return metrics;
	}

	bool Font::HasCharacter(const char c) const
	{
		return GetGlyphData(c).Has;
	}

	void Font::GetQuadAtlasBounds(const char character, double& al, double& ab, double& ar, double& at) const
	{
		const GlyphData& data = GetGlyphData(character);
		KBRAssert(data.Has, "Font does not contain character: {0}", character);

		al = data.AtlasLeft;
		ab = data.AtlasBottom;
		ar = data.AtlasRight;
		at = data.AtlasTop;
	}

	void Font::GetQuadPlaneBounds(const char character, double& pl, double& pb, double& pr, double& pt) const
	{
		const GlyphData& data = GetGlyphData(character);
		KBRAssert(data.Has, "Font does not contain character: {0}", character);

		pl = data.PlaneLeft;
		pb = data.PlaneBottom;
		pr = data.PlaneRight;
		pt = data.PlaneTop;
	}

	double Font::GetAdvance(const char character) const
	{
		const GlyphData& data = GetGlyphData(character);
		KBRAssert(data.Has, "Font does not contain character: {0}", character);

		return data.Advance;
	}

	void Font::GetNextAdvance(double& advance, const char character, const char nextCharacter) const
	{
		const GlyphData& data = GetGlyphData(character);
		const GlyphData& next = GetGlyphData(nextCharacter);
		if (!data.Has || !next.Has)
			return;

		advance = data.Advance + GetKerning(character, nextCharacter);
	}
}