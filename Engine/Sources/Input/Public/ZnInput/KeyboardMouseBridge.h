#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/InputSystem.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

#include <cstdint>
#include <vector>

namespace zen::input
{
	/**
	* ウィンドウのキーボード/マウスイベントを記録し、フレームごとに InputSystem のコントロール値へ書き出す供給元
	* (パッドの GamepadState と対)。キー/ボタンは「このフレームに起きた変化」のリスト、マウス軸(移動量/ホイール)
	* はフレーム内の累積として持ち、`ApplyTo(system)` で渡した InputSystem へ書く。同じ内容を複数のプレイヤー
	* (PlayerInput)へ配れるように、書き出し先を固定せず呼び出しごとに受け取る。全員へ配った後に `EndFrame()`。
	*
	* イベントは消費しない(Unhandled=記録のみ)。配送順で上流(ImGui/ゲーム UI)が消費した入力はここへ来ないので、
	* UI 操作中のキーがゲームアクションへ漏れない。フォーカスを失ったら押下中のキー/ボタンを全て離す
	* (key-up を取りこぼして「押しっぱなし」になるのを防ぐ)。
	*/
	class ZNINPUT_API KeyboardMouseBridge final : public IWindowEventListener
	{
	public:
		/** このフレームの変化(キー/ボタン)と軸の量を system へ書く。EndFrame まで何度でも同じ内容を書ける。 */
		void ApplyTo(InputSystem& system) const;

		/** フレーム終了: 変化リストと軸累積をクリアする(全プレイヤーへ ApplyTo した後に 1 回)。押下状態は保つ。 */
		void EndFrame();

		/** 押下中のキー/ボタンを全て離した状態にする(フォーカス喪失・所有者交代時)。離しはこのフレームの変化として配られる。 */
		void ReleaseAll();

		// IWindowEventListener
		void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
		InputReply OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		InputReply OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		InputReply OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers) override;
		InputReply OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;
		void OnFocusChanged(PlatformBaseWindow& window, bool focused) override;

	private:
		std::vector<RawInputEvent> _changes{}; // このフレームのキー/ボタン変化(発生順)
		uint8_t _keysDown[32]{};               // 256bit(ReleaseAll で離す対象を知るため)
		uint32_t _buttonsDown{ 0 };
		bool _haveLastMouse{ false };
		float _lastMouseX{ 0.0f };
		float _lastMouseY{ 0.0f };
		float _accumulatedDeltaX{ 0.0f };
		float _accumulatedDeltaY{ 0.0f };
		float _accumulatedWheelX{ 0.0f };
		float _accumulatedWheelY{ 0.0f };
	};
}
