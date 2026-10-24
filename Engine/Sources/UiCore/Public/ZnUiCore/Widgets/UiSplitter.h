#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Paint/UiVertexColor.h>
#include <ZnUiCore/Widgets/UiPanel.h>

namespace zen::ui
{
	struct UiSplitterStyle final
	{
		LinearColor divider{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.06f) };
		LinearColor dividerHovered{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 0.6f) };
		float thickness{ 6.0f };
	};

	/**
	* 2 分割(縦=左右 / 横=上下)の仕切り付きパネル。子は最初の 2 つ(first / second)。
	*
	* - first の長さを論理px で保持(SetFirstLength)。min 制約と親サイズでクランプ。
	* - 仕切りのドラッグでリサイズ(カーソルは ResizeEW / ResizeNS)。操作起点の変更は OnResized。
	* - 仕切り自体は自分の矩形内(子は仕切り分だけ詰められる)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiSplitter final : public UiPanel
	{
		ZEN_REFLECT_BODY()
	public:
		UiSplitter();

		/** Horizontal = 左右に分割(仕切りは縦線)、Vertical = 上下。 */
		void SetOrientation(UiStackDirection orientation);
		[[nodiscard]] UiStackDirection GetOrientation() const noexcept { return _orientation; }

		void SetFirstLength(float length);
		[[nodiscard]] float GetFirstLength() const noexcept { return _firstLength; }
		void SetMinLengths(float first, float second);
		void SetStyle(const UiSplitterStyle& style);
		void SetOnResized(TDelegate<void(float)>&& callback) { _onResized = std::move(callback); }

		[[nodiscard]] UiRect GetDividerRect() const noexcept;
		[[nodiscard]] bool IsDragging() const noexcept { return _dragging; }

		/** 子は 2 つ(1 つ目=左/上、2 つ目=右/下)。3 つ目以降は配置されない。 */
		[[nodiscard]] uint32_t GetMaxDataChildren() const noexcept override { return 2u; }
		[[nodiscard]] UiSlotFields GetChildSlotFields() const noexcept override { return UiSlotFields::Margin; }

		[[nodiscard]] CursorShape GetCursorShape() const noexcept override;
		void OnPointerEnter() override;
		void OnPointerLeave() override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintPostChildren(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] int32_t Axis() const noexcept { return _orientation == UiStackDirection::Horizontal ? 0 : 1; }
		[[nodiscard]] float ClampFirst(float length, float total) const noexcept;

		UiSplitterStyle _style{};
		TDelegate<void(float)> _onResized{};

		ZNPROPERTY()
		UiStackDirection _orientation{ UiStackDirection::Horizontal };
		ZNPROPERTY()
		float _firstLength{ 200.0f };
		ZNPROPERTY()
		float _minFirst{ 40.0f };
		ZNPROPERTY()
		float _minSecond{ 40.0f };
		float _dragGrabOffset{ 0.0f };
		bool _dragging{ false };
		bool _hovered{ false };
	};
}
