#pragma once

#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnCore/Math/Vector2.h>

namespace zen
{
	class UiSystem;
	namespace ui { class UiRoot; }

	/**
	* ゲームUIの入力バックエンド(InputRouter listener)。
	*
	* 登録順は ImGui(エディタ層)の直後・viewport client(カメラ)より前。UIがヒットした
	* イベントは Handled を返してカメラ操作へ漏らさない。判定は同期(ヒットテストのみ)、
	* ウィジェットへの配送は UiInputDispatcher のキュー経由で翌 FrameBegin に行われる。
	*
	* ナビゲーションキー(矢印/Enter/Space)は「フォーカス中のウィジェットがあるとき」だけ
	* 消費する(HUD表示中に矢印キーをゲームから奪わない。メニューは開いたときに SetFocus する)。
	*/
	class UiInputBackend final : public IWindowEventListener
	{
	public:
		explicit UiInputBackend(UiSystem& uiSystem) noexcept
			: _uiSystem{ &uiSystem }
		{
		}

		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;
		InputReply OnKeyEvent(PlatformBaseWindow& window, Key key, bool pressed, KeyModifier modifiers) override;
		InputReply OnChar(PlatformBaseWindow& window, uint32_t codepoint) override;
		InputReply OnImeComposition(PlatformBaseWindow& window, const ImeCompositionEvent& event) override;
		void OnFocusChanged(PlatformBaseWindow& window, bool focused) override;
		bool OnCloseRequested(PlatformBaseWindow& window) override;
		bool OnFileDrag(PlatformBaseWindow& window, const FileDragEvent& event) override;

		/** 直近のマウス位置に対する UI のカーソル形状(UiRenderer が ImGui と合成して適用する)。 */
		[[nodiscard]] CursorShape GetDesiredCursor() const noexcept { return _desiredCursor; }

	private:
		/** 窓 → 配送先(UiRoot / スケール / その窓の直近マウス位置)。未知の窓なら root=nullptr。 */
		struct Target
		{
			ui::UiRoot* root{ nullptr };
			float scale{ 1.0f };
			Vector2f* lastMouse{ nullptr };
			bool main{ false };
		};
		[[nodiscard]] Target Resolve(PlatformBaseWindow& window) noexcept;

		UiSystem* _uiSystem;
		Vector2f _lastMousePosition{};
		CursorShape _desiredCursor{ CursorShape::Arrow };
	};
}
