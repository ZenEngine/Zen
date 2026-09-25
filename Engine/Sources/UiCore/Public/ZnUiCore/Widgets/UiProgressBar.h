#pragma once

#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	/**
	* 進捗/ゲージバー。fill(0..1)はアニメ可能で、`.Transition(UiProgressBar::kFillProperty, ...)`
	* を宣言すると値の変更が現在値からの中断可能ブレンドになる(HPバーの追従等)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiProgressBar final : public UiLeafWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr UiPropertyId kFillProperty{ 1 };

		UiProgressBar()
		{
			SetVisibility(UiVisibility::Visible);	// 塗りのある可視要素=ヒット対象
			SetSemanticRole(UiSemanticRole::ProgressBar);
			_fill.SetImmediate(1.0f);
		}

		/** 目標 fill(0..1)。遷移宣言があれば現在有効値からブレンドする(binding の書き込み先)。 */
		void SetFill(float fill);

		void ApplyDesignerDefaults() override
		{
			SetPreferredSize(Vector2f{ 200.0f, 16.0f });
			SetFill(0.5f);
		}
		[[nodiscard]] float GetFill() const noexcept { return _fill.AsFloat(); }
		[[nodiscard]] float GetTargetFill() const noexcept { return _fill.TargetFloat(); }
		[[nodiscard]] bool IsFillAnimating() const noexcept { return _fill.IsAnimating(); }

		void SetFillColor(const LinearColor& color);
		void SetBackgroundColor(const LinearColor& color);
		void SetCornerRadius(float radius);

	protected:
		void PaintContent(UiPaintContext& context) override;

	private:
		UiAnimatedValue _fill{ 1 };

		ZNPROPERTY()
		LinearColor _fillColor{ LinearColor::FromSrgb(0.35f, 0.75f, 1.0f, 1.0f) };

		ZNPROPERTY()
		LinearColor _backgroundColor{ LinearColor::FromSrgb(0.0f, 0.0f, 0.0f, 0.5f) };

		ZNPROPERTY()
		float _cornerRadius{ 4.0f };
	};
}
