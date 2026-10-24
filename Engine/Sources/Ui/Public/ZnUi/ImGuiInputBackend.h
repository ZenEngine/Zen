#pragma once
#include <ZnUi/UiApi.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

namespace zen
{
	/**
	* HAL入力イベント(IWindowEventListener)を Dear ImGui の IO へ変換する入力バックエンド。
	*
	* imgui_impl_win32 は使わず、HAL経由でプラットフォーム非依存に受け取る([[imgui-platform-input]])。
	* **ImGuiのグローバルIO(ImGui::GetIO())を入力目的で触るのはこのクラスだけ**。
	* レンダラ(描画)やアプリ入力層(ショートカット)からは分離する。
	*/
	class ZNUI_API ImGuiInputBackend final : public IWindowEventListener
	{
	public:
		// リサイズはレンダラ(スワップチェーン)の関心。ImGuiの表示サイズはNewFrameで設定するため何もしない。
		void OnWindowResized(PlatformBaseWindow& /*window*/, uint32_t /*newWidth*/, uint32_t /*newHeight*/) override {}

		// 入力を ImGui IO へ送り、ImGui が捕捉したい時(WantCaptureMouse/Keyboard)は Handled を返す(下流へ流さない)。
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;
		InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		InputReply OnChar(PlatformBaseWindow& window, uint32_t codepoint) override;
		void OnFocusChanged(PlatformBaseWindow& window, bool focused) override;
		void OnDpiChanged(PlatformBaseWindow& window, float dpiScale) override;
	};
}
