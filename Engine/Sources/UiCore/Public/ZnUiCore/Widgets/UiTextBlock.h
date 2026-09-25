#pragma once

#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Paint/UiVertexColor.h>
#include <ZnUiCore/Text/UiFontProvider.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	/**
	* テキスト表示。計測・整形は IUiFontProvider(UiRoot 経由)に委譲する。
	* テキスト/フォントサイズの変更はレイアウトを、色の変更は再描画のみを無効化する。
	*/
	ZNCLASS()
	class ZNUICORE_API UiTextBlock final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiTextBlock()
		{
			SetSemanticRole(UiSemanticRole::Text);
		}

		/** リフレクション経由の書き換え後: 整形キャッシュを捨てて作り直す。 */
		void OnPropertiesChanged() override
		{
			_shapeDirty = true;
			UiWidget::OnPropertiesChanged();
		}

		void SetText(StringView text);

		void ApplyDesignerDefaults() override { SetText(u8"Text"); }
		[[nodiscard]] StringView GetText() const noexcept { return _text.ToView(); }

		void SetFontSize(float size);
		[[nodiscard]] float GetFontSize() const noexcept { return _font.size; }

		void SetColor(const LinearColor& color);
		[[nodiscard]] const LinearColor& GetColor() const noexcept { return _color; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		ZNPROPERTY()
		String _text;

		ZNPROPERTY()
		UiFontDesc _font{};

		ZNPROPERTY()
		LinearColor _color{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };

		// shaping キャッシュ(テキスト/フォント/折返し幅/グリフキャッシュ世代が変わった時のみ再整形)。
		UiShapedText _shaped;
		float _shapedWrapWidth{ -1.0f };
		uint32_t _shapedFontVersion{ 0 };
		bool _shapeDirty{ true };
	};
}
