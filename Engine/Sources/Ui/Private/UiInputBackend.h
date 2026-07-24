#pragma once

#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnCore/Math/Vector2.h>

namespace zen
{
	class UiSystem;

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
		InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;

	private:
		UiSystem* _uiSystem;
		Vector2f _lastMousePosition{};
	};
}
