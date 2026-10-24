#include "ImGuiFontProvider.h"

#include <ZnCore/AssertionMacros.h>

#include <imgui.h>
// ImTextCharFromUtf8(UTF-8デコード)は internal API。shaping はコードポイント単位で歩く必要がある。
#include <imgui_internal.h>

#include <cmath>

namespace zen
{
	namespace
	{
		[[nodiscard]] ImFontBaked* GetBakedFont(const float size)
		{
			ZEN_ASSERT(ImGui::GetCurrentContext() != nullptr);
			ImGuiIO& io{ ImGui::GetIO() };
			ImFont* const font{ io.FontDefault != nullptr ? io.FontDefault : io.Fonts->Fonts[0] };
			return font->GetFontBaked(size);
		}

		/**
		* UTF-8 を1コードポイントずつ歩き、グリフごとに callback(byteOffset, glyph, penX, lineTop) を呼ぶ。
		* 折返し(文字単位)と改行を処理し、全体サイズを返す。callback は計測時は何もしない。
		*/
		template<typename PerGlyph>
		Vector2f WalkGlyphs(
			const StringView text, ImFontBaked& baked, const float lineHeight, const float wrapWidth,
			float* outLastLineTop, const PerGlyph& perGlyph)
		{
			const char* const begin{ reinterpret_cast<const char*>(text.GetData()) };
			const char* const end{ begin + text.Len() };
			const char* cursor{ begin };

			const bool bounded{ std::isfinite(wrapWidth) };
			float penX{ 0.0f };
			float lineTop{ 0.0f };
			float maxWidth{ 0.0f };

			while (cursor < end)
			{
				unsigned int codepoint{ 0 };
				const int bytes{ ImTextCharFromUtf8(&codepoint, cursor, end) };
				const uint32_t byteOffset{ static_cast<uint32_t>(cursor - begin) };
				cursor += bytes > 0 ? bytes : 1;

				if (codepoint == '\n')
				{
					maxWidth = maxWidth > penX ? maxWidth : penX;
					penX = 0.0f;
					lineTop += lineHeight;
					continue;
				}

				const ImFontGlyph* const glyph{ baked.FindGlyph(static_cast<ImWchar>(codepoint)) };
				if (glyph == nullptr)
				{
					continue;
				}
				// 文字単位の折返し(行頭では折り返さない=無限ループ回避)。
				if (bounded && penX > 0.0f && penX + glyph->AdvanceX > wrapWidth)
				{
					maxWidth = maxWidth > penX ? maxWidth : penX;
					penX = 0.0f;
					lineTop += lineHeight;
				}

				perGlyph(byteOffset, *glyph, penX, lineTop);
				penX += glyph->AdvanceX;
			}

			maxWidth = maxWidth > penX ? maxWidth : penX;
			if (outLastLineTop != nullptr)
			{
				*outLastLineTop = lineTop;
			}
			return Vector2f{ maxWidth, lineTop + lineHeight };
		}
	}

	void ImGuiFontProvider::SetContentScale(const float scale)
	{
		const float clamped{ scale > 0.1f ? scale : 1.0f };
		if (_contentScale == clamped)
		{
			return;
		}
		_contentScale = clamped;
		// 物理ラスタライズサイズが変わる=過去の整形結果(メトリクス/UV)は全て無効。
		++_version;
	}

	void ImGuiFontProvider::Shape(
		const StringView text, const ui::UiFontDesc& font, const float wrapWidth, ui::UiShapedText& out)
	{
		out.Reset();
		// グリフは物理解像度(論理サイズ×scale)でラスタライズし、返す座標は論理単位へ戻す
		// (レイアウトは論理px・描画時に×scale されるので、テクスチャと画面が 1:1 でボケない)。
		const float scale{ _contentScale };
		const float inverseScale{ 1.0f / scale };
		ImFontBaked* const baked{ GetBakedFont(font.size * scale) };
		if (baked == nullptr)
		{
			return;
		}

		ui::UiTextRun& run{ out.runs.Emplace() };
		run.atlasTexture = kFontAtlasTexture;

		const float lineHeight{ font.size * scale };	// 物理
		float currentLineTop{ 0.0f };
		uint32_t lineFirstGlyph{ 0 };
		uint32_t lineIndex{ 0 };
		const auto closeLine{ [&](const float physicalTop)
		{
			out.lines.Add(ui::UiLineBox{
				physicalTop * inverseScale, lineHeight * inverseScale, baked->Ascent * inverseScale,
				lineFirstGlyph, static_cast<uint32_t>(run.glyphs.Num()) - lineFirstGlyph });
			lineFirstGlyph = static_cast<uint32_t>(run.glyphs.Num());
		} };

		const float physicalWrapWidth{ std::isfinite(wrapWidth) ? wrapWidth * scale : wrapWidth };
		float lastLineTop{ 0.0f };
		const Vector2f physicalSize{ WalkGlyphs(text, *baked, lineHeight, physicalWrapWidth, &lastLineTop,
			[&](const uint32_t byteOffset, const ImFontGlyph& glyph, const float penX, const float lineTop)
			{
				// 行が進んだら前の行を閉じる。
				if (lineTop != currentLineTop)
				{
					closeLine(currentLineTop);
					currentLineTop = lineTop;
					++lineIndex;
				}
				// 見えないグリフ(空白)も配置情報のために積む(rect 空=描画側でカリングされる)。
				run.glyphs.Add(glyph.Visible != 0
					? ui::UiGlyphQuad{
						ui::UiRect{
							(penX + glyph.X0) * inverseScale, (lineTop + glyph.Y0) * inverseScale,
							(glyph.X1 - glyph.X0) * inverseScale, (glyph.Y1 - glyph.Y0) * inverseScale },
						ui::UiRect{ glyph.U0, glyph.V0, glyph.U1 - glyph.U0, glyph.V1 - glyph.V0 } }
					: ui::UiGlyphQuad{});
				out.clusterIndices.Add(byteOffset);
				out.placements.Add(ui::UiGlyphPlacement{ penX * inverseScale, glyph.AdvanceX * inverseScale, lineIndex });
			}) };
		closeLine(lastLineTop);
		out.size = physicalSize * inverseScale;
	}

	uint32_t ImGuiFontProvider::GetGlyphCacheVersion()
	{
		// 成長/再パックは ImTextureData の差し替え(または寸法変更)として現れる。
		const ImTextureData* texData{ nullptr };
		int width{ 0 };
		int height{ 0 };
		if (ImGui::GetCurrentContext() != nullptr)
		{
			texData = ImGui::GetIO().Fonts->TexData;
			if (texData != nullptr)
			{
				width = texData->Width;
				height = texData->Height;
			}
		}
		if (texData != _lastTexData || width != _lastTexWidth || height != _lastTexHeight)
		{
			_lastTexData = texData;
			_lastTexWidth = width;
			_lastTexHeight = height;
			++_version;
		}
		return _version;
	}

	Vector2f ImGuiFontProvider::MeasureText(const StringView text, const ui::UiFontDesc& font, const float wrapWidth)
	{
		const float scale{ _contentScale };
		ImFontBaked* const baked{ GetBakedFont(font.size * scale) };
		if (baked == nullptr)
		{
			return Vector2f{};
		}
		const float physicalWrapWidth{ std::isfinite(wrapWidth) ? wrapWidth * scale : wrapWidth };
		return WalkGlyphs(text, *baked, font.size * scale, physicalWrapWidth, nullptr,
			[](uint32_t, const ImFontGlyph&, float, float) {}) * (1.0f / scale);
	}
}
