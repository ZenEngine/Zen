#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnUiCore/Geometry/UiGeometry.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	/** 頂点(20バイト)。描画統合層の vertex pulling と一致させること。 */
	struct UiVertex final
	{
		Vector2f position;	// 論理px(スクリーン座標)
		Vector2f uv;
		uint32_t color;		// RGBA8(RtoLSBパック)
	};

	/** テクスチャ id は UiCore には不透明(0 = なし=単色。解決は描画統合層の規約)。 */
	inline constexpr uint32_t kUiTextureNone{ 0 };

	/** 1回の DrawIndexed に対応する範囲(クリップ・テクスチャが同じ連続プリミティブ)。 */
	struct UiDrawCommand final
	{
		UiRect clipRect{};
		uint32_t texture{ kUiTextureNone };
		uint32_t indexOffset{ 0 };
		uint32_t indexCount{ 0 };
	};

	/**
	* UI描画の記録先(純データ。RHI を知らない)。
	*
	* - 記録は UiRoot の paint が dirty フレームでのみ全再記録する。バッファは容量を保持するので
	*   再記録もヒープアロケゼロ、無変化フレームは前回の内容をそのまま描画側が再利用する。
	* - クリップ/テクスチャが直前と同じプリミティブは1つの UiDrawCommand に併合される。
	*/
	class ZNUICORE_API UiDrawList final
	{
	public:
		UiDrawList() = default;

		UiDrawList(const UiDrawList&) = delete;
		UiDrawList& operator=(const UiDrawList&) = delete;

		/** 記録をやり直す(容量は保持)。fullRect は初期クリップ(通常はビューポート)。 */
		void Reset(const UiRect& fullRect);

		//--- クリップ

		/** 現在のクリップと交差した矩形をスタックに積む。 */
		void PushClipRect(const UiRect& rect);
		void PopClipRect();
		[[nodiscard]] const UiRect& CurrentClipRect() const noexcept { return _currentClip; }

		//--- プリミティブ

		void AddRect(const UiRect& rect, uint32_t color);
		void AddRoundedRect(const UiRect& rect, float radius, uint32_t color);
		/** 枠線(内側に thickness)。 */
		void AddBorder(const UiRect& rect, float thickness, uint32_t color);
		void AddImage(const UiRect& rect, uint32_t texture, const UiRect& uvRect, uint32_t tint);
		/** 整形済みグリフ列(rect はテキスト原点相対)を origin に置く。 */
		void AddGlyphRun(Span<const UiGlyphQuad> glyphs, Vector2f origin, uint32_t color, uint32_t texture);

		//--- 描画側の消費用

		[[nodiscard]] Span<const UiVertex> Vertices() const noexcept { return { _vertices.GetData(), _vertices.Num() }; }
		[[nodiscard]] Span<const uint32_t> Indices() const noexcept { return { _indices.GetData(), _indices.Num() }; }
		[[nodiscard]] Span<const UiDrawCommand> Commands() const noexcept { return { _commands.GetData(), _commands.Num() }; }
		[[nodiscard]] bool IsEmpty() const noexcept { return _commands.IsEmpty(); }

	private:
		/** クリップ・テクスチャが現在の状態と一致するコマンドを用意する(違えば新規)。 */
		UiDrawCommand& CurrentCommand(uint32_t texture);

		/** 4頂点のクアッドを積む(座標は軸平行)。 */
		void AddQuad(uint32_t texture, const UiRect& rect, const UiRect& uvRect, uint32_t color);

		TArray<UiVertex> _vertices;
		TArray<uint32_t> _indices;
		TArray<UiDrawCommand> _commands;
		TArray<UiRect> _clipStack;
		UiRect _currentClip{};
	};
}
