#pragma once

#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/Style/UiStyles.h>
#include <ZnUiCore/Widgets/UiButton.h>
#include <ZnUiCore/Widgets/UiCheckBox.h>
#include <ZnUiCore/Widgets/UiForEach.h>
#include <ZnUiCore/Widgets/UiImage.h>
#include <ZnUiCore/Widgets/UiCacheLayer.h>
#include <ZnUiCore/Widgets/UiComboBox.h>
#include <ZnUiCore/Widgets/UiDropZone.h>
#include <ZnUiCore/Widgets/UiLayoutPanels.h>
#include <ZnUiCore/Widgets/UiListView.h>
#include <ZnUiCore/Widgets/UiMenu.h>
#include <ZnUiCore/Widgets/UiTreeView.h>
#include <ZnUiCore/Widgets/UiSplitter.h>
#include <ZnUiCore/Widgets/UiTabControl.h>
#include <ZnUiCore/Widgets/UiTextBox.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiProgressBar.h>
#include <ZnUiCore/Widgets/UiScrollBox.h>
#include <ZnUiCore/Widgets/UiShow.h>
#include <ZnUiCore/Widgets/UiSlider.h>
#include <ZnUiCore/Widgets/UiStackPanel.h>
#include <ZnUiCore/Widgets/UiTextBlock.h>

#include <concepts>
#include <initializer_list>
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

		/** 中身を揃えて置く親(Button)での左右 / 上下の揃え(既定は中央)。 */
		[[nodiscard]] DerivedBuilder&& HorizontalAlignment(const UiAlignment alignment) &&
		{
			_widget->SetHorizontalAlignment(alignment);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& VerticalAlignment(const UiAlignment alignment) &&
		{
			_widget->SetVerticalAlignment(alignment);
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

		/** 可視性(描画/レイアウト占有/ヒットの語彙は UiVisibility の表を参照)。 */
		[[nodiscard]] DerivedBuilder&& Visibility(const UiVisibility visibility) &&
		{
			_widget->SetVisibility(visibility);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& Enabled(const bool enabled) &&
		{
			_widget->SetEnabled(enabled);
			return Self();
		}

		/** fn() の真偽を有効/無効へ束縛する。 */
		template<typename Fn>
		[[nodiscard]] DerivedBuilder&& BindEnabled(Fn fn) &&
		{
			UiWidget* const widget{ _widget.get() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetEnabled(fn()); });
				}));
			return Self();
		}

		/** semantic 名(アクセシビリティ/ツール用)。 */
		[[nodiscard]] DerivedBuilder&& SemanticName(const StringView name) &&
		{
			_widget->SetSemanticName(name);
			return Self();
		}

		/** UiGrid 親でのセル(行・列・スパン)。 */
		[[nodiscard]] DerivedBuilder&& GridCell(const uint16_t row, const uint16_t column, const uint16_t rowSpan = 1, const uint16_t columnSpan = 1) &&
		{
			_widget->SetGridCell(row, column, rowSpan, columnSpan);
			return Self();
		}

		/** UiDockPanel 親での張り付き先。 */
		[[nodiscard]] DerivedBuilder&& Dock(const UiDock dock) &&
		{
			_widget->SetDock(dock);
			return Self();
		}

		/** ツールチップ(ホバーが続くと UiRoot が表示する)。 */
		[[nodiscard]] DerivedBuilder&& ToolTip(const StringView text) &&
		{
			_widget->SetToolTip(text);
			return Self();
		}

		/**
		* 弱ハンドルを受け取る(ビルド式を分割せずに参照を確保する)。
		* ラムダや遅延 callback へウィジェット参照を持ち出すときは生ポインタでなくこれを使い、
		* 使用時に UiWidget::Resolve で解決する(破棄済みなら nullptr)。
		*/
		[[nodiscard]] DerivedBuilder&& CaptureHandle(UiWidgetHandle& outHandle) &&
		{
			outHandle = _widget->GetHandle();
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

		//--- レンダートランスフォーム(見た目のみ。レイアウト/ヒットテストは動かない)

		[[nodiscard]] DerivedBuilder&& RenderScale(const Vector2f scale) &&
		{
			_widget->SetRenderScale(scale);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& RenderAngle(const float radians) &&
		{
			_widget->SetRenderAngle(radians);
			return Self();
		}

		[[nodiscard]] DerivedBuilder&& RenderOffset(const Vector2f offset) &&
		{
			_widget->SetRenderOffset(offset);
			return Self();
		}

		/** 変換の中心(矩形に対する正規化。既定=中心 {0.5, 0.5})。 */
		[[nodiscard]] DerivedBuilder&& RenderPivot(const Vector2f pivot) &&
		{
			_widget->SetRenderPivot(pivot);
			return Self();
		}

		/** fn() の戻り(Vector2f)を描画スケールへ束縛する(遷移宣言があれば現在値からブレンド)。 */
		template<typename Fn>
		[[nodiscard]] DerivedBuilder&& BindRenderScale(Fn fn) &&
		{
			UiWidget* const widget{ _widget.get() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetRenderScale(fn()); });
				}));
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

	/** 中身を 0〜1 個持つ型(UiContentWidget 派生)のビルダー。中身は構築時に一度だけ。 */
	template<typename WidgetType, typename DerivedBuilder>
	class TUiContentBuilder : public TUiWidgetBuilder<WidgetType, DerivedBuilder>
	{
	public:
		/** 中身を設定する(一度だけ。二度目は開発時の誤用として assert)。 */
		template<typename ChildType>
		[[nodiscard]] DerivedBuilder&& Content(ChildType&& child) &&
		{
			this->Widget().SetContent(ToWidget(std::forward<ChildType>(child)));
			return this->Self();
		}

		/** Content の別名(パネルと同じ書き味。子は 1 つだけ受ける = 2 つ以上はコンパイルエラー)。 */
		template<typename ChildType>
		[[nodiscard]] DerivedBuilder&& Children(ChildType&& child) &&
		{
			this->Widget().SetContent(ToWidget(std::forward<ChildType>(child)));
			return this->Self();
		}
	};

	//--- 具象ビルダー

	class UiOverlayBuilder final : public TUiPanelBuilder<UiOverlay, UiOverlayBuilder>
	{
	};

	/** 部分木 paint cache の境界(配置は Overlay と同じ)。 */
	class UiCacheLayerBuilder final : public TUiPanelBuilder<UiCacheLayer, UiCacheLayerBuilder>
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

		[[nodiscard]] UiTextBuilder&& Color(const LinearColor& color) &&
		{
			Widget().SetColor(color);
			return Self();
		}

		[[nodiscard]] UiTextBuilder&& Style(const UiTextStyle& style) &&
		{
			Widget().SetFontSize(style.fontSize);
			Widget().SetColor(style.color);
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
		/** テクスチャ id と寸法(テクセル。9-slice を使うなら必須)。 */
		[[nodiscard]] UiImageBuilder&& Texture(const uint32_t texture, const Vector2f textureSize = Vector2f{}) &&
		{
			Widget().SetTexture(texture, textureSize);
			return Self();
		}

		/** 線形グラデーション塗り(テクスチャ無しのとき)。 */
		[[nodiscard]] UiImageBuilder&& Gradient(const LinearColor& start, const LinearColor& end, const bool vertical = true) &&
		{
			Widget().SetGradient(start, end, vertical);
			return Self();
		}

		[[nodiscard]] UiImageBuilder&& Tint(const LinearColor& tint) &&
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

	class UiButtonBuilder final : public TUiContentBuilder<UiButton, UiButtonBuilder>
	{
	public:
		template<typename Fn>
		[[nodiscard]] UiButtonBuilder&& OnClick(Fn callback) &&
		{
			Widget().SetOnClick(TDelegate<void()>::CreateLambda(std::move(callback)));
			return Self();
		}

		/** コマンドに束縛(クリック=ルーター実行、CanExecute で無効表示)。 */
		[[nodiscard]] UiButtonBuilder&& Command(const UiCommandId id) &&
		{
			Widget().SetCommand(id);
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& NormalColor(const LinearColor& color) &&
		{
			Widget().SetNormalColor(color);
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& HoveredColor(const LinearColor& color) &&
		{
			Widget().SetHoveredColor(color);
			return Self();
		}

		[[nodiscard]] UiButtonBuilder&& PressedColor(const LinearColor& color) &&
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

		[[nodiscard]] UiButtonBuilder&& Style(const UiButtonStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}

		/** ホバー/押下の膨らみ演出(Transition(kRenderScaleProperty,...) と併用する)。 */
		[[nodiscard]] UiButtonBuilder&& HoverScale(const float hover, const float pressed = 1.0f) &&
		{
			Widget().SetHoverScale(hover);
			Widget().SetPressedScale(pressed);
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

		[[nodiscard]] UiProgressBarBuilder&& FillColor(const LinearColor& color) &&
		{
			Widget().SetFillColor(color);
			return Self();
		}

		[[nodiscard]] UiProgressBarBuilder&& BackgroundColor(const LinearColor& color) &&
		{
			Widget().SetBackgroundColor(color);
			return Self();
		}

		[[nodiscard]] UiProgressBarBuilder&& CornerRadius(const float radius) &&
		{
			Widget().SetCornerRadius(radius);
			return Self();
		}

		[[nodiscard]] UiProgressBarBuilder&& Style(const UiProgressBarStyle& style) &&
		{
			Widget().SetFillColor(style.fill);
			Widget().SetBackgroundColor(style.background);
			Widget().SetCornerRadius(style.cornerRadius);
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

	/** 中身は 1 つ(通常 VStack / ForEach)。Content / Children は TUiContentBuilder。 */
	class UiScrollBoxBuilder final : public TUiContentBuilder<UiScrollBox, UiScrollBoxBuilder>
	{
	public:
		[[nodiscard]] UiScrollBoxBuilder&& WheelStep(const float step) &&
		{
			Widget().SetWheelStep(step);
			return Self();
		}
	};

	class UiCheckBoxBuilder final : public TUiWidgetBuilder<UiCheckBox, UiCheckBoxBuilder>
	{
	public:
		[[nodiscard]] UiCheckBoxBuilder&& Checked(const bool checked) &&
		{
			Widget().SetChecked(checked);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiCheckBoxBuilder&& OnChanged(Fn callback) &&
		{
			Widget().SetOnChanged(TDelegate<void(bool)>::CreateLambda(std::move(callback)));
			return Self();
		}

		/** fn() の真偽をチェック状態へ束縛する(モデル→UI。操作は OnChanged で受ける)。 */
		template<typename Fn>
		[[nodiscard]] UiCheckBoxBuilder&& BindChecked(Fn fn) &&
		{
			UiCheckBox* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetChecked(fn()); });
				}));
			return Self();
		}

		[[nodiscard]] UiCheckBoxBuilder&& Style(const UiCheckBoxStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	class UiSliderBuilder final : public TUiWidgetBuilder<UiSlider, UiSliderBuilder>
	{
	public:
		[[nodiscard]] UiSliderBuilder&& Value(const float value) &&
		{
			Widget().SetValue(value);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiSliderBuilder&& OnValueChanged(Fn callback) &&
		{
			Widget().SetOnValueChanged(TDelegate<void(float)>::CreateLambda(std::move(callback)));
			return Self();
		}

		/** fn() の戻り(0..1)を値へ束縛する(モデル→UI。操作は OnValueChanged で受ける)。 */
		template<typename Fn>
		[[nodiscard]] UiSliderBuilder&& BindValue(Fn fn) &&
		{
			UiSlider* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetValue(fn()); });
				}));
			return Self();
		}

		[[nodiscard]] UiSliderBuilder&& NavStep(const float step) &&
		{
			Widget().SetNavStep(step);
			return Self();
		}

		[[nodiscard]] UiSliderBuilder&& Style(const UiSliderStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	class UiShowBuilder final : public TUiContentBuilder<UiShow, UiShowBuilder>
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
	};

	class UiTextBoxBuilder final : public TUiWidgetBuilder<UiTextBox, UiTextBoxBuilder>
	{
	public:
		[[nodiscard]] UiTextBoxBuilder&& Content(const StringView text) &&
		{
			Widget().SetText(text);
			return Self();
		}

		[[nodiscard]] UiTextBoxBuilder&& Placeholder(const StringView text) &&
		{
			Widget().SetPlaceholder(text);
			return Self();
		}

		[[nodiscard]] UiTextBoxBuilder&& FontSize(const float size) &&
		{
			Widget().SetFontSize(size);
			return Self();
		}

		[[nodiscard]] UiTextBoxBuilder&& MultiLine(const bool multiLine = true) &&
		{
			Widget().SetMultiLine(multiLine);
			return Self();
		}

		[[nodiscard]] UiTextBoxBuilder&& ReadOnly(const bool readOnly = true) &&
		{
			Widget().SetReadOnly(readOnly);
			return Self();
		}

		[[nodiscard]] UiTextBoxBuilder&& MaxLength(const std::size_t maxLength) &&
		{
			Widget().SetMaxLength(maxLength);
			return Self();
		}

		[[nodiscard]] UiTextBoxBuilder&& Style(const UiTextBoxStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}

		/** 操作起点の変更(SetText / binding では発火しない)。 */
		template<typename Fn>
		[[nodiscard]] UiTextBoxBuilder&& OnTextChanged(Fn callback) &&
		{
			Widget().SetOnTextChanged(TDelegate<void(StringView)>::CreateLambda(std::move(callback)));
			return Self();
		}

		/** Enter(単一行)/ Ctrl+Enter(複数行)。 */
		template<typename Fn>
		[[nodiscard]] UiTextBoxBuilder&& OnSubmit(Fn callback) &&
		{
			Widget().SetOnSubmit(TDelegate<void(StringView)>::CreateLambda(std::move(callback)));
			return Self();
		}

		/** fn() の戻り(String / StringView)をテキストへ束縛する(モデル→UI。操作は OnTextChanged で受ける)。 */
		template<typename Fn>
		[[nodiscard]] UiTextBoxBuilder&& BindText(Fn fn) &&
		{
			UiTextBox* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetText(StringView{ fn() }); });
				}));
			return Self();
		}
	};

	/**
	* メニュー(項目列)。開くのは UiMenu::Open / MenuBar / 任意のボタンから:
	*   UiMenu::Open(root, Menu().Item(u8"開く", [] {...}).Separator().Build(), anchorRect, UiPopupPlacement::Below);
	*/
	class UiMenuBuilder final : public TUiWidgetBuilder<UiMenu, UiMenuBuilder>
	{
	public:
		template<typename Fn>
		[[nodiscard]] UiMenuBuilder&& Item(const StringView label, Fn onActivate, const StringView shortcut = {}, const bool enabled = true) &&
		{
			std::unique_ptr<UiMenuItem> item{ std::make_unique<UiMenuItem>() };
			item->SetLabel(label);
			item->SetShortcut(shortcut);
			item->SetEnabled(enabled);
			item->SetOnActivate(TDelegate<void()>::CreateLambda(std::move(onActivate)));
			Widget().AddItem(std::move(item));
			return Self();
		}

		/** コマンド項目(ラベル/ショートカット/有効/チェックはコマンド層から。label で上書き可)。 */
		[[nodiscard]] UiMenuBuilder&& CommandItem(const UiCommandId id, const StringView label = {}) &&
		{
			std::unique_ptr<UiMenuItem> item{ std::make_unique<UiMenuItem>() };
			item->SetLabel(label);
			item->SetCommand(id);
			Widget().AddItem(std::move(item));
			return Self();
		}

		/** チェック項目(実行でトグルし onToggle(bool) を受ける)。 */
		template<typename Fn>
		[[nodiscard]] UiMenuBuilder&& CheckItem(const StringView label, const bool checked, Fn onToggle, const StringView shortcut = {}) &&
		{
			std::unique_ptr<UiMenuItem> item{ std::make_unique<UiMenuItem>() };
			item->SetLabel(label);
			item->SetShortcut(shortcut);
			item->SetCheckable(true);
			item->SetChecked(checked);
			item->SetOnToggle(TDelegate<void(bool)>::CreateLambda(std::move(onToggle)));
			Widget().AddItem(std::move(item));
			return Self();
		}

		/** サブメニュー(factory() は開くたびに呼ばれ、UiMenuBuilder か unique_ptr<UiMenu> を返す)。 */
		template<typename Fn>
		[[nodiscard]] UiMenuBuilder&& SubMenu(const StringView label, Fn factory) &&
		{
			std::unique_ptr<UiMenuItem> item{ std::make_unique<UiMenuItem>() };
			item->SetLabel(label);
			item->SetSubMenu(UiMenuFactory::CreateLambda([factory = std::move(factory)]() -> std::unique_ptr<UiMenu>
			{
				return ToMenu(factory());
			}));
			Widget().AddItem(std::move(item));
			return Self();
		}

		[[nodiscard]] UiMenuBuilder&& Separator() &&
		{
			Widget().AddSeparator();
			return Self();
		}

		[[nodiscard]] UiMenuBuilder&& Style(const UiMenuStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}

		[[nodiscard]] static std::unique_ptr<UiMenu> ToMenu(std::unique_ptr<UiMenu> menu) { return menu; }
		[[nodiscard]] static std::unique_ptr<UiMenu> ToMenu(UiMenuBuilder&& builder) { return std::move(builder).Build(); }
	};

	class UiMenuBarBuilder final : public TUiWidgetBuilder<UiMenuBar, UiMenuBarBuilder>
	{
	public:
		/** タイトルとメニュー工場(開くたびに呼ばれる)。 */
		template<typename Fn>
		[[nodiscard]] UiMenuBarBuilder&& Menu(const StringView title, Fn factory) &&
		{
			Widget().AddMenu(title, UiMenuFactory::CreateLambda([factory = std::move(factory)]() -> std::unique_ptr<UiMenu>
			{
				return UiMenuBuilder::ToMenu(factory());
			}));
			return Self();
		}

		[[nodiscard]] UiMenuBarBuilder&& Style(const UiMenuStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	class UiGridBuilder final : public TUiPanelBuilder<UiGrid, UiGridBuilder>
	{
	public:
		/** 行定義(例: Rows({ UiGridLength::Auto(), UiGridLength::Star() }))。 */
		[[nodiscard]] UiGridBuilder&& Rows(std::initializer_list<UiGridLength> rows) &&
		{
			for (const UiGridLength& row : rows)
			{
				Widget().AddRow(row);
			}
			return Self();
		}

		[[nodiscard]] UiGridBuilder&& Columns(std::initializer_list<UiGridLength> columns) &&
		{
			for (const UiGridLength& column : columns)
			{
				Widget().AddColumn(column);
			}
			return Self();
		}

		[[nodiscard]] UiGridBuilder&& Spacing(const Vector2f spacing) &&
		{
			Widget().SetSpacing(spacing);
			return Self();
		}
	};

	class UiDockPanelBuilder final : public TUiPanelBuilder<UiDockPanel, UiDockPanelBuilder>
	{
	public:
		[[nodiscard]] UiDockPanelBuilder&& LastChildFill(const bool fill) &&
		{
			Widget().SetLastChildFill(fill);
			return Self();
		}
	};

	class UiWrapPanelBuilder final : public TUiPanelBuilder<UiWrapPanel, UiWrapPanelBuilder>
	{
	public:
		[[nodiscard]] UiWrapPanelBuilder&& Direction(const UiStackDirection direction) &&
		{
			Widget().SetDirection(direction);
			return Self();
		}

		[[nodiscard]] UiWrapPanelBuilder&& Spacing(const Vector2f spacing) &&
		{
			Widget().SetSpacing(spacing);
			return Self();
		}
	};

	/** 2 分割。Children(first, second) の順。 */
	class UiSplitterBuilder final : public TUiPanelBuilder<UiSplitter, UiSplitterBuilder>
	{
	public:
		[[nodiscard]] UiSplitterBuilder&& Orientation(const UiStackDirection orientation) &&
		{
			Widget().SetOrientation(orientation);
			return Self();
		}

		[[nodiscard]] UiSplitterBuilder&& FirstLength(const float length) &&
		{
			Widget().SetFirstLength(length);
			return Self();
		}

		[[nodiscard]] UiSplitterBuilder&& MinLengths(const float first, const float second) &&
		{
			Widget().SetMinLengths(first, second);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiSplitterBuilder&& OnResized(Fn callback) &&
		{
			Widget().SetOnResized(TDelegate<void(float)>::CreateLambda(std::move(callback)));
			return Self();
		}

		[[nodiscard]] UiSplitterBuilder&& Style(const UiSplitterStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	class UiTabControlBuilder final : public TUiWidgetBuilder<UiTabControl, UiTabControlBuilder>
	{
	public:
		/** タブ追加(content はビルダーでも unique_ptr でも)。 */
		template<typename ChildType>
		[[nodiscard]] UiTabControlBuilder&& Tab(const StringView title, ChildType&& content, const bool closable = true) &&
		{
			Widget().AddTab(title, ToWidget(std::forward<ChildType>(content)), closable);
			return Self();
		}

		[[nodiscard]] UiTabControlBuilder&& Selected(const std::size_t index) &&
		{
			Widget().SelectTab(index);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiTabControlBuilder&& OnSelectionChanged(Fn callback) &&
		{
			Widget().SetOnSelectionChanged(TDelegate<void(std::size_t)>::CreateLambda(std::move(callback)));
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiTabControlBuilder&& OnCloseRequested(Fn callback) &&
		{
			Widget().SetOnCloseRequested(TDelegate<void(std::size_t)>::CreateLambda(std::move(callback)));
			return Self();
		}

		[[nodiscard]] UiTabControlBuilder&& Style(const UiTabStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	/**
	* 仮想化リスト。ItemCount と RowFactory(index → 行ビルダー/ウィジェット)を与える。
	*   ListView().ItemCount(10000).RowFactory([](size_t i) { return Text().Content(...); })
	*/
	class UiListViewBuilder final : public TUiWidgetBuilder<UiListView, UiListViewBuilder>
	{
	public:
		[[nodiscard]] UiListViewBuilder&& ItemCount(const std::size_t count) &&
		{
			Widget().SetItemCount(count);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiListViewBuilder&& RowFactory(Fn factory) &&
		{
			Widget().SetRowFactory(UiRowFactory::CreateLambda([factory = std::move(factory)](const std::size_t index) -> std::unique_ptr<UiWidget>
			{
				return ToWidget(factory(index));
			}));
			return Self();
		}

		[[nodiscard]] UiListViewBuilder&& RowHeight(const float height) &&
		{
			Widget().SetRowHeight(height);
			return Self();
		}

		[[nodiscard]] UiListViewBuilder&& SelectionMode(const UiSelectionMode mode) &&
		{
			Widget().SetSelectionMode(mode);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiListViewBuilder&& OnSelectionChanged(Fn callback) &&
		{
			Widget().SetOnSelectionChanged(TDelegate<void()>::CreateLambda(std::move(callback)));
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiListViewBuilder&& OnActivated(Fn callback) &&
		{
			Widget().SetOnActivated(TDelegate<void(std::size_t)>::CreateLambda(std::move(callback)));
			return Self();
		}

		[[nodiscard]] UiListViewBuilder&& Style(const UiListStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	/**
	* ツリー。Adapter(childCount / child / buildRow)を与える。
	*   TreeView().Adapter([&](id){...count}, [&](id, i){...child}, [&](id){ return Text().Content(name(id)); })
	*/
	class UiTreeViewBuilder final : public TUiWidgetBuilder<UiTreeView, UiTreeViewBuilder>
	{
	public:
		template<typename CountFn, typename ChildFn, typename RowFn>
		[[nodiscard]] UiTreeViewBuilder&& Adapter(CountFn childCount, ChildFn child, RowFn buildRow) &&
		{
			UiTreeAdapter adapter{};
			adapter.childCount = TDelegate<std::size_t(UiTreeNodeId)>::CreateLambda(std::move(childCount));
			adapter.child = TDelegate<UiTreeNodeId(UiTreeNodeId, std::size_t)>::CreateLambda(std::move(child));
			adapter.buildRow = TDelegate<std::unique_ptr<UiWidget>(UiTreeNodeId)>::CreateLambda(
				[buildRow = std::move(buildRow)](const UiTreeNodeId node) -> std::unique_ptr<UiWidget> { return ToWidget(buildRow(node)); });
			Widget().SetAdapter(std::move(adapter));
			return Self();
		}

		[[nodiscard]] UiTreeViewBuilder&& Indent(const float indent) &&
		{
			Widget().SetIndent(indent);
			return Self();
		}

		[[nodiscard]] UiTreeViewBuilder&& RowHeight(const float height) &&
		{
			Widget().SetRowHeight(height);
			return Self();
		}

		[[nodiscard]] UiTreeViewBuilder&& SelectionMode(const UiSelectionMode mode) &&
		{
			Widget().SetSelectionMode(mode);
			return Self();
		}

		[[nodiscard]] UiTreeViewBuilder&& ExpandAll() &&
		{
			Widget().ExpandAll();
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiTreeViewBuilder&& OnSelectionChanged(Fn callback) &&
		{
			Widget().SetOnSelectionChanged(TDelegate<void()>::CreateLambda(std::move(callback)));
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiTreeViewBuilder&& OnActivated(Fn callback) &&
		{
			Widget().SetOnActivated(TDelegate<void(std::size_t)>::CreateLambda(std::move(callback)));
			return Self();
		}
	};

	class UiComboBoxBuilder final : public TUiWidgetBuilder<UiComboBox, UiComboBoxBuilder>
	{
	public:
		[[nodiscard]] UiComboBoxBuilder&& Items(std::initializer_list<StringView> items) &&
		{
			for (const StringView item : items)
			{
				Widget().AddItem(item);
			}
			return Self();
		}

		[[nodiscard]] UiComboBoxBuilder&& Items(const Span<const StringView> items) &&
		{
			Widget().SetItems(items);
			return Self();
		}

		[[nodiscard]] UiComboBoxBuilder&& Selected(const std::size_t index) &&
		{
			Widget().SetSelectedIndex(index);
			return Self();
		}

		[[nodiscard]] UiComboBoxBuilder&& Placeholder(const StringView text) &&
		{
			Widget().SetPlaceholder(text);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiComboBoxBuilder&& OnSelectionChanged(Fn callback) &&
		{
			Widget().SetOnSelectionChanged(TDelegate<void(std::size_t)>::CreateLambda(std::move(callback)));
			return Self();
		}

		/** fn() の戻り(size_t)を選択へ束縛する(モデル→UI)。 */
		template<typename Fn>
		[[nodiscard]] UiComboBoxBuilder&& BindSelected(Fn fn) &&
		{
			UiComboBox* const widget{ &Widget() };
			widget->AddBindingDeclaration(UiBindingDeclaration::CreateLambda(
				[widget, fn = std::move(fn)](UiBindingScope& scope, UiBindingScheduler& scheduler)
				{
					scope.AddEffect(scheduler, [widget, fn] { widget->SetSelectedIndex(static_cast<std::size_t>(fn())); });
				}));
			return Self();
		}

		[[nodiscard]] UiComboBoxBuilder&& Style(const UiComboBoxStyle& style) &&
		{
			Widget().SetStyle(style);
			return Self();
		}
	};

	/**
	* コマンド文脈。配下にフォーカスがあるとき、ここのハンドラが id を扱う。
	*   CommandScope().Handle(kDelete, [&] { ... }, [&] { return HasSelection(); }).Children(...)
	*/
	class UiCommandScopeBuilder final : public TUiPanelBuilder<UiCommandScope, UiCommandScopeBuilder>
	{
	public:
		template<typename ExecFn>
		[[nodiscard]] UiCommandScopeBuilder&& Handle(const UiCommandId id, ExecFn execute) &&
		{
			UiCommandHandler handler{};
			handler.execute = TDelegate<void()>::CreateLambda(std::move(execute));
			Widget().SetHandler(id, std::move(handler));
			return Self();
		}

		template<typename ExecFn, typename CanFn>
		[[nodiscard]] UiCommandScopeBuilder&& Handle(const UiCommandId id, ExecFn execute, CanFn canExecute) &&
		{
			UiCommandHandler handler{};
			handler.execute = TDelegate<void()>::CreateLambda(std::move(execute));
			handler.canExecute = TDelegate<bool()>::CreateLambda(std::move(canExecute));
			Widget().SetHandler(id, std::move(handler));
			return Self();
		}

		/** チェック付き(トグル系コマンド)。 */
		template<typename ExecFn, typename CheckedFn>
		[[nodiscard]] UiCommandScopeBuilder&& HandleToggle(const UiCommandId id, ExecFn execute, CheckedFn isChecked) &&
		{
			UiCommandHandler handler{};
			handler.execute = TDelegate<void()>::CreateLambda(std::move(execute));
			handler.isChecked = TDelegate<bool()>::CreateLambda(std::move(isChecked));
			Widget().SetHandler(id, std::move(handler));
			return Self();
		}
	};

	/** OS ファイル D&D の受け皿。OnDrop(Span<const StringView> paths)。 */
	class UiDropZoneBuilder final : public TUiPanelBuilder<UiDropZone, UiDropZoneBuilder>
	{
	public:
		[[nodiscard]] UiDropZoneBuilder&& Label(const StringView label) &&
		{
			Widget().SetLabel(label);
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiDropZoneBuilder&& OnDrop(Fn callback) &&
		{
			Widget().SetOnDrop(TDelegate<void(Span<const StringView>)>::CreateLambda(std::move(callback)));
			return Self();
		}

		template<typename Fn>
		[[nodiscard]] UiDropZoneBuilder&& AcceptFilter(Fn filter) &&
		{
			Widget().SetAcceptFilter(UiDropZone::AcceptFilter::CreateLambda(std::move(filter)));
			return Self();
		}

		[[nodiscard]] UiDropZoneBuilder&& Style(const UiDropZoneStyle& style) &&
		{
			Widget().SetStyle(style);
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

	[[nodiscard]] inline UiCacheLayerBuilder CacheLayer()
	{
		return UiCacheLayerBuilder{};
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

	[[nodiscard]] inline UiScrollBoxBuilder ScrollBox()
	{
		return UiScrollBoxBuilder{};
	}

	[[nodiscard]] inline UiCheckBoxBuilder CheckBox()
	{
		return UiCheckBoxBuilder{};
	}

	[[nodiscard]] inline UiSliderBuilder Slider()
	{
		return UiSliderBuilder{};
	}

	template<typename Fn>
	[[nodiscard]] UiShowBuilder Show(Fn condition)
	{
		return UiShowBuilder{ std::move(condition) };
	}

	[[nodiscard]] inline UiTextBoxBuilder TextBox()
	{
		return UiTextBoxBuilder{};
	}

	[[nodiscard]] inline UiGridBuilder Grid()
	{
		return UiGridBuilder{};
	}

	[[nodiscard]] inline UiDockPanelBuilder DockPanel()
	{
		return UiDockPanelBuilder{};
	}

	[[nodiscard]] inline UiWrapPanelBuilder WrapPanel()
	{
		return UiWrapPanelBuilder{};
	}

	[[nodiscard]] inline UiSplitterBuilder Splitter()
	{
		return UiSplitterBuilder{};
	}

	[[nodiscard]] inline UiTabControlBuilder TabControl()
	{
		return UiTabControlBuilder{};
	}

	[[nodiscard]] inline UiListViewBuilder ListView()
	{
		return UiListViewBuilder{};
	}

	[[nodiscard]] inline UiTreeViewBuilder TreeView()
	{
		return UiTreeViewBuilder{};
	}

	[[nodiscard]] inline UiComboBoxBuilder ComboBox()
	{
		return UiComboBoxBuilder{};
	}

	[[nodiscard]] inline UiDropZoneBuilder DropZone()
	{
		return UiDropZoneBuilder{};
	}

	[[nodiscard]] inline UiCommandScopeBuilder CommandScope()
	{
		return UiCommandScopeBuilder{};
	}

	[[nodiscard]] inline UiMenuBuilder Menu()
	{
		return UiMenuBuilder{};
	}

	[[nodiscard]] inline UiMenuBarBuilder MenuBar()
	{
		return UiMenuBarBuilder{};
	}

	template<typename T, typename KeyFn, typename BuildFn>
	[[nodiscard]] UiForEachBuilder ForEach(UiState<TArray<T>>& items, KeyFn keyFn, BuildFn buildFn)
	{
		return UiForEachBuilder{ items, std::move(keyFn), std::move(buildFn) };
	}
}
