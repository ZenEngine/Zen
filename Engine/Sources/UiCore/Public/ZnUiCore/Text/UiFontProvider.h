#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Geometry/UiGeometry.h>

#include <cstdint>

namespace zen::ui
{
	/** フォント指定。MVPは既定フォント1書体+サイズのみ(family/weight は後続)。 */
	ZNSTRUCT()
	struct UiFontDesc final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		float size{ 16.0f };

		[[nodiscard]] constexpr bool operator==(const UiFontDesc& other) const noexcept = default;
	};

	/** 1グリフの配置(rect: 行原点からの相対・論理px)とアトラスUV。 */
	struct UiGlyphQuad final
	{
		UiRect rect{};
		UiRect uv{};
	};

	/**
	* 同一アトラステクスチャ・同一方向のグリフ連続列。
	* atlasTexture は UiCore には不透明な id(描画統合層がテクスチャへ解決する)。
	* MVP実装は LTR 単一 run だが、BiDi/合字/フォールバックフォントは run 分割で表現できる形にしておく。
	*/
	struct UiTextRun final
	{
		uint32_t atlasTexture{ 0 };
		uint8_t bidiLevel{ 0 };	// 偶数=LTR / 奇数=RTL(MVPは常に0)
		TArray<UiGlyphQuad> glyphs;
	};

	/** 折返し1行ぶんの範囲(グリフは全run通しのインデックスで参照)。 */
	struct UiLineBox final
	{
		float top{ 0.0f };
		float height{ 0.0f };
		float baseline{ 0.0f };	// top からの相対
		uint32_t firstGlyph{ 0 };
		uint32_t glyphCount{ 0 };
	};

	/**
	* 整形済みテキスト(shaping の出力)。UiTextBlock がキャッシュし、paint がそのまま消費する。
	* clusterIndices(グリフ→元UTF-8バイト位置)は将来のキャレット/選択/IMEの布石で、
	* MVPでも必ず埋める(後からの構造変更は全テキスト系を壊すため)。
	*/
	struct UiShapedText final
	{
		TArray<UiTextRun> runs;
		TArray<uint32_t> clusterIndices;
		TArray<UiLineBox> lines;
		Vector2f size{};

		void Reset() noexcept
		{
			runs.Reset();
			clusterIndices.Reset();
			lines.Reset();
			size = Vector2f{};
		}
	};

	/**
	* テキスト計測・整形の境界。UiCore はフォント実装(ImGuiのatlas / 将来のFreeType+HarfBuzz)を
	* 知らず、この interface 越しにのみテキストを扱う。実装差し替えでレイアウトは不変。
	*/
	class IUiFontProvider
	{
	public:
		virtual ~IUiFontProvider() = default;

		/** 整形する。out は容量再利用のため呼び側が保持する(戻り値にしない)。 */
		virtual void Shape(StringView text, const UiFontDesc& font, float wrapWidth, UiShapedText& out) = 0;

		/** 計測のみ(shaping結果が不要なレイアウトパス用)。 */
		[[nodiscard]] virtual Vector2f MeasureText(StringView text, const UiFontDesc& font, float wrapWidth) = 0;

		/**
		* グリフキャッシュ世代。過去の Shape 結果(アトラスUV)が無効になったら増える
		* (動的アトラスの成長/再パック等)。UiTextBlock は世代不一致で再整形する。
		*/
		[[nodiscard]] virtual uint32_t GetGlyphCacheVersion() { return 0; }

		/**
		* コンテンツスケール(DPI等の論理px→物理pxの倍率)。実装はグリフを論理サイズ×scale の
		* 物理解像度でラスタライズし、**返すメトリクス/座標は論理単位のまま**にする
		* (レイアウトは常に論理px。拡大時もテキストがボケない)。変更は世代を進めること。
		*/
		virtual void SetContentScale(float /*scale*/) {}
	};
}
