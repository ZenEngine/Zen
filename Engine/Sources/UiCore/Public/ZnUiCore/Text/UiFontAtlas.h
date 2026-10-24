#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* グリフアトラスの 1 ページ(CPU 側の真実)。ピクセルは RGBA8(RGB=白・A=カバレッジ)で、
	* 描画統合層の既存シェーダ(texel × 頂点色)をそのまま使える形にしてある。
	*
	* - ページは成長せず、足りなくなったら次のページを増やす(既存グリフの UV は不変=世代不要)。
	* - dirty 矩形は「前回アップロード以降に書かれた範囲」。描画側(IUiFontAtlasSource の消費者)が
	*   GPU へ反映したら ClearDirty する。
	* - textureId は UiCore の不透明テクスチャ id(描画統合層が SRV へ解決する)。
	*/
	struct UiFontAtlasPage final
	{
		uint32_t textureId{ 0 };
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		TArray<uint8_t> pixels;		// width*height*4
		uint32_t dirtyMinX{ 0 };
		uint32_t dirtyMinY{ 0 };
		uint32_t dirtyMaxX{ 0 };	// exclusive
		uint32_t dirtyMaxY{ 0 };	// exclusive
		bool dirty{ false };

		void MarkDirty(const uint32_t x, const uint32_t y, const uint32_t w, const uint32_t h) noexcept
		{
			if (!dirty)
			{
				dirtyMinX = x;
				dirtyMinY = y;
				dirtyMaxX = x + w;
				dirtyMaxY = y + h;
				dirty = true;
				return;
			}
			dirtyMinX = x < dirtyMinX ? x : dirtyMinX;
			dirtyMinY = y < dirtyMinY ? y : dirtyMinY;
			dirtyMaxX = x + w > dirtyMaxX ? x + w : dirtyMaxX;
			dirtyMaxY = y + h > dirtyMaxY ? y + h : dirtyMaxY;
		}

		void ClearDirty() noexcept
		{
			dirty = false;
			dirtyMinX = dirtyMinY = dirtyMaxX = dirtyMaxY = 0;
		}
	};

	/** アトラスページの供給元(FreeTypeFontProvider)。描画統合層が毎フレーム単一スレッドで消費する。 */
	class ZNUICORE_API IUiFontAtlasSource
	{
	public:
		virtual ~IUiFontAtlasSource() = default;

		/** 全ページ(追加のみ。順序・textureId は安定)。dirty の消し込みのため非 const。 */
		[[nodiscard]] virtual Span<UiFontAtlasPage> GetAtlasPages() noexcept = 0;
	};
}
