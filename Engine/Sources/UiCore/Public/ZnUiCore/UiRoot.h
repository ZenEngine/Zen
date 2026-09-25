#pragma once

#include <ZnUiCore/Animation/UiAnimationClock.h>
#include <ZnUiCore/Commands/UiCommand.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Widgets/UiPopup.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/Signals/UiBindingScheduler.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnUiCore/UiCoreApi.h>
#include <ZnUiCore/UiViewportSlotItem.h>
#include <ZnCore/Containers/Span.h>

#include <cstdint>
#include <memory>

namespace zen::ui
{
	class IUiClipboard;
	class IUiFontProvider;
	class UiDrawList;
	class UiScreenStack;
	class UiShow;
	class UiWidget;

	/**
	* UIツリーのルート(1画面ぶんの所有者)。グローバル singleton にはしない
	* (複数ウィンドウ/エディタ複数ビューで UiRoot は複数になる)。
	*
	* - コンテンツは**独立したレイヤー**の集まり(下から順に paint、上から順に hit-test)。
	*   シーン viewport スロット・ゲームUI・デバッグUIは所有者が異なるので、単一スロットを
	*   奪い合わせない(SetLayer は他レイヤーに触れない)。
	* - 各レイヤーはマウント境界スコープを持つ。SetLayer はそのレイヤーの全再構築(画面遷移・
	*   ホットリロード・エディタのライブ編集)で、ビルド関数はマウントごとに1回だけ実行される設計。
	*   **毎フレーム再構築し続けている**(=宣言層を毎フレーム再実行している誤用)場合のみ assert する
	*   ── 単発〜数フレームの再構築は正当な経路なので許す。
	* - フレーム順序(所有者=UiSystem が呼ぶ): BeginFrame → (ゲームが Set) →
	*   GetScheduler().Flush() → UpdateLayout() → paint。
	*/
	class ZNUICORE_API UiRoot final
	{
	public:
		//--- レイヤー(奥→手前)

		static constexpr uint32_t kSceneLayer{ 0 };	// シーン viewport スロット(合成ルートが張る)
		static constexpr uint32_t kGameLayer{ 1 };	// ゲームUI(HUD/メニュー)
		static constexpr uint32_t kDebugLayer{ 2 };	// デバッグ/開発オーバーレイ
		static constexpr uint32_t kPopupLayer{ 3 };	// ポップアップ/メニュー/ツールチップ(UiRoot 自身が UiPopupHost を張る)
		static constexpr uint32_t kLayerCount{ 4 };

		UiRoot() = default;
		~UiRoot();

		UiRoot(const UiRoot&) = delete;
		UiRoot& operator=(const UiRoot&) = delete;

		//--- 環境

		void SetFontProvider(IUiFontProvider* provider) noexcept { _fontProvider = provider; }
		[[nodiscard]] IUiFontProvider* GetFontProvider() const noexcept { return _fontProvider; }

		/** コマンド登録簿(アプリに 1 つ。非所有。null=コマンド層無効)。 */
		void SetCommandRegistry(UiCommandRegistry* registry) noexcept { _commandRegistry = registry; }
		[[nodiscard]] UiCommandRegistry* GetCommandRegistry() const noexcept { return _commandRegistry; }
		[[nodiscard]] UiCommandRouter& GetCommandRouter() noexcept { return _commandRouter; }
		[[nodiscard]] const UiCommandRouter& GetCommandRouter() const noexcept { return _commandRouter; }

		/** OS クリップボード(非所有。null=無効。テキスト編集系が使う)。 */
		void SetClipboard(IUiClipboard* clipboard) noexcept { _clipboard = clipboard; }
		[[nodiscard]] IUiClipboard* GetClipboard() const noexcept { return _clipboard; }

		//--- コンテンツ(レイヤー単位。他レイヤーには影響しない)

		void SetLayer(uint32_t layer, std::unique_ptr<UiWidget> content);
		[[nodiscard]] UiWidget* GetLayer(uint32_t layer) const noexcept;

		/**
		* ゲームUIレイヤーに画面スタックを据える(以後、画面の出し入れはスタックの Push/Pop だけ。UiFramework.md §2)。
		* 据えた後に kGameLayer を SetLayer で差し替えるのは誤用(assert)= スタックを迂回して画面を出す経路を塞ぐ。
		*/
		UiScreenStack& InstallScreenStack(std::unique_ptr<UiScreenStack> stack);
		/** 据えた画面スタック(未設定なら nullptr)。 */
		[[nodiscard]] UiScreenStack* GetScreens() const noexcept { return _screens; }

		/** 中身のある最前面レイヤー(フォーカスナビの対象。ポップアップ層は除く=ポップアップはモーダルで扱う)。 */
		[[nodiscard]] UiWidget* GetTopmostLayer() const noexcept;

		//--- ポップアップ(メニュー / コンボ / ツールチップ / 軽量ダイアログ。UiPopup.h)

		/** ポップアップを開く(content はホストが所有。modal なら dispatcher のモーダルへ積む)。 */
		UiPopupId OpenPopup(std::unique_ptr<UiWidget> content, const UiPopupOptions& options);
		/** 閉じる(即座に非表示。unmount/破棄は次の UpdateLayout=配送中に呼んでも安全)。 */
		void ClosePopup(UiPopupId id);
		void ClosePopupGroup(uint32_t group);
		void CloseAllPopups();
		[[nodiscard]] bool IsPopupOpen(UiPopupId id) const noexcept;
		[[nodiscard]] UiWidget* GetPopupContent(UiPopupId id) const noexcept;
		/** widget を含むポップアップ(無ければ kUiPopupNone)。「自分の入っているポップアップを閉じる」に使う。 */
		[[nodiscard]] UiPopupId FindPopupOf(const UiWidget& widget) const noexcept;
		[[nodiscard]] std::size_t GetOpenPopupCount() const noexcept;

		/** ツールチップ表示までのホバー時間(秒)。 */
		void SetToolTipDelay(const float seconds) noexcept { _toolTipDelay = seconds; }
		void SetToolTipStyle(const UiToolTipStyle& style) { _toolTipStyle = style; }
		[[nodiscard]] bool IsToolTipShown() const noexcept { return _toolTipPopup != kUiPopupNone; }

		/** 既定レイヤー(kSceneLayer)への設定。単一ツリーで使う場合の従来API。 */
		void SetContent(std::unique_ptr<UiWidget> content) { SetLayer(kSceneLayer, std::move(content)); }
		[[nodiscard]] UiWidget* GetContent() const noexcept { return GetLayer(kSceneLayer); }

		//--- フレーム駆動

		void BeginFrame() noexcept { ++_frameNumber; }

		/** 現在のフレーム番号(SetLayer の誤用検出・診断用)。 */
		[[nodiscard]] uint64_t GetFrameNumber() const noexcept { return _frameNumber; }

		/** ビューポート(論理px)。変更でレイアウトを無効化する。 */
		void SetViewportSize(Vector2f size);
		[[nodiscard]] Vector2f GetViewportSize() const noexcept { return _viewportSize; }

		/**
		* 各レイヤーを並べる領域をビューポートの内側へ縮める(論理px。既定 0 = 全面)。デザイン時専用:
		* レイアウトエディタのプレビューが「配置領域より一回り大きいキャンバス」を作るのに使う(はみ出した部品も
		* 余白に描かれ、掴める)。描画のクリップはビューポート全面のまま。変更でレイアウトを無効化する。
		*/
		void SetLayoutInset(const UiMargin& inset);
		[[nodiscard]] const UiMargin& GetLayoutInset() const noexcept { return _layoutInset; }
		/** レイヤーを並べる矩形(= ビューポートを LayoutInset で縮めたもの)。 */
		[[nodiscard]] UiRect GetLayoutRect() const noexcept { return UiRect{ Vector2f{}, _viewportSize }.Deflate(_layoutInset); }

		/** dirty な場合のみ measure + arrange(定常フレームは即 return)。 */
		void UpdateLayout();

		/**
		* 稼働中の遷移を前進させ、退場フェードが終わった UiShow の遅延 unmount を確定する。
		* あわせてフォーカス中ウィジェットの OnFocusedTick とツールチップのホバー監視を行う。
		*/
		void TickAnimations(float deltaSeconds);

		//--- UiShow の退場フェード(完了時に遅延 unmount する)

		void RequestDeferredHide(UiShow& show);
		void CancelDeferredHide(UiShow& show) noexcept;

		[[nodiscard]] UiBindingScheduler& GetScheduler() noexcept { return _scheduler; }
		/** レイヤーのマウントスコープ(ポップアップ/窓の所有・遅延コールバックの guard 用)。 */
		[[nodiscard]] UiMountScope& GetLayerScope(const uint32_t layer) noexcept { return _layerScopes[layer]; }
		[[nodiscard]] UiAnimationClock& GetAnimationClock() noexcept { return _animationClock; }
		[[nodiscard]] UiInputDispatcher& GetInputDispatcher() noexcept { return _inputDispatcher; }

		/** UiWidget::Unmount から: hover / capture / focus のぶら下がり参照を断つ。 */
		void NotifyWidgetUnmounted(UiWidget& widget) noexcept { _inputDispatcher.OnWidgetUnmounted(widget); }

		/**
		* 再描画要求があるフレームだけ再記録する(容量は保持=再記録もヒープアロケゼロ)。
		* false を返したフレームは前回の drawList をそのまま描画側が再利用する。
		* UiCacheLayer 配下は clean なら記録済みを連結するだけ(再記録されるのは dirty な境界と境界外)。
		*/
		bool PaintIfNeeded(UiDrawList& drawList);

		/** 直近の PaintIfNeeded(true を返した回)の統計。 */
		[[nodiscard]] const UiPaintStats& GetLastPaintStats() const noexcept { return _lastPaintStats; }

		/**
		* 直近の paint で UiViewportSlot が発行した viewport 合成項目(paint 順)。
		* 定常(再記録なし)フレームは前回の内容がそのまま残る(drawList の再利用と同じ規約)。
		* 矩形の真実は UI layout であり、コンポジタ/入力配送はこれを消費する。
		*/
		[[nodiscard]] Span<const UiViewportSlotItem> GetViewportSlots() const noexcept
		{
			return Span<const UiViewportSlotItem>{ _viewportSlots.GetData(), _viewportSlots.Num() };
		}

		//--- 再描画要求(paint 統合が消費する)

		void RequestRepaint() noexcept { _repaintRequested = true; }
		[[nodiscard]] bool ConsumeRepaintRequest() noexcept
		{
			const bool requested{ _repaintRequested };
			_repaintRequested = false;
			return requested;
		}

	private:
		static constexpr uint64_t kNoFrame{ static_cast<uint64_t>(-1) };

		[[nodiscard]] bool HasAnyLayer() const noexcept;
		[[nodiscard]] UiPopupHost* GetPopupHost() const noexcept;
		UiPopupHost& EnsurePopupHost();
		void UpdateToolTip(float deltaSeconds);

		// レイヤーごとに: コンテンツ + マウント境界スコープ + 誤用検出用の最終 SetLayer フレーム。
		// スコープは対応コンテンツより後に宣言する(effect が死んでからウィジェットが死ぬ)。
		std::unique_ptr<UiWidget> _layers[kLayerCount]{};
		UiMountScope _layerScopes[kLayerCount]{};
		uint64_t _lastSetLayerFrame[kLayerCount]{ kNoFrame, kNoFrame, kNoFrame, kNoFrame };
		// 連続フレームでの SetLayer 回数(誤用=毎フレーム再構築の検出。単発のリロードは 1 のまま)。
		uint32_t _consecutiveSetLayer[kLayerCount]{};
		UiScreenStack* _screens{ nullptr };	// kGameLayer の中身(InstallScreenStack。非所有=_layers が所有)
		UiBindingScheduler _scheduler;
		UiAnimationClock _animationClock;
		UiInputDispatcher _inputDispatcher{ *this };
		UiCommandRouter _commandRouter{ *this };
		UiCommandRegistry* _commandRegistry{ nullptr };
		TArray<UiShow*> _pendingHides;	// 退場フェード中の UiShow(非所有。unmount/再表示で自己解除)
		TArray<UiViewportSlotItem> _viewportSlots; // 直近 paint の viewport 合成項目(UiViewportSlot が発行)
		IUiFontProvider* _fontProvider{ nullptr };
		IUiClipboard* _clipboard{ nullptr };
		UiPaintStats _lastPaintStats{};
		// ツールチップ: ホバー元(ツールチップ文字列を持つ最寄りの祖先)が一定時間変わらなければ表示。
		UiToolTipStyle _toolTipStyle{};
		UiWidgetHandle _toolTipSource{};
		UiPopupId _toolTipPopup{ kUiPopupNone };
		float _toolTipDelay{ 0.5f };
		float _toolTipHoverSeconds{ 0.0f };
		uint32_t _toolTipPointerSerial{ 0 };
		Vector2f _viewportSize{};
		UiMargin _layoutInset{};
		uint64_t _frameNumber{ 0 };
		bool _repaintRequested{ true };
		bool _viewportDirty{ true };
	};
}
