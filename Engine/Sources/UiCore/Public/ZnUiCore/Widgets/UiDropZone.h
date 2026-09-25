#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Text/UiCachedText.h>
#include <ZnUiCore/Widgets/UiOverlay.h>

namespace zen::ui
{
	struct UiDropZoneStyle final
	{
		LinearColor background{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.03f) };
		LinearColor backgroundActive{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 0.15f) };
		LinearColor border{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.2f) };
		LinearColor borderActive{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		LinearColor text{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.5f) };
		float fontSize{ 14.0f };
		float cornerRadius{ 6.0f };
	};

	/**
	* OS ファイル D&D の受け皿(枠+説明文。ドラッグ中はハイライト)。子を置けば重ねて表示する。
	* OnDrop(paths) を受ける。拡張子フィルタは SetAcceptFilter(判定関数)で。
	*/
	ZNCLASS()
	class ZNUICORE_API UiDropZone final : public UiOverlay
	{
		ZEN_REFLECT_BODY()
	public:
		using AcceptFilter = TDelegate<bool(Span<const StringView>)>;

		UiDropZone();

		void SetLabel(StringView label);
		void SetStyle(const UiDropZoneStyle& style);
		void SetOnDrop(TDelegate<void(Span<const StringView>)>&& callback) { _onDrop = std::move(callback); }
		void SetAcceptFilter(AcceptFilter&& filter) { _filter = std::move(filter); }
		[[nodiscard]] bool IsDragOver() const noexcept { return _dragOver; }

		[[nodiscard]] bool OnFileDrag(const UiFileDragEvent& event) override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		UiCachedText _label;
		UiDropZoneStyle _style{};
		TDelegate<void(Span<const StringView>)> _onDrop{};
		AcceptFilter _filter{};
		bool _dragOver{ false };
	};
}
