#pragma once

#include <ZnUiCore/Animation/UiAnimationClock.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Signals/UiBindingScheduler.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnUiCore/UiCoreApi.h>
#include <ZnUiCore/UiViewportSlotItem.h>
#include <ZnCore/Containers/Span.h>

#include <cstdint>
#include <memory>

namespace zen::ui
{
	class IUiFontProvider;
	class UiDrawList;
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
		static constexpr uint32_t kLayerCount{ 3 };

		UiRoot() = default;
		~UiRoot();

		UiRoot(const UiRoot&) = delete;
		UiRoot& operator=(const UiRoot&) = delete;

		//--- 環境

		void SetFontProvider(IUiFontProvider* provider) noexcept { _fontProvider = provider; }
		[[nodiscard]] IUiFontProvider* GetFontProvider() const noexcept { return _fontProvider; }

		//--- コンテンツ(レイヤー単位。他レイヤーには影響しない)

		void SetLayer(uint32_t layer, std::unique_ptr<UiWidget> content);
		[[nodiscard]] UiWidget* GetLayer(uint32_t layer) const noexcept;

		/** 中身のある最前面レイヤー(フォーカスナビの対象)。無ければ nullptr。 */
		[[nodiscard]] UiWidget* GetTopmostLayer() const noexcept;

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

		/** dirty な場合のみ measure + arrange(定常フレームは即 return)。 */
		void UpdateLayout();

		/** 稼働中の遷移を前進させ、退場フェードが終わった UiShow の遅延 unmount を確定する。 */
		void TickAnimations(float deltaSeconds);

		//--- UiShow の退場フェード(完了時に遅延 unmount する)

		void RequestDeferredHide(UiShow& show);
		void CancelDeferredHide(UiShow& show) noexcept;

		[[nodiscard]] UiBindingScheduler& GetScheduler() noexcept { return _scheduler; }
		[[nodiscard]] UiAnimationClock& GetAnimationClock() noexcept { return _animationClock; }
		[[nodiscard]] UiInputDispatcher& GetInputDispatcher() noexcept { return _inputDispatcher; }

		/** UiWidget::Unmount から: hover / capture / focus のぶら下がり参照を断つ。 */
		void NotifyWidgetUnmounted(UiWidget& widget) noexcept { _inputDispatcher.OnWidgetUnmounted(widget); }

		/**
		* 再描画要求があるフレームだけ全再記録する(容量は保持=再記録もヒープアロケゼロ)。
		* false を返したフレームは前回の drawList をそのまま描画側が再利用する。
		*/
		bool PaintIfNeeded(UiDrawList& drawList);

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

		// レイヤーごとに: コンテンツ + マウント境界スコープ + 誤用検出用の最終 SetLayer フレーム。
		// スコープは対応コンテンツより後に宣言する(effect が死んでからウィジェットが死ぬ)。
		std::unique_ptr<UiWidget> _layers[kLayerCount]{};
		UiBindingScope _layerScopes[kLayerCount]{};
		uint64_t _lastSetLayerFrame[kLayerCount]{ kNoFrame, kNoFrame, kNoFrame };
		// 連続フレームでの SetLayer 回数(誤用=毎フレーム再構築の検出。単発のリロードは 1 のまま)。
		uint32_t _consecutiveSetLayer[kLayerCount]{};
		UiBindingScheduler _scheduler;
		UiAnimationClock _animationClock;
		UiInputDispatcher _inputDispatcher{ *this };
		TArray<UiShow*> _pendingHides;	// 退場フェード中の UiShow(非所有。unmount/再表示で自己解除)
		TArray<UiViewportSlotItem> _viewportSlots; // 直近 paint の viewport 合成項目(UiViewportSlot が発行)
		IUiFontProvider* _fontProvider{ nullptr };
		Vector2f _viewportSize{};
		uint64_t _frameNumber{ 0 };
		bool _repaintRequested{ true };
		bool _viewportDirty{ true };
	};
}
