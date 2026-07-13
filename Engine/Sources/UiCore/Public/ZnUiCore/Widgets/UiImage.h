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
	ZNCLASS()
	class ZNUICORE_API UiImage final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr uint32_t kNoTexture{ 0 };

		UiImage()
		{
			// 塗りのある可視要素=既定でヒット対象(暗幕がクリックを塞ぐ等)。
			// 装飾は .Visibility(UiVisibility::SelfHitTestInvisible)。
			SetVisibility(UiVisibility::Visible);
			SetSemanticRole(UiSemanticRole::Image);
		}

		/** テクスチャ id(不透明)と寸法(テクセル。9-slice の UV 換算に使う。不要なら 0)。 */
		void SetTexture(uint32_t texture, Vector2f textureSize = Vector2f{});
		[[nodiscard]] uint32_t GetTexture() const noexcept { return _texture; }
		[[nodiscard]] Vector2f GetTextureSize() const noexcept { return _textureSize; }

		void SetTint(const UiColor& tint);
		[[nodiscard]] const UiColor& GetTint() const noexcept { return _tint; }

		/**
		* 9-slice の分割幅(**テクセル単位**。0なら通常の引き伸ばし)。角は原寸のまま辺と中央が伸びる。
		* テクスチャ寸法(SetTexture の第2引数)が必要。
		*/
		void SetNineSlice(const UiMargin& slice);
		[[nodiscard]] const UiMargin& GetNineSlice() const noexcept { return _nineSlice; }

		/** 単色(テクスチャ無し)描画時の角丸半径。 */
		void SetCornerRadius(float radius);
		[[nodiscard]] float GetCornerRadius() const noexcept { return _cornerRadius; }

		/** 線形グラデーション塗り(テクスチャ無しのとき。tint の代わりに使う)。 */
		void SetGradient(const UiColor& start, const UiColor& end, bool vertical = true);
		void ClearGradient();
		[[nodiscard]] bool HasGradient() const noexcept { return _hasGradient; }

	protected:
		void PaintContent(UiPaintContext& context) override;

	private:
		// texture はランタイムの不透明 id(マークアップでは後段でアセット参照に置き換える)。
		uint32_t _texture{ kNoTexture };
		Vector2f _textureSize{};

		ZNPROPERTY()
		UiColor _tint{ UiColor::White };

		ZNPROPERTY()
		UiMargin _nineSlice{};

		ZNPROPERTY()
		float _cornerRadius{ 0.0f };

		ZNPROPERTY()
		UiColor _gradientStart{ UiColor::White };

		ZNPROPERTY()
		UiColor _gradientEnd{ UiColor::White };

		ZNPROPERTY()
		bool _gradientVertical{ true };

		ZNPROPERTY()
		bool _hasGradient{ false };
	};
}
