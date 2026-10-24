#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Animation/UiAnimatedValue.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Widgets/UiChildList.h>
#include <ZnUiCore/Paint/UiDrawList.h>	// UiTransform2D(レンダートランスフォーム)
#include <ZnUiCore/UiCoreApi.h>

#include <memory>

namespace zen::ui
{
	class UiBindingScheduler;
	class UiBindingScope;
	class UiMountScope;
	struct UiCommandHandler;
	using UiCommandId = StringId;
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
	* ウィジェットの可視性(描画/レイアウト占有/ヒットテストの単一の語彙)。
	* ScrollBox・メニュー・無効ボタン等が独自の bool 解釈を持ち始める前に、ここに一本化する。
	*
	* | 値                    | 描画 | レイアウト占有 | 自分ヒット | 子ヒット |
	* | Visible               |  ○  |      ○       |    ○     |    ○    |
	* | SelfHitTestInvisible  |  ○  |      ○       |    ×     |    ○    |
	* | HitTestInvisible      |  ○  |      ○       |    ×     |    ×    |
	* | Hidden                |  ×  |      ○       |    ×     |    ×    |
	* | Collapsed             |  ×  |   ×(詰める)  |    ×     |    ×    |
	*
	* 既定は SelfHitTestInvisible(ターゲット直撃+同期消費の入力モデルでは、パネルが空き領域の
	* クリックを飲む事故を防ぐため自分ヒットは opt-in)。塗りのある可視リーフ(Image/Button/
	* ProgressBar)は ctor で Visible を宣言する。
	*/
	ZNENUM()
	enum class UiVisibility : uint8_t
	{
		Visible,
		SelfHitTestInvisible,
		HitTestInvisible,
		Hidden,
		Collapsed,
	};

	/** semantic 役割(アクセシビリティ/ツール用の薄い土台。実装は後続、置き場だけ先に固定する)。 */
	ZNENUM()
	enum class UiSemanticRole : uint8_t
	{
		None,
		Panel,
		Text,
		Image,
		Button,
		CheckBox,
		Slider,
		ProgressBar,
		ScrollArea,
	};

	class UiWidget;

	/**
	* 外部参照用の generation 付き弱ハンドル(ゲームスレッド専用)。
	* 遅延 callback / tooltip / drag payload / エディタ参照など、ウィジェット寿命と独立に
	* 参照を保持する場面では生ポインタでなくこれを使う。UiWidget::Resolve で解決(死後は nullptr)。
	*/
	using UiWidgetHandle = dod::slot_map_key64<UiWidget*>;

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
	*     paint dirty       … ウィジェット単位では持たない。無効化は「自分から上の全キャッシュ境界
	*                         (UiCacheLayer)」を dirty にし、UiRoot の「要再記録」フラグを立てる。
	*                         境界の無い部分は全再記録(描画は絵の順序なのでツリーは歩かない)。
	* - ライフサイクル: Mount / Unmount(境界所有者=UiRoot/UiShow/UiForEach が呼ぶ)。
	*   Mount で binding 宣言から effect を生成し、OnMounted を呼ぶ。
	*/
	ZNCLASS()
	class ZNUICORE_API UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		// ctor/dtor は cpp 定義(unique_ptr<UiGestureRecognizer> メンバの完全型要件)。
		UiWidget();
		virtual ~UiWidget();

		UiWidget(const UiWidget&) = delete;
		UiWidget& operator=(const UiWidget&) = delete;

		//--- データ駆動(マークアップ/エディタ)の入口

		/**
		* 子を受け取れるか(パネル=複数、UiShow/UiScrollBox=単一、リーフ=不可)。
		* マークアップのローダとエディタはこれを見てツリーを組む(DSL の AddChild/SetChild と同じ経路)。
		*/
		[[nodiscard]] virtual bool AcceptsChildren() const noexcept { return false; }

		/** データからの子追加(AcceptsChildren が true の型のみ)。ビルド時(マウント前)専用。 */
		virtual void AddChildFromData(std::unique_ptr<UiWidget> child);

		/**
		* データ(マークアップ)から受け取れる子の数。0 = 子を持たない / kUiUnlimitedChildren = 上限なし。
		* 単一の子を差し替える型(UiShow/UiScrollBox)や固定数の型(UiSplitter)は上書きする。
		* ローダは超過をエラーにし、エディタは置ける場所の判定に使う。
		*/
		[[nodiscard]] virtual uint32_t GetMaxDataChildren() const noexcept
		{
			return AcceptsChildren() ? kUiUnlimitedChildren : 0u;
		}

		/**
		* 子の UiLayoutParams のうち、このウィジェットが配置に使うフィールド。
		* Measure/Arrange が実際に読んでいるものと一致させること(エディタの Slot 欄はこれで絞られる)。
		*/
		[[nodiscard]] virtual UiSlotFields GetChildSlotFields() const noexcept { return UiSlotFields::None; }

		/**
		* エディタのパレットから置いたときの初期値(UMG の「置いた直後から見える」)。既定値のままだと大きさ 0 や空文字で
		* 何も映らない型が上書きする。ランタイムの既定値(DSL で組んだとき)は変えない = 置いたときだけの値。
		* エディタはこれを適用した直後のプロパティを UiWidgetCatalog 経由で受け取る(C# に初期値の表を作らない)。
		*/
		virtual void ApplyDesignerDefaults() {}

		/**
		* リフレクション経由でプロパティを書き換えた後に呼ぶ(ローダ/エディタの適用の最後)。
		* setter を通らないため、派生は派生キャッシュ(整形結果・状態色など)をここで作り直す。
		* 既定はレイアウトと描画の無効化。
		*/
		virtual void OnPropertiesChanged();

		//--- ツリー / identity

		[[nodiscard]] UiWidget* GetParent() const noexcept { return _parent; }
		[[nodiscard]] UiRoot* GetRoot() const noexcept { return _root; }
		[[nodiscard]] bool IsMounted() const noexcept { return _root != nullptr; }

		/** 自分への弱ハンドル(生成時に採番・破棄で無効化)。 */
		[[nodiscard]] UiWidgetHandle GetHandle() const noexcept { return _handle; }

		/** ハンドル解決。破棄済みなら nullptr(スロット再利用は generation が防ぐ)。 */
		[[nodiscard]] static UiWidget* Resolve(UiWidgetHandle handle) noexcept;

		/**
		* 子の列挙(非所有のビュー。所有は各型が unique_ptr で好きな形に持つ = 単独の中身と内部部品を別メンバにできる)。
		* paint/hit-test/mount の共通走査に使う。UiShow は表示中のみ返す(保存は GetDataChildren = 表示状態に依らない)。
		*/
		[[nodiscard]] virtual UiChildList GetChildren() const noexcept { return {}; }

		/**
		* データ(マークアップ)としての子 = AddChildFromData で受け取った子だけ。GetChildren には内部部品
		* (UiScrollBox のスクロールバー、UiTabControl の見出し帯など)も含まれるので、シリアライザの書き出しと
		* エディタのノード対応(子インデックスのパス)はこちらを使う。内部部品を持つ型は上書きする。
		*/
		/**
		* キーボード/パッドのナビゲーションの範囲(レイヤーのルートとして問われる)。既定は自分全体。
		* UiScreenStack はアクティブな「フォーカス画面」だけを返す(非アクティブな画面へフォーカスが抜けない)。
		* nullptr = ナビゲーション対象なし。
		*/
		[[nodiscard]] virtual UiWidget* GetNavigationScope() noexcept { return this; }

		[[nodiscard]] virtual UiChildList GetDataChildren() const noexcept
		{
			return AcceptsChildren() ? GetChildren() : UiChildList{};
		}

		//--- 配置パラメータ / 共通プロパティ(変更はレイアウトを無効化する)

		[[nodiscard]] const UiLayoutParams& GetLayoutParams() const noexcept { return _layoutParams; }
		void SetMargin(const UiMargin& margin);
		void SetAnchors(const UiAnchors& anchors);
		void SetAnchors(UiAnchorPreset preset);
		void SetAnchorOffset(Vector2f offset);
		void SetCrossAlignment(UiAlignment alignment);
		/** 中身を揃えて置く親(UiButton)が読む左右 / 上下の揃え(UiLayoutParams)。 */
		void SetHorizontalAlignment(UiAlignment alignment);
		void SetVerticalAlignment(UiAlignment alignment);
		void SetFlexGrow(float grow);
		/** UiGrid のセル(行・列・スパン)。 */
		void SetGridCell(uint16_t row, uint16_t column, uint16_t rowSpan = 1, uint16_t columnSpan = 1);
		/** UiDockPanel の張り付き先。 */
		void SetDock(UiDock dock);

		/** 望むサイズの明示指定。0の軸は MeasureContent の結果を使う。 */
		void SetPreferredSize(Vector2f size);
		[[nodiscard]] Vector2f GetPreferredSize() const noexcept { return _preferredSize; }

		//--- 可視性(表を UiVisibility 参照)

		void SetVisibility(UiVisibility visibility);
		[[nodiscard]] UiVisibility GetVisibility() const noexcept { return _visibility; }

		/** 描画されるか(Hidden / Collapsed 以外)。 */
		[[nodiscard]] bool IsPaintVisible() const noexcept
		{
			return _visibility != UiVisibility::Hidden && _visibility != UiVisibility::Collapsed;
		}

		/** 自分がヒット対象か(Visible のみ)。 */
		[[nodiscard]] bool IsHitTestable() const noexcept { return _visibility == UiVisibility::Visible; }

		/** サブツリーごとヒット透過か(HitTestInvisible / Hidden / Collapsed)。 */
		[[nodiscard]] bool IsHitTestTransparentSubtree() const noexcept
		{
			return _visibility == UiVisibility::HitTestInvisible || !IsPaintVisible();
		}

		/** 子を自分の矩形でクリップするか(描画・ヒットテスト共通。ScrollBox 等が上書き)。 */
		[[nodiscard]] virtual bool ClipsChildren() const noexcept { return false; }

		//--- 有効/無効(Visibility と直交)

		/**
		* 無効ウィジェットは「ヒットで塞ぐ(下へ通さない)が、配送・ジェスチャ・フォーカス・ナビの
		* 対象にならない」。祖先の無効化は配下全体に効く(IsEnabledInHierarchy)。
		*/
		void SetEnabled(bool enabled);
		[[nodiscard]] bool IsEnabled() const noexcept { return _enabled; }
		[[nodiscard]] bool IsEnabledInHierarchy() const noexcept;

		//--- semantic(アクセシビリティ/ツール用の置き場。今は解釈しない)

		void SetSemanticRole(const UiSemanticRole role) noexcept { _semanticRole = role; }
		[[nodiscard]] UiSemanticRole GetSemanticRole() const noexcept { return _semanticRole; }
		void SetSemanticName(const StringView name) { _semanticName = name; }
		[[nodiscard]] StringView GetSemanticName() const noexcept { return _semanticName.ToView(); }

		//--- 入力

		/** フォーカスナビゲーションの対象か。 */
		void SetFocusable(const bool focusable) noexcept { _focusable = focusable; }
		[[nodiscard]] bool IsFocusable() const noexcept { return _focusable; }

		/** ジェスチャ認識器を取り付ける(所有)。配送されたポインタイベントと時間を受け取る。 */
		UiGestureRecognizer& AddGesture(std::unique_ptr<UiGestureRecognizer> gesture);

		/**
		* dispatcher から: OnPointerEvent と取り付け済みジェスチャ(全部)へ配送し、
		* いずれかが反応したか(=バブリング停止)を返す。
		*/
		bool DeliverPointerEvent(const UiPointerEvent& event);

		/** dispatcher から: 押下追跡中の時間依存ジェスチャを前進させる。 */
		void TickGestures(float deltaSeconds);

		/** Wheel イベントに関心があるか(同期消費判定に使う。ScrollBox 等が立てる)。 */
		void SetWantsWheelInput(const bool wants) noexcept { _wantsWheel = wants; }
		[[nodiscard]] bool WantsWheelInput() const noexcept { return _wantsWheel; }

		virtual void OnPointerEnter() {}
		virtual void OnPointerLeave() {}
		virtual void OnFocusChanged(bool /*focused*/) {}
		/** ナビの決定(Accept)。ボタンはクリックと同じ動作を発火する。 */
		virtual void OnNavAccept() {}
		/** ナビの左右(direction=-1/+1)を自分で消費するか(スライダー等)。false ならフォーカス移動。 */
		[[nodiscard]] virtual bool OnNavAdjust(int /*direction*/) { return false; }

		//--- キーボード / 文字入力 / IME(フォーカス中のウィジェットへ配送。未消費なら親へバブリング)

		/** キー押下/解放。true=消費(バブリング停止・ナビへ変換しない)。 */
		[[nodiscard]] virtual bool OnKeyEvent(const UiKeyEvent& /*event*/) { return false; }
		/** 文字入力(WM_CHAR 相当)。 */
		[[nodiscard]] virtual bool OnTextInput(const UiTextInputEvent& /*event*/) { return false; }
		/** IME の未確定/確定。 */
		[[nodiscard]] virtual bool OnImeComposition(const UiImeCompositionEvent& /*event*/) { return false; }
		/**
		* フォーカス中に文字入力/IME を受け取るか(テキスト編集系が true)。true の間は入力バックエンドが
		* 文字キーを同期で消費し(ゲームのバインドへ流さない)、OS の IME を有効にする。
		*/
		[[nodiscard]] virtual bool WantsTextInput() const noexcept { return false; }
		/**
		* フォーカス中に(文字入力ではなく)キー全般を受け取るか(リスト/ツリー/コンボ: Home/End/PageUp/
		* Ctrl+A など)。true の間はゲームのバインドへ流さない。WantsTextInput が true なら暗黙に true。
		*/
		[[nodiscard]] virtual bool WantsKeyboard() const noexcept { return WantsTextInput(); }
		/** IME の候補窓を出す位置(UiRoot ローカル・論理px)。既定は自分の矩形。 */
		[[nodiscard]] virtual UiRect GetImeCaretRect() const noexcept { return _arrangedRect; }
		/** ホバー/キャプチャ中に表示するカーソル。 */
		[[nodiscard]] virtual CursorShape GetCursorShape() const noexcept { return CursorShape::Arrow; }
		/** 軽量モーダル(ポップアップ)の外側クリック / Escape。閉じるのは所有者の責務。 */
		virtual void OnLightDismiss(UiDismissReason /*reason*/) {}
		/**
		* コマンド文脈: この部分木で id を扱うハンドラ(UiCommandScope が提供)。UiCommandRouter が
		* フォーカスから親へ辿って解決する。既定は無し。
		*/
		[[nodiscard]] virtual const UiCommandHandler* FindCommandHandler(UiCommandId /*id*/) const noexcept { return nullptr; }

		/**
		* OS からのファイル D&D(ヒット先から親へバブリング)。Enter/Over で true=受け入れる(OS カーソルがコピー表示)、
		* Drop で true=受け取った。受け入れたウィジェットには Leave/Drop まで Over が届き続ける。
		*/
		[[nodiscard]] virtual bool OnFileDrag(const UiFileDragEvent& /*event*/) { return false; }
		/** フォーカス中に毎フレーム(キャレット点滅・ダブルクリック判定など時間依存の状態用)。 */
		virtual void OnFocusedTick(float /*deltaSeconds*/) {}

		//--- ツールチップ(ホバーが一定時間続くと UiRoot が UiToolTip ポップアップを出す)

		void SetToolTip(const StringView text) { _toolTip = text; }
		[[nodiscard]] StringView GetToolTip() const noexcept { return _toolTip.ToView(); }

		//--- アニメーション(時間は保持層=UiAnimationClock が所有する)

		/** property の変更に中断可能遷移を宣言する(SetAnimatedValue 経由の変更がブレンドになる)。 */
		void SetTransition(UiPropertyId property, float duration, UiEasing easing);
		[[nodiscard]] const UiTransitionSpec* FindTransition(UiPropertyId property) const noexcept;

		//--- レンダートランスフォーム(レイアウトに影響しない見た目だけの回転/拡縮/移動)
		//
		// 全ウィジェット共通のプロパティ。ボタンのバウンス・ポップイン・シェイク等の演出に使う。
		// レイアウトは変わらない(ヒットテストも変換前の矩形で行う=Slate の Render Transform と同じ規約)。

		static constexpr UiPropertyId kRenderScaleProperty{ 0xFF00 };
		static constexpr UiPropertyId kRenderAngleProperty{ 0xFF01 };
		static constexpr UiPropertyId kRenderOffsetProperty{ 0xFF02 };

		void SetRenderScale(Vector2f scale);
		[[nodiscard]] Vector2f GetRenderScale() const noexcept;
		void SetRenderAngle(float radians);
		[[nodiscard]] float GetRenderAngle() const noexcept { return _renderAngle.AsFloat(); }
		void SetRenderOffset(Vector2f offset);
		[[nodiscard]] Vector2f GetRenderOffset() const noexcept;

		/** 変換の中心(自分の矩形に対する正規化。既定=中心)。 */
		void SetRenderPivot(const Vector2f pivot) noexcept { _renderPivot = pivot; }
		[[nodiscard]] Vector2f GetRenderPivot() const noexcept { return _renderPivot; }

		/** 現在の描画変換(恒等ならスタックに積まれない)。 */
		[[nodiscard]] UiTransform2D GetRenderTransform() const noexcept;
		[[nodiscard]] bool HasRenderTransform() const noexcept;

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

		/**
		* 見た目のみの変更(色など)。自分を含む祖先チェーン上の paint cache 境界を dirty にし、
		* UiRoot へ再記録を要求する(境界が無ければ祖先ループは既立で即打ち切られる)。
		*/
		void InvalidatePaint() noexcept;

		//--- 部分木 paint cache(UiCacheLayer が境界。詳細は UiCacheLayer.h)

		/** 自分が paint cache の境界か(境界は自分の部分木の記録結果を保持し、clean なら再利用する)。 */
		[[nodiscard]] virtual bool IsPaintCacheBoundary() const noexcept { return false; }

		/** 境界の記録結果が無効か(境界以外では常に false)。 */
		[[nodiscard]] bool IsPaintCacheDirty() const noexcept { return _paintCacheDirty; }

		//--- 描画

		/** 自分→子孫の順に DrawList へ記録する(非表示ならサブツリーごとスキップ)。 */
		void Paint(UiPaintContext& context);

		//--- ライフサイクル(境界所有者が呼ぶ)

		/** マウント: root を配線し、binding 宣言から effect を生成し、子へ再帰する。scope=最寄りのマウント境界。 */
		void Mount(UiRoot& root, UiMountScope& scope);

		/** 最寄りのマウント境界のスコープ(未マウントなら nullptr)。ポップアップ/窓の所有や遅延コールバックの guard に使う。 */
		[[nodiscard]] UiMountScope* GetMountScope() const noexcept { return _mountScope; }
		/** 最寄りのマウント境界の寿命トークン(未マウントなら常に無効)。 */
		[[nodiscard]] UiLifetimeToken GetLifetimeToken() const noexcept
		{
			return _mountScope != nullptr ? _mountScope->GetToken() : UiLifetimeToken{};
		}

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

		/** 子の描画の後に呼ばれる(スクロールバー等、子の上に重ねる自前描画。クリップ外)。 */
		virtual void PaintPostChildren(UiPaintContext& /*context*/) {}

		/**
		* 本体の描画(PaintContent → 子 → PaintPostChildren)。Paint が不透明度/変換を積んだ後に呼ぶ。
		* UiCacheLayer はこれを上書きして、clean なら記録済み DrawList を再生し、dirty なら
		* 自前の DrawList へ記録してから再生する。
		*/
		virtual void PaintBody(UiPaintContext& context);

		/** 境界の記録完了(UiCacheLayer が記録後に呼ぶ)。 */
		void ClearPaintCacheDirty() noexcept { _paintCacheDirty = false; }

		/** 配送されたポインタイベント(target=自分)。戻り値=消費したか(バブリング停止)。 */
		[[nodiscard]] virtual bool OnPointerEvent(const UiPointerEvent& /*event*/) { return false; }

		/**
		* 遷移対応の値書き込み(binding の setter はここを通す)。目標が同値なら何もしない。
		* 遷移宣言がありマウント済みなら現在有効値スナップショットから target へ tween、
		* なければ即時反映。affectsLayout でレイアウト/再描画の無効化を選ぶ。
		*/
		void SetAnimatedValue(UiAnimatedValue& slot, Span<const float> target, UiPropertyId property, bool affectsLayout);

		virtual void OnMounted() {}
		virtual void OnUnmounted() {}

		/** 子のマウント。既定は GetChildren を同一スコープで再帰。境界ウィジェットは上書きする。 */
		virtual void MountChildren(UiRoot& root, UiMountScope& scope);
		virtual void UnmountChildren();

		/** 親の配線(パネル/境界ウィジェットが子を受け取るときに呼ぶ)。 */
		static void SetParent(UiWidget& child, UiWidget* parent) noexcept { child._parent = parent; }

	private:
		UiWidget* _parent{ nullptr };
		UiRoot* _root{ nullptr };
		UiMountScope* _mountScope{ nullptr };
		UiWidgetHandle _handle{};

		//--- オーサリング対象(マークアップ/エディタが読み書きする。書き換え後は OnPropertiesChanged)

		ZNPROPERTY()
		UiSemanticRole _semanticRole{ UiSemanticRole::None };

		ZNPROPERTY()
		String _semanticName{};

		ZNPROPERTY()
		String _toolTip{};

		ZNPROPERTY()
		UiLayoutParams _layoutParams{};

		ZNPROPERTY()
		Vector2f _preferredSize{};

		ZNPROPERTY()
		UiVisibility _visibility{ UiVisibility::SelfHitTestInvisible };

		ZNPROPERTY()
		bool _enabled{ true };

		ZNPROPERTY()
		bool _focusable{ false };

		ZNPROPERTY()
		Vector2f _renderPivot{ 0.5f, 0.5f };

		//--- 実行時状態(オーサリング対象外)

		Vector2f _desiredSize{};
		UiConstraints _lastMeasureConstraints{};
		UiRect _arrangedRect{};
		TArray<UiBindingDeclaration> _bindingDeclarations;
		TArray<UiTransitionSpec> _transitions;
		TArray<std::unique_ptr<UiGestureRecognizer>> _gestures;
		// レンダートランスフォーム(遷移可能。既定は恒等でスタックにも積まれない)。
		UiAnimatedValue _renderScale{ 2 };
		UiAnimatedValue _renderAngle{ 1 };
		UiAnimatedValue _renderOffset{ 2 };
		bool _wantsWheel{ false };
		bool _hasMeasured{ false };
		bool _layoutDirty{ true };
		bool _childLayoutDirty{ false };
		bool _paintCacheDirty{ true };	// 境界(IsPaintCacheBoundary)でのみ意味を持つ
	};
}
