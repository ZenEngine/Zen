#pragma once
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

namespace zen
{
	class Camera;

	/**
	* フライカメラの入力ハンドラ(WASD 移動 + 右ドラッグで視点回転 + Q/E 上下 + Shift で加速)。
	* InputRouter に登録され、未消費入力を受けて Camera を更新する。ランタイム層(Engine)に属する。
	*/
	class CameraController final : public IWindowEventListener
	{
	public:
		explicit CameraController(Camera& camera) : _camera{ camera } {}

		/** 毎フレーム、押下中キーに応じてカメラを移動する。 */
		void Update(float deltaSeconds);

		void OnWindowResized(PlatformBaseWindow&, uint32_t, uint32_t) override {}
		void OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		void OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		void OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed) override;

	private:
		Camera& _camera;
		bool _moveForward{ false };
		bool _moveBack{ false };
		bool _moveLeft{ false };
		bool _moveRight{ false };
		bool _moveUp{ false };
		bool _moveDown{ false };
		bool _fast{ false };
		bool _looking{ false };
		bool _haveLastMouse{ false };
		float _lastMouseX{ 0.0f };
		float _lastMouseY{ 0.0f };
	};
}
