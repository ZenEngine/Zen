#pragma once

#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiForEach.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>

#include <concepts>
#include <memory>
#include <utility>

// 宣言的DSL(値型ビルダー)。
//
// 実行モデル(このフレームワークの規則):
//   - ビルド式はマウントごとに **1回だけ** 評価され、保持型ウィジェットツリーを構築して消える。
//     diff / reconcile は存在しない。動的な構造変化は UiForEach / Show 経由のみ。
//   - Bind* はビルダーにラムダを保存するだけで、購読(effect生成)はマウント時に
//     最寄りのマウント境界のスコープで行われる(unmount で自動解除、再マウントで再生成)。
//   - signal の読み取り(.Get())は Bind* のラムダ内でのみ行うこと。ビルド式の地の文で読むと
//     追跡されず、値の変化に追従しない。
//
// 使用例:
//   auto hud = Overlay().Children(
//       VStack().Anchors(UiAnchorPreset::TopLeft).Margin(24.0f).Spacing(8.0f).Children(
//           Text().FontSize(28.0f).BindText([&] { return model.statusText.Get(); }),
//           Image().PreferredSize({ 320.0f, 18.0f })),
//       Text().Anchors(UiAnchorPreset::BottomRight).Content(u8"v1.0")).Build();
//   root.SetContent(std::move(hud));
namespace zen::ui
{
	/** ビルダー/ウィジェットの両方を子として受けるための正規化。 */
	template<std::derived_from<UiWidget> WidgetType>
	[[nodiscard]] inline std::unique_ptr<UiWidget> ToWidget(std::unique_ptr<WidgetType> widget)
	{
		return std::unique_ptr<UiWidget>{ std::move(widget) };
	}

	template<typename BuilderType>
		requires requires(BuilderType builder) { std::move(builder).Build(); }
	[[nodiscard]] inline std::unique_ptr<UiWidget> ToWidget(BuilderType&& builder)
	{
		return ToWidget(std::move(builder).Build());
	}

	/**
	* ビルダー基底(CRTP)。move-only の値型で、全メソッドは右辺値限定
	* (`Text().FontSize(28.0f).Build()` のようにチェーンして使い切る)。
	*/
	template<typename WidgetType, typename DerivedBuilder>
	class TUiWidgetBuilder
	{
	public:
		TUiWidgetBuilder()
			: _widget{ std::make_unique<WidgetType>() }
		{
		}

		TUiWidgetBuilder(const TUiWidgetBuilder&) = delete;
		TUiWidgetBuilder& operator=(const TUiWidgetBuilder&) = delete;
		TUiWidgetBuilder(TUiWidgetBuilder&&) noexcept = default;
		TUiWidgetBuilder& operator=(TUiWidgetBuilder&&) noexcept = default;

		[[nodiscard]] DerivedBuilder&& Margin(const UiMargin& margin) &&
		{
			_widget->SetMargin(margin);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& Margin(const float uniform) &&
		{
			_widget->SetMargin(UiMargin{ uniform });
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& Anchors(const UiAnchorPreset preset) &&
		{
			_widget->SetAnchors(preset);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& Anchors(const UiAnchors& anchors) &&
		{
			_widget->SetAnchors(anchors);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& AnchorOffset(const Vector2f offset) &&
		{
			_widget->SetAnchorOffset(offset);
			return Self();
		}

		/** Stack系親の交差軸での揃え。 */
		[[nodiscard]] DerivedBuilder&& Align(const UiAlignment alignment) &&
		{
			_widget->SetCrossAlignment(alignment);
			return Self();
		}

		/** Stack系親の主軸余白の分配比率。 */
		[[nodiscard]] DerivedBuilder&& Grow(const float grow) &&
		{
			_widget->SetFlexGrow(grow);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& PreferredSize(const Vector2f size) &&
		{
			_widget->SetPreferredSize(size);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& Visible(const bool visible) &&
		{
			_widget->SetVisible(visible);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& HitTest(const bool visible) &&
		{
			_widget->SetHitTestVisible(visible);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& Focusable(const bool focusable = true) &&
		{
			_widget->SetFocusable(focusable);
			return Self();
		}

		/** property の変更に中断可能遷移を宣言する(例: UiProgressBar::kFillProperty)。 */
		[[nodiscard]] DerivedBuilder&& Transition(const UiPropertyId property, const float duration, const UiEasing easing) &&
		{
			_widget->SetTransition(property, duration, easing);
			return Self();
		}

		[[nodiscard]] std::unique_ptr<WidgetType> Build() &&
		{
			return std::move(_widget);
		}

	protected:
		[[nodiscard]] WidgetType& Widget() noexcept { return *_widget; }

		[[nodiscard]] DerivedBuilder&& Self() noexcept
		{
			return static_cast<DerivedBuilder&&>(*this);
		}

	private:
		std::unique_ptr<WidgetType> _widget;
	};

	/** 複数子パネルのビルダー基底。 */
	template<typename WidgetType, typename DerivedBuilder>
	class TUiPanelBuilder : public TUiWidgetBuilder<WidgetType, DerivedBuilder>
	{
	public:
		/** 子を追加順に受ける(ビルダーでも unique_ptr でもよい)。 */
		template<typename... ChildTypes>
		[[nodiscard]] DerivedBuilder&& Children(ChildTypes&&... children) &&
		{
			(this->Widget().AddChild(ToWidget(std::forward<ChildTypes>(children))), ...);
			return this->Self();
		}
	};

	//--- 具象ビルダー

	class UiOverlayBuilder final : public TUiPanelBuilder<UiOverlay, UiOverlayBuilder>
	{
	};

	class UiStackBuilder final : public TUiPanelBuilder<UiStackPanel, UiStackBuilder>
	{
	public:
		explicit UiStackBuilder(const UiStackDirection direction)
		{
			Widget().SetDirection(direction);
		}

		[[nodiscard]] UiStackBuilder&& Spacing(const float spacing) &&
		{
			Widget().SetSpacing(spacing);
			return Self();
		}
	};

	class UiTextBuilder final : public TUiWidgetBuilder<UiTextBlock, UiTextBuilder>
	{
	public:
		[[nodiscard]] UiTextBuilder&& Content(const StringView text) &&
		{
			Widget().SetText(text);
			return Self();
		}

		[[nodiscard]] UiTextBuilder&& FontSize(const float size) &&
		{
			Widget().SetFontSize(size);
			return Self();
		}

		[[nodiscard]] UiTextBuilder&& Color(const UiColor& color) &&
		{
			Widget().SetColor(color);
			return Self();
		}

		/** fn() の戻り(String / StringView / const char8_t*)をテキストへ束縛する。 */
		template<typename Fn>
		[[nodiscard]] UiTextBuilder&& BindText(Fn fn) &&
		{
			UiTextBlock* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetText(StringView{ fn() }); });
				}));
			return Self();
		}
	};

	class UiImageBuilder final : public TUiWidgetBuilder<UiImage, UiImageBuilder>
	{
	public:
		[[nodiscard]] UiImageBuilder&& Texture(const uint32_t texture) &&
		{
			Widget().SetTexture(texture);
			return Self();
		}

		[[nodiscard]] UiImageBuilder&& Tint(const UiColor& tint) &&
		{
			Widget().SetTint(tint);
			return Self();
		}

		[[nodiscard]] UiImageBuilder&& NineSlice(const UiMargin& slice) &&
		{
			Widget().SetNineSlice(slice);
			return Self();
		}

		[[nodiscard]] UiImageBuilder&& CornerRadius(const float radius) &&
		{
			Widget().SetCornerRadius(radius);
			return Self();
		}
	};

	class UiButtonBuilder final : public TUiPanelBuilder<UiButton, UiButtonBuilder>
	{
	public:
		template<typename Fn>
		[[nodiscard]] UiButtonBuilder&& OnClick(Fn callback) &&
		{
			Widget().SetOnClick(TDelegate<void()>::CreateLambda(std::move(callback)));
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& NormalColor(const UiColor& color) &&
		{
			Widget().SetNormalColor(color);
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& HoveredColor(const UiColor& color) &&
		{
			Widget().SetHoveredColor(color);
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& PressedColor(const UiColor& color) &&
		{
			Widget().SetPressedColor(color);
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& CornerRadius(const float radius) &&
		{
			Widget().SetCornerRadius(radius);
			return Self();
		}

		/** この秒数以内の再クリックを無視する(連打ガード)。 */
		[[nodiscard]] UiButtonBuilder&& MultiClickGuard(const float seconds) &&
		{
			Widget().SetMultiClickGuard(seconds);
			return Self();
		}
	};

	class UiProgressBarBuilder final : public TUiWidgetBuilder<UiProgressBar, UiProgressBarBuilder>
	{
	public:
		[[nodiscard]] UiProgressBarBuilder&& Fill(const float fill) &&
		{
			Widget().SetFill(fill);
			return Self();
		}

		[[nodiscard]] UiProgressBarBuilder&& FillColor(const UiColor& color) &&
		{
			Widget().SetFillColor(color);
			return Self();
		}

		[[nodiscard]] UiProgressBarBuilder&& BackgroundColor(const UiColor& color) &&
		{
			Widget().SetBackgroundColor(color);
			return Self();
		}

		[[nodiscard]] UiProgressBarBuilder&& CornerRadius(const float radius) &&
		{
			Widget().SetCornerRadius(radius);
			return Self();
		}

		/** fn() の戻り(0..1)を fill へ束縛する(遷移宣言があれば現在値からブレンド)。 */
		template<typename Fn>
		[[nodiscard]] UiProgressBarBuilder&& BindFill(Fn fn) &&
		{
			UiProgressBar* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetFill(fn()); });
				}));
			return Self();
		}
	};

	class UiShowBuilder final : public TUiWidgetBuilder<UiShow, UiShowBuilder>
	{
	public:
		/** condition() の真偽で子のマウント/アンマウントを切り替える。 */
		template<typename Fn>
		explicit UiShowBuilder(Fn condition)
		{
			UiShow* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, condition = std::move(condition)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, condition] { widget->SetShown(condition()); });
				}));
		}

		/** 単一の子(サブツリー)。 */
		template<typename ChildType>
		[[nodiscard]] UiShowBuilder&& Children(ChildType&& child) &&
		{
			Widget().SetChild(ToWidget(std::forward<ChildType>(child)));
			return Self();
		}
	};

	class UiForEachBuilder final : public TUiWidgetBuilder<UiForEach, UiForEachBuilder>
	{
	public:
		/** keyFn: 要素→安定キー(uint64へ変換可能)。buildFn: 要素→ビルダー/ウィジェット。 */
		template<typename T, typename KeyFn, typename BuildFn>
		UiForEachBuilder(UiState<TArray<T>>& items, KeyFn keyFn, BuildFn buildFn)
		{
			Widget().BindSource(items, std::move(keyFn),
				[buildFn = std::move(buildFn)](const T& item)
				{
					return ToWidget(buildFn(item));
				});
		}

		[[nodiscard]] UiForEachBuilder&& Direction(const UiStackDirection direction) &&
		{
			Widget().SetDirection(direction);
			return Self();
		}

		[[nodiscard]] UiForEachBuilder&& Spacing(const float spacing) &&
		{
			Widget().SetSpacing(spacing);
			return Self();
		}
	};

	//--- ファクトリ(DSLのエントリポイント)

	[[nodiscard]] inline UiOverlayBuilder Overlay()
	{
		return UiOverlayBuilder{};
	}

	[[nodiscard]] inline UiStackBuilder VStack()
	{
		return UiStackBuilder{ UiStackDirection::Vertical };
	}

	[[nodiscard]] inline UiStackBuilder HStack()
	{
		return UiStackBuilder{ UiStackDirection::Horizontal };
	}

	[[nodiscard]] inline UiTextBuilder Text()
	{
		return UiTextBuilder{};
	}

	[[nodiscard]] inline UiImageBuilder Image()
	{
		return UiImageBuilder{};
	}

	[[nodiscard]] inline UiButtonBuilder Button()
	{
		return UiButtonBuilder{};
	}

	[[nodiscard]] inline UiProgressBarBuilder ProgressBar()
	{
		return UiProgressBarBuilder{};
	}

	template<typename Fn>
	[[nodiscard]] UiShowBuilder Show(Fn condition)
	{
		return UiShowBuilder{ std::move(condition) };
	}

	template<typename T, typename KeyFn, typename BuildFn>
	[[nodiscard]] UiForEachBuilder ForEach(UiState<TArray<T>>& items, KeyFn keyFn, BuildFn buildFn)
	{
		return UiForEachBuilder{ items, std::move(keyFn), std::move(buildFn) };
	}
}
