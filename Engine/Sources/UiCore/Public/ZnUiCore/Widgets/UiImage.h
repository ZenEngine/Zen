#pragma once

#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Widgets/UiWidget.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* 画像(または単色パネル)。テクスチャは UiCore には不透明な id で持ち、
	* 描画統合層(Ui)が bindless SRV へ解決する。id 0 = テクスチャ無し(単色塗り)。
	* サイズは SetPreferredSize / アンカーで決める(テクスチャ原寸への自動フィットは持たない)。
	*/
	class ZNUICORE_API UiImage final : public UiWidget
	{
	public:
		static constexpr uint32_t kNoTexture{ 0 };

		UiImage()
		{
			// 塗りのある可視要素=既定でヒット対象(暗幕がクリックを塞ぐ等)。装飾は .HitTest(false)。
			SetHitTestVisible(true);
		}

		void SetTexture(uint32_t texture);
		[[nodiscard]] uint32_t GetTexture() const noexcept { return _texture; }

		void SetTint(const UiColor& tint);
		[[nodiscard]] const UiColor& GetTint() const noexcept { return _tint; }

		/** 9-slice の分割幅(0なら通常の引き伸ばし)。描画対応はテクスチャ寸法の導入と同時(M5)。 */
		void SetNineSlice(const UiMargin& slice);
		[[nodiscard]] const UiMargin& GetNineSlice() const noexcept { return _nineSlice; }

		/** 単色(テクスチャ無し)描画時の角丸半径。 */
		void SetCornerRadius(float radius);
		[[nodiscard]] float GetCornerRadius() const noexcept { return _cornerRadius; }

	protected:
		void PaintContent(UiPaintContext& context) override;

	private:
		uint32_t _texture{ kNoTexture };
		UiColor _tint{ UiColor::White };
		UiMargin _nineSlice{};
		float _cornerRadius{ 0.0f };
	};
}
