#pragma once

#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Paint/UiColor.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	/**
	* テキスト表示。計測・整形は IUiFontProvider(UiRoot 経由)に委譲する。
	* テキスト/フォントサイズの変更はレイアウトを、色の変更は再描画のみを無効化する。
	*/
	class ZNUICORE_API UiTextBlock final : public UiWidget
	{
	public:
		UiTextBlock()
		{
			SetSemanticRole(UiSemanticRole::Text);
		}

		void SetText(StringView text);
		[[nodiscard]] StringView GetText() const noexcept { return _text.ToView(); }

		void SetFontSize(float size);
		[[nodiscard]] float GetFontSize() const noexcept { return _font.size; }

		void SetColor(const UiColor& color);
		[[nodiscard]] const UiColor& GetColor() const noexcept { return _color; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		String _text;
		UiFontDesc _font{};
		UiColor _color{ UiColor::White };

		// shaping キャッシュ(テキスト/フォント/折返し幅/グリフキャッシュ世代が変わった時のみ再整形)。
		UiShapedText _shaped;
		float _shapedWrapWidth{ -1.0f };
		uint32_t _shapedFontVersion{ 0 };
		bool _shapeDirty{ true };
	};
}
