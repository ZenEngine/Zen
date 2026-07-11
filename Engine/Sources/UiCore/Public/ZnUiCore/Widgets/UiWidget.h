#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Animation/UiAnimatedValue.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/UiCoreApi.h>

#include <memory>

namespace zen::ui
{
	class UiBindingScheduler;
	class UiBindingScope;
	class UiGestureRecognizer;
	class UiPaintContext;
	class UiRoot;

	/**
	* マウント時に effect を生成する宣言(DSL の Bind* がウィジェットへ積む)。
	* ビルダー段階ではラムダを保存するだけで、購読(effect生成)はマウント時に
	* 「最寄りのマウント境界のスコープ」を引数で受けて行う。unmount でスコープごと消え、
	* 再マウント(UiShow の再表示など)ではこの宣言から effect を作り直す。
	*/
	using UiBindingDeclaration = TDelegate<void(UiBindingScope&, UiBindingScheduler&)>;

	/**
	* 保持型ウィジェットツリーの基底。
	*
	* - identity はポインタで安定(ビルド関数はマウントごとに1回だけ実行され、diff は存在しない。
	*   動的な構造変化は UiForEach / UiShow 経由のみ)。
	* - レイアウトは Measure(constraints)→Arrange(rect) の2パス+dirty伝播。
	*   clean な部分木は同一 constraints なら Measure がキャッシュを返し、Arrange は同一矩形ならスキップ。
	* - dirty 状態の分類:
	*     _layoutDirty      … 自分の measure/arrange が無効(サイズや配置パラメータの変更)
	*     _childLayoutDirty … 子孫のどこかが layoutDirty(親チェーンへ伝播、既立で打ち切り)
	*     paint dirty       … ウィジェット単位では持たない。UiRoot の「要再記録」フラグ1個
	*                         (描画は絵の順序なので全再記録。ツリーを歩かない)
	* - ライフサイクル: Mount / Unmount(境界所有者=UiRoot/UiShow/UiForEach が呼ぶ)。
	*   Mount で binding 宣言から effect を生成し、OnMounted を呼ぶ。
	*/
	class ZNUICORE_API UiWidget
	{
	public:
		// ctor/dtor は cpp 定義(unique_ptr<UiGestureRecognizer> メンバの完全型要件)。
		UiWidget();
		virtual ~UiWidget();

		UiWidget(const UiWidget&) = delete;
		UiWidget& operator=(const UiWidget&) = delete;

		//--- ツリー

		[[nodiscard]] UiWidget* GetParent() const noexcept { return _parent; }
		[[nodiscard]] UiRoot* GetRoot() const noexcept { return _root; }
		[[nodiscard]] bool IsMounted() const noexcept { return _root != nullptr; }

		/** 子(所有)。paint/hit-test/mount の共通走査に使う。UiShow は表示中のみ返す。 */
		[[nodiscard]] virtual Span<const std::unique_ptr<UiWidget>> GetChildren() const noexcept { return {}; }

		//--- 配置パラメータ / 共通プロパティ(変更はレイアウトを無効化する)

		[[nodiscard]] const UiLayoutParams& GetLayoutParams() const noexcept { return _layoutParams; }
		void SetMargin(const UiMargin& margin);
		void SetAnchors(const UiAnchors& anchors);
		void SetAnchors(UiAnchorPreset preset);
		void SetAnchorOffset(Vector2f offset);
		void SetCrossAlignment(UiAlignment alignment);
		void SetFlexGrow(float grow);

		/** 望むサイズの明示指定。0の軸は MeasureContent の結果を使う。 */
		void SetPreferredSize(Vector2f size);
		[[nodiscard]] Vector2f GetPreferredSize() const noexcept { return _preferredSize; }

		/** 可視性(MVPでは paint / hit-test のみ制御。レイアウトは占有したまま)。 */
		void SetVisible(bool visible);
		[[nodiscard]] bool IsVisible() const noexcept { return _visible; }

		//--- 入力

		/** 自分がヒット対象か(レイアウト専用コンテナは既定 false。可視リーフは ctor で true にする)。 */
		void SetHitTestVisible(const bool visible) noexcept { _hitTestVisible = visible; }
		[[nodiscard]] bool IsHitTestVisible() const noexcept { return _hitTestVisible; }

		/** フォーカスナビゲーションの対象か。 */
		void SetFocusable(const bool focusable) noexcept { _focusable = focusable; }
		[[nodiscard]] bool IsFocusable() const noexcept { return _focusable; }

		/** ジェスチャ認識器を取り付ける(所有)。配送されたポインタイベントと時間を受け取る。 */
		UiGestureRecognizer& AddGesture(std::unique_ptr<UiGestureRecognizer> gesture);

		/** dispatcher から: OnPointerEvent → 取り付け済みジェスチャの順に配送する。 */
		void RoutePointerEvent(const UiPointerEvent& event);

		/** dispatcher から: 押下追跡中の時間依存ジェスチャを前進させる。 */
		void TickGestures(float deltaSeconds);

		virtual void OnPointerEnter() {}
		virtual void OnPointerLeave() {}
		virtual void OnFocusChanged(bool /*focused*/) {}
		/** ナビの決定(Accept)。ボタンはクリックと同じ動作を発火する。 */
		virtual void OnNavAccept() {}

		//--- アニメーション(時間は保持層=UiAnimationClock が所有する)

		/** property の変更に中断可能遷移を宣言する(SetAnimatedValue 経由の変更がブレンドになる)。 */
		void SetTransition(UiPropertyId property, float duration, UiEasing easing);
		[[nodiscard]] const UiTransitionSpec* FindTransition(UiPropertyId property) const noexcept;

		//--- レイアウト

		/** 望むサイズを計算する(clean かつ同一 constraints ならキャッシュを返す)。 */
		Vector2f Measure(const UiConstraints& constraints);

		/** 最終矩形を確定し、子を配置する(clean かつ同一矩形ならスキップ)。 */
		void Arrange(const UiRect& finalRect);

		[[nodiscard]] const UiRect& GetArrangedRect() const noexcept { return _arrangedRect; }
		[[nodiscard]] Vector2f GetDesiredSize() const noexcept { return _desiredSize; }
		[[nodiscard]] bool NeedsLayout() const noexcept { return _layoutDirty || _childLayoutDirty; }

		/** 自分のレイアウトを無効化し、親チェーンへ childLayoutDirty を伝播する。 */
		void InvalidateLayout() noexcept;

		/** 見た目のみの変更(色など)。UiRoot へ再記録を要求するだけでツリーは歩かない。 */
		void InvalidatePaint() noexcept;

		//--- 描画

		/** 自分→子孫の順に DrawList へ記録する(非表示ならサブツリーごとスキップ)。 */
		void Paint(UiPaintContext& context);

		//--- ライフサイクル(境界所有者が呼ぶ)

		/** マウント: root を配線し、binding 宣言から effect を生成し、子へ再帰する。 */
		void Mount(UiRoot& root, UiBindingScope& scope);

		/** アンマウント: 子から逆順に外す。effect の破棄は境界所有者のスコープ Reset が行う。 */
		void Unmount();

		//--- DSL 用

		/** マウント時に実行する binding 宣言を積む(ビルダーの Bind* が呼ぶ)。 */
		void AddBindingDeclaration(UiBindingDeclaration&& declaration);

	protected:
		/** 内容の望むサイズ。既定は (0,0)(SetPreferredSize 指定軸が上書きする)。 */
		[[nodiscard]] virtual Vector2f MeasureContent(const UiConstraints& constraints);

		/** 子の配置。リーフは何もしない。 */
		virtual void ArrangeContent(const UiRect& finalRect);

		/** 自分の描画(子の walk は Paint が行う)。既定は何も描かない。 */
		virtual void PaintContent(UiPaintContext& context);

		/** サブツリーへ乗算されるグループ不透明度(UiShow のフェード等が上書き)。0以下でスキップ。 */
		[[nodiscard]] virtual float GetPaintOpacity() const noexcept { return 1.0f; }

		/** 配送されたポインタイベント(target=自分)。ジェスチャより先に呼ばれる。 */
		virtual void OnPointerEvent(const UiPointerEvent& /*event*/) {}

		/**
		* 遷移対応の値書き込み(binding の setter はここを通す)。目標が同値なら何もしない。
		* 遷移宣言がありマウント済みなら現在有効値スナップショットから target へ tween、
		* なければ即時反映。affectsLayout でレイアウト/再描画の無効化を選ぶ。
		*/
		void SetAnimatedValue(UiAnimatedValue& slot, Span<const float> target, UiPropertyId property, bool affectsLayout);

		virtual void OnMounted() {}
		virtual void OnUnmounted() {}

		/** 子のマウント。既定は GetChildren を同一スコープで再帰。境界ウィジェットは上書きする。 */
		virtual void MountChildren(UiRoot& root, UiBindingScope& scope);
		virtual void UnmountChildren();

		/** 親の配線(パネル/境界ウィジェットが子を受け取るときに呼ぶ)。 */
		static void SetParent(UiWidget& child, UiWidget* parent) noexcept { child._parent = parent; }

	private:
		UiWidget* _parent{ nullptr };
		UiRoot* _root{ nullptr };
		UiLayoutParams _layoutParams{};
		Vector2f _preferredSize{};
		Vector2f _desiredSize{};
		UiConstraints _lastMeasureConstraints{};
		UiRect _arrangedRect{};
		TArray<UiBindingDeclaration> _bindingDeclarations;
		TArray<UiTransitionSpec> _transitions;
		TArray<std::unique_ptr<UiGestureRecognizer>> _gestures;
		bool _visible{ true };
		bool _hasMeasured{ false };
		bool _layoutDirty{ true };
		bool _childLayoutDirty{ false };
		bool _hitTestVisible{ false };
		bool _focusable{ false };
	};
}
