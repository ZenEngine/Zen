#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Paint/UiVertexColor.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	struct UiScrollBarStyle final
	{
		LinearColor track{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.08f) };
		LinearColor thumb{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.35f) };
		LinearColor thumbHovered{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.55f) };
		LinearColor thumbDragging{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.75f) };
		float thickness{ 8.0f };
		float minThumbLength{ 20.0f };
	};

	/**
	* 独立したスクロールバー(縦/横)。値はコンテンツ座標のオフセット [0, content - viewport]。
	*
	* - つまみのドラッグ、トラッククリック(ページ送り)。ホイールは持たない(所有側=ScrollBox が受ける)。
	* - モデルは所有側にある(SetRange / SetValue で写す)。操作起点の変更だけ OnScroll で通知。
	* - コンテンツがビューポートに収まるときは自動で Collapsed(所有側のレイアウトから消える)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiScrollBar final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiScrollBar();

		void SetOrientation(UiStackDirection orientation);
		[[nodiscard]] UiStackDirection GetOrientation() const noexcept { return _orientation; }

		/** content: 全長、viewport: 見えている長さ。収まるなら自動で非表示(autoHide)。 */
		void SetRange(float contentLength, float viewportLength);
		void SetValue(float value);
		[[nodiscard]] float GetValue() const noexcept { return _value; }
		[[nodiscard]] float GetMaxValue() const noexcept;
		void SetAutoHide(const bool autoHide) noexcept { _autoHide = autoHide; }
		void SetStyle(const UiScrollBarStyle& style);

		void SetOnScroll(TDelegate<void(float)>&& callback) { _onScroll = std::move(callback); }

		[[nodiscard]] bool IsDragging() const noexcept { return _dragging; }
		/** つまみの矩形(テスト/所有側の描画用)。 */
		[[nodiscard]] UiRect GetThumbRect() const noexcept;

		void OnPointerEnter() override;
		void OnPointerLeave() override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] int32_t Axis() const noexcept { return _orientation == UiStackDirection::Vertical ? 1 : 0; }
		[[nodiscard]] float TrackLength() const noexcept;
		[[nodiscard]] float ThumbLength() const noexcept;
		void SetValueInteractive(float value);
		void UpdateVisibility();

		UiScrollBarStyle _style{};
		TDelegate<void(float)> _onScroll{};

		ZNPROPERTY()
		UiStackDirection _orientation{ UiStackDirection::Vertical };
		float _contentLength{ 0.0f };
		float _viewportLength{ 0.0f };
		float _value{ 0.0f };
		float _dragGrabOffset{ 0.0f };	// つまみ内の掴んだ位置(トラック座標)
		bool _autoHide{ true };
		bool _dragging{ false };
		bool _hovered{ false };
	};
}
