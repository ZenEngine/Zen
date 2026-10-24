#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* フォント指定。family 空 = provider の既定ファミリ。weight は CSS 流(400=Regular, 700=Bold)。
	* 登録済みの書体の中から最も近い weight/italic が選ばれる(provider 側の解決規則)。
	* operator== は shaping キャッシュのキー比較に使う(全メンバ)。
	*/
	ZNSTRUCT()
	struct UiFontDesc final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		String family{};

		ZNPROPERTY()
		float size{ 16.0f };

		ZNPROPERTY()
		uint32_t weight{ 400 };

		ZNPROPERTY()
		bool italic{ false };

		[[nodiscard]] bool operator==(const UiFontDesc& other) const noexcept
		{
			return size == other.size && weight == other.weight && italic == other.italic && family == other.family;
		}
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
	* グリフの配置(キャレット/選択/ヒットテストの根拠。論理px)。
	* penX はテキスト原点からのペン位置(インク矩形ではない)、advance は次のペンまでの送り。
	* 空白など見えないグリフも含めて全グリフ分を埋める(見えないものは UiGlyphQuad の rect が空)。
	*/
	struct UiGlyphPlacement final
	{
		float penX{ 0.0f };
		float advance{ 0.0f };
		uint32_t line{ 0 };
	};

	/**
	* 整形済みテキスト(shaping の出力)。UiTextBlock がキャッシュし、paint がそのまま消費する。
	* clusterIndices(グリフ→元UTF-8バイト位置)は将来のキャレット/選択/IMEの布石で、
	* MVPでも必ず埋める(後からの構造変更は全テキスト系を壊すため)。
	*/
	struct UiShapedText final
	{
		TArray<UiTextRun> runs;
		TArray<uint32_t> clusterIndices;	// グリフ i の元 UTF-8 バイト位置(全 run 通し・単調非減少=LTR)
		TArray<UiGlyphPlacement> placements;	// グリフ i の配置(clusterIndices と同数)
		TArray<UiLineBox> lines;
		Vector2f size{};

		void Reset() noexcept
		{
			runs.Reset();
			clusterIndices.Reset();
			placements.Reset();
			lines.Reset();
			size = Vector2f{};
		}

		/** 全 run 通しのグリフ総数。 */
		[[nodiscard]] std::size_t GlyphCount() const noexcept { return clusterIndices.Num(); }

		/** 全 run 通しのインデックスでグリフを引く(run 境界を跨いで線形に数える)。 */
		[[nodiscard]] const UiGlyphQuad& GlyphAt(std::size_t index) const noexcept
		{
			for (const UiTextRun& run : runs)
			{
				if (index < run.glyphs.Num())
				{
					return run.glyphs[index];
				}
				index -= run.glyphs.Num();
			}
			static const UiGlyphQuad empty{};
			return empty;
		}
	};

	/**
	* テキスト計測・整形の境界。UiCore はフォント実装(ImGuiのatlas / 将来のFreeType+HarfBuzz)を
	* 知らず、この interface 越しにのみテキストを扱う。実装差し替えでレイアウトは不変。
	*/
	class ZNUICORE_API IUiFontProvider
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
