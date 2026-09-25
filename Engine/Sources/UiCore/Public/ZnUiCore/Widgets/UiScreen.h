#pragma once

#include <ZnCore/Strings/String.h>
#include <ZnUiCore/Widgets/UiOverlay.h>

#include <cstdint>

namespace zen::ui
{
	class UiScreenStack;

	/** 画面がアクティブな間、入力をどこへ届けるか(UiFramework.md §3)。 */
	ZNENUM()
	enum class UiInputMode : uint8_t
	{
		Game,	// 入力はゲームだけ(HUD)。UI はフォーカスを取らない前提
		Menu,	// 入力は UI だけ。下のレイヤーの画面も非アクティブになる(ポーズメニュー・モーダル)
		All,	// 両方へ届く(インゲームのマップ等)
	};

	/**
	* 画面 = マークアップのルート(UiFramework.md §2)。UiScreenStack に push されたときだけ意味を持つ。
	*
	* 「表示中」と「アクティブ」を分ける: アクティブ = 入力とフォーカスを受ける。表示中でも非アクティブな画面は
	* 見えたまま入力もフォーカスも受けない。可視性(Visibility)は**スタックが管理する**(作者が書いた値は上書きされる)。
	*
	* 画面の性質はプロパティで宣言する(マークアップに書ける):
	* - inputMode / desiredFocus(活性化時のフォーカス先 = semanticName) / restoreFocus(再活性化で前回位置へ戻す) /
	*   takesFocus(活性化でフォーカスを取るか。HUD は false) / backCommand(「戻る」で実行するコマンド。F2 で配線)
	*/
	ZNCLASS()
	class ZNUICORE_API UiScreen : public UiOverlay
	{
		ZEN_REFLECT_BODY()
	public:
		void SetInputMode(UiInputMode mode) noexcept { _inputMode = mode; }
		[[nodiscard]] UiInputMode GetInputMode() const noexcept { return _inputMode; }

		void SetDesiredFocus(const StringView name) { _desiredFocus = name; }
		[[nodiscard]] StringView GetDesiredFocus() const noexcept { return _desiredFocus.ToView(); }

		void SetRestoreFocus(const bool restore) noexcept { _restoreFocus = restore; }
		[[nodiscard]] bool GetRestoreFocus() const noexcept { return _restoreFocus; }

		void SetTakesFocus(const bool takes) noexcept { _takesFocus = takes; }
		[[nodiscard]] bool GetTakesFocus() const noexcept { return _takesFocus; }

		void SetBackCommand(const StringView command) { _backCommand = command; }
		[[nodiscard]] StringView GetBackCommand() const noexcept { return _backCommand.ToView(); }

		/**
		* 画面でないルート(従来の HUD や DSL の画面)を既定の画面で包む。中身は画面いっぱいに広げる
		* (レイヤーのルートだったときと同じ = ルート自身のアンカーは効かない)。既定は inputMode = All・フォーカスを取る。
		*/
		[[nodiscard]] static std::unique_ptr<UiScreen> Wrap(std::unique_ptr<UiWidget> content);

		/** 入力とフォーカスを受ける状態か(スタックが決める)。 */
		[[nodiscard]] bool IsActive() const noexcept { return _active; }

	protected:
		/** 非アクティブ → アクティブになった直後(フォーカスは既に入っている)。 */
		virtual void OnActivated() {}
		/** アクティブ → 非アクティブになった直後。 */
		virtual void OnDeactivated() {}

	private:
		friend class UiScreenStack;

		ZNPROPERTY()
		UiInputMode _inputMode{ UiInputMode::Menu };
		ZNPROPERTY()
		String _desiredFocus{};
		ZNPROPERTY()
		bool _restoreFocus{ true };
		ZNPROPERTY()
		bool _takesFocus{ true };
		ZNPROPERTY()
		String _backCommand{};

		bool _active{ false };
		bool _pendingActivation{ false };	// アクティブになったが OnActivated をまだ呼んでいない
		UiWidgetHandle _lastFocus{};	// 非アクティブになったときのフォーカス(restoreFocus で戻す先)
	};
}
