#include "kbrpch.hpp"
#include "UITextLayout.hpp"

#include <algorithm>

namespace Kerberos {

namespace {

bool IsWhitespace(const char c)
{
	return c == ' ' || c == '\t' || c == '\r';
}

double AdvanceWithKerning(const Font& font, const char current, const char next)
{
    KBR_TRACY_FUNCTION();

	const Font::GlyphData& glyph = font.GetGlyphData(current);
	if (!glyph.Has)
		return 0.0;

	if (font.GetGlyphData(next).Has)
		return glyph.Advance + font.GetKerning(current, next);

	return glyph.Advance;
}

}

float UITextLayout::GetLineHeight(const Font& font, const float fontSize)
{
	const FontMetrics metrics = font.GetMetrics();
	return static_cast<float>(metrics.LineHeight) * fontSize;
}

float UITextLayout::GetAscender(const Font& font, const float fontSize)
{
	return static_cast<float>(font.GetMetrics().Ascender) * fontSize;
}

float UITextLayout::GetDescenderDepth(const Font& font, const float fontSize)
{
	// Font metrics store the descender as a negative em value, expose it as a
	// positive depth below the baseline.
	return -static_cast<float>(font.GetMetrics().Descender) * fontSize;
}

float UITextLayout::MeasureLineWidth(const Font& font, const std::string& line, const float fontSize)
{
    KBR_TRACY_FUNCTION();
    
	double width = 0.0;
	for (size_t i = 0; i < line.size(); ++i)
	{
		const char current = line[i];
		const char next = (i + 1 < line.size()) ? line[i + 1] : '\0';
		width += AdvanceWithKerning(font, current, next);
	}

	return static_cast<float>(width) * fontSize;
}

void UITextLayout::WrapLines(const Font& font, const std::string& text, const float fontSize,
                             const float maxWidth, UITextScratch& scratch)
{
    KBR_TRACY_FUNCTION();

	std::string& normalized = scratch.Text;
	std::vector<UITextLine>& lines = scratch.Lines;
	normalized.clear();
	normalized.reserve(text.size());
	lines.clear();

	// Runs of whitespace become a single space and each paragraph loses its
	// leading/trailing spaces, so a line range always starts and ends on a word
	// and drawing matches the measured width without re-collapsing.
	bool pendingSpace = false;
	bool hasParagraphText = false;
	for (const char c : text)
	{
		if (c == '\n')
		{
			normalized += '\n';
			pendingSpace = false;
			hasParagraphText = false;
			continue;
		}

		if (IsWhitespace(c))
		{
			pendingSpace = hasParagraphText;
			continue;
		}

		if (pendingSpace)
		{
			normalized += ' ';
			pendingSpace = false;
		}

		normalized += c;
		hasParagraphText = true;
	}

	// Greedy wrap in one pass. The candidate width is composed from the accepted
	// line width and the next word's own width instead of re-measuring the whole
	// line-so-far for every word.
	size_t paragraphBegin = 0;
	for (size_t i = 0; i <= normalized.size(); ++i)
	{
		if (i < normalized.size() && normalized[i] != '\n')
			continue;

		const size_t paragraphEnd = i;
		size_t lineBegin = paragraphBegin;
		size_t lineEnd = paragraphBegin;
		double lineWidth = 0.0;

		size_t wordBegin = paragraphBegin;
		while (wordBegin < paragraphEnd)
		{
			size_t wordEnd = wordBegin;
			while (wordEnd < paragraphEnd && normalized[wordEnd] != ' ')
				++wordEnd;

			double wordWidth = 0.0;
			for (size_t c = wordBegin; c < wordEnd; ++c)
			{
				const char next = (c + 1 < wordEnd) ? normalized[c + 1] : '\0';
				wordWidth += AdvanceWithKerning(font, normalized[c], next);
			}

			double candidateWidth = wordWidth;
			if (lineEnd > lineBegin)
			{
				// Compose the width of `line + ' ' + word` from the accepted line
				// width instead of re-measuring the whole line-so-far. The line's
				// last character acquires a kerning partner, so its bare advance is
				// replaced by the two kerned advances around the space.
				const char lineLast = normalized[lineEnd - 1];
				candidateWidth = lineWidth
				                 - font.GetGlyphData(lineLast).Advance
				                 + AdvanceWithKerning(font, lineLast, ' ')
				                 + AdvanceWithKerning(font, ' ', normalized[wordBegin])
				                 + wordWidth;
			}

			if (maxWidth <= 0.0f || lineEnd == lineBegin ||
			    static_cast<float>(candidateWidth) * fontSize <= maxWidth)
			{
				lineWidth = candidateWidth;
				lineEnd = wordEnd;
			}
			else
			{
				lines.push_back({ .Begin = lineBegin,
				                  .End = lineEnd,
				                  .Width = static_cast<float>(lineWidth) * fontSize });
				lineBegin = wordBegin;
				lineEnd = wordEnd;
				lineWidth = wordWidth;
			}

			wordBegin = wordEnd + 1; // Skip the separator space.
		}

		lines.push_back({ .Begin = lineBegin,
		                  .End = lineEnd,
		                  .Width = static_cast<float>(lineWidth) * fontSize });
		paragraphBegin = paragraphEnd + 1;
	}
}

float UITextLayout::AppendText(UIDrawData& out, const UITextStyle& style, const std::string& text,
                               const UIRect& rect, const UIRect& clipRect, const bool clipEnabled,
                               UITextScratch& scratch)
{
    KBR_TRACY_FUNCTION();
    
	if (!style.Font || text.empty() || style.FontSize <= 0.0f)
		return 0.0f;

	const Font& font = *style.Font;
	const auto* atlas = font.GetAtlasTexture().get();
	if (!atlas || atlas->width == 0 || atlas->height == 0)
		return 0.0f;

	const float atlasWidth = static_cast<float>(atlas->width);
	const float atlasHeight = static_cast<float>(atlas->height);

	const float fontSize = style.FontSize;
	const float lineHeight = GetLineHeight(font, fontSize);
	const float ascender = GetAscender(font, fontSize);
	const float descender = GetDescenderDepth(font, fontSize);

	const float wrapWidth = style.WrapWidth > 0.0f ? style.WrapWidth : rect.Size().x;
	WrapLines(font, text, fontSize, wrapWidth, scratch);
	const std::string& shaped = scratch.Text;
	const std::vector<UITextLine>& lines = scratch.Lines;

	// The wrapped block is vertically centered in the rect, which is what labels,
	// buttons and text fields assume. The first baseline is placed from the block
	// top plus the line's ascent, and the half-leading centers the font's
	// ascent/descent box inside each line box. A block taller than the rect starts
	// at the top instead of spilling above it.
	const float blockHeight = static_cast<float>(lines.size()) * lineHeight;
	const float slack = glm::max(rect.Size().y - blockHeight, 0.0f);
	const float halfLeading = glm::max(0.0f, lineHeight - (ascender + descender)) * 0.5f;
	float baselineY = rect.Min.y + slack * 0.5f + halfLeading + ascender;

	float usedHeight = 0.0f;

	for (const UITextLine& line : lines)
	{
		const float lineWidth = line.Width;

		float penX = rect.Min.x;
		switch (style.Align)
		{
		case UITextAlign::Center: penX = rect.Center().x - lineWidth * 0.5f; break;
		case UITextAlign::Right: penX = rect.Max.x - lineWidth; break;
		default: break;
		}

		for (size_t i = line.Begin; i < line.End; ++i)
		{
			const char current = shaped[i];
			const char next = (i + 1 < line.End) ? shaped[i + 1] : '\0';

			const Font::GlyphData& glyph = font.GetGlyphData(current);
			if (!glyph.Has)
			{
				continue;
			}

			const double advance = AdvanceWithKerning(font, current, next);
			const float advancePx = static_cast<float>(advance) * fontSize;

			const float glyphWidth = static_cast<float>(glyph.PlaneRight - glyph.PlaneLeft) * fontSize;
			const float glyphHeight = static_cast<float>(glyph.PlaneTop - glyph.PlaneBottom) * fontSize;

			if (glyph.IsVisible() && glyphWidth > 0.0f && glyphHeight > 0.0f)
			{
				// msdf-atlas-gen stores bitmap rows y-up: row 0 is the bottom of the
				// atlas, so `ab` (the glyph's bottom bound, a lower atlas row) and
				// `at` (the top bound, a higher row) increase upward. The atlas is
				// uploaded unchanged and V grows with the stored row index, so the
				// quad's top edge samples `at` and its bottom edge `ab`.
				UIQuad quad;
				quad.Rect = {
                    .Min = { penX + static_cast<float>(glyph.PlaneLeft) * fontSize,
                             baselineY - static_cast<float>(glyph.PlaneTop) * fontSize },
                    .Max = { penX + static_cast<float>(glyph.PlaneRight) * fontSize,
                             baselineY - static_cast<float>(glyph.PlaneBottom) * fontSize }
                };
				quad.UVMin = { static_cast<float>(glyph.AtlasLeft) / atlasWidth,
				               static_cast<float>(glyph.AtlasTop) / atlasHeight };
				quad.UVMax = { static_cast<float>(glyph.AtlasRight) / atlasWidth,
				               static_cast<float>(glyph.AtlasBottom) / atlasHeight };
				quad.TextureIndex = style.TextureIndex;
				quad.Mode = UIDrawMode::Text;

				const bool inside = !clipEnabled || quad.Rect.Overlaps(clipRect);
				if (inside)
				{
					if (style.ShadowOffset != glm::vec2(0.0f) && style.ShadowColor.a > 0.0f)
					{
						UIQuad shadow = quad;
						shadow.Rect.Min += style.ShadowOffset;
						shadow.Rect.Max += style.ShadowOffset;
						shadow.ColorTopLeft = style.ShadowColor;
						shadow.ColorTopRight = style.ShadowColor;
						shadow.ColorBottomLeft = style.ShadowColor;
						shadow.ColorBottomRight = style.ShadowColor;
						AppendUIQuad(out, shadow);
					}

					quad.ColorTopLeft = style.Color;
					quad.ColorTopRight = style.Color;
					quad.ColorBottomLeft = style.Color;
					quad.ColorBottomRight = style.Color;
					AppendUIQuad(out, quad);
				}
			}

			penX += advancePx;
		}

		baselineY += lineHeight;
		usedHeight += lineHeight;
	}

	return usedHeight;
}


void AppendUIQuad(UIDrawData& data, const UIQuad& quad)
{
    KBR_TRACY_FUNCTION();
    
    if (!quad.Rect.IsValid())
        return;

    const auto base = static_cast<uint32_t>(data.Vertices.size());
    const glm::vec2 size = quad.Rect.Size();
    const glm::vec4 style{ size.x * 0.5f, size.y * 0.5f, quad.Radius, quad.BorderWidth };
    const auto mode = static_cast<uint32_t>(quad.Mode);

    data.Vertices.push_back({ .Position = quad.Rect.Min,
                              .UV = quad.UVMin,
                              .Color = quad.ColorTopLeft,
                              .LocalUV = { 0.0f, 0.0f },
                              .Style = style,
                              .TextureIndex = quad.TextureIndex,
                              .Mode = mode });
    data.Vertices.push_back({ .Position = { quad.Rect.Max.x, quad.Rect.Min.y },
                              .UV = { quad.UVMax.x, quad.UVMin.y },
                              .Color = quad.ColorTopRight,
                              .LocalUV = { 1.0f, 0.0f },
                              .Style = style,
                              .TextureIndex = quad.TextureIndex,
                              .Mode = mode });
    data.Vertices.push_back({ .Position = quad.Rect.Max,
                              .UV = quad.UVMax,
                              .Color = quad.ColorBottomRight,
                              .LocalUV = { 1.0f, 1.0f },
                              .Style = style,
                              .TextureIndex = quad.TextureIndex,
                              .Mode = mode });
    data.Vertices.push_back({ .Position = { quad.Rect.Min.x, quad.Rect.Max.y },
                              .UV = { quad.UVMin.x, quad.UVMax.y },
                              .Color = quad.ColorBottomLeft,
                              .LocalUV = { 0.0f, 1.0f },
                              .Style = style,
                              .TextureIndex = quad.TextureIndex,
                              .Mode = mode });

    data.Indices.push_back(base + 0);
    data.Indices.push_back(base + 1);
    data.Indices.push_back(base + 2);
    data.Indices.push_back(base + 0);
    data.Indices.push_back(base + 2);
    data.Indices.push_back(base + 3);
}

void AppendUIColorQuad(UIDrawData& data, 
                       const UIRect& rect, 
                       const glm::vec4 color,
                       const float radius,
                       const UIDrawMode mode,
                       const float borderWidth)
{
    KBR_TRACY_FUNCTION();
    
    UIQuad quad;
    quad.Rect = rect;
    quad.ColorTopLeft = color;
    quad.ColorTopRight = color;
    quad.ColorBottomLeft = color;
    quad.ColorBottomRight = color;
    quad.Radius = radius;
    quad.Mode = mode;
    quad.BorderWidth = borderWidth;
    AppendUIQuad(data, quad);
}

}
