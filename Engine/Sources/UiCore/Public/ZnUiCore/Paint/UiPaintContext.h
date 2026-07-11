#pragma once

#include <ZnUiCore/Paint/UiDrawList.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class IUiFontProvider;

	/**
	* paint 走査のコンテキスト。「現在の DrawList」はここが持つ
	* (UiRoot 固定所有にしない=将来の layer / subtree paint cache が差し替えられる形)。
	*/
	class UiPaintContext final
	{
	public:
		UiPaintContext(UiDrawList& drawList, IUiFontProvider* fontProvider) noexcept
			: _drawList{ &drawList }
			, _fontProvider{ fontProvider }
		{
		}

		[[nodiscard]] UiDrawList& DrawList() noexcept { return *_drawList; }
		[[nodiscard]] IUiFontProvider* FontProvider() const noexcept { return _fontProvider; }

		//--- グループ不透明度(UiShow のフェード等。乗算合成)

		void PushOpacity(const float opacity) noexcept { _opacity *= opacity; }
		void PopOpacity(const float opacity) noexcept { _opacity = opacity > 0.0f ? _opacity / opacity : 1.0f; }
		[[nodiscard]] float GetOpacity() const noexcept { return _opacity; }

		/** 現在の不透明度を色へ適用する(PaintContent は色をこれ経由で発行する)。 */
		[[nodiscard]] uint32_t ApplyOpacity(const uint32_t rgba8) const noexcept
		{
			if (_opacity >= 1.0f)
			{
				return rgba8;
			}
			const uint32_t alpha{ static_cast<uint32_t>(static_cast<float>(rgba8 >> 24) * (_opacity < 0.0f ? 0.0f : _opacity)) };
			return (rgba8 & 0x00FFFFFFu) | (alpha << 24);
		}

	private:
		UiDrawList* _drawList;
		IUiFontProvider* _fontProvider;
		float _opacity{ 1.0f };
	};
}
