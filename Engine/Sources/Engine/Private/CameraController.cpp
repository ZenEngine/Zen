#include <ZnEngine/CameraController.h>
#include <ZnEngine/Camera.h>
#include <ZnCore/Math/Vector3.h>

namespace zen
{
	namespace
	{
		constexpr float kLookSensitivity{ 0.0035f };  // ピクセルあたりのラジアン
		constexpr float kPitchLimit{ 1.5f };          // ±約86度
		constexpr float kBaseSpeed{ 4.0f };           // m/s
		constexpr float kFastSpeed{ 16.0f };
	}

	void CameraController::OnKey(PlatformBaseWindow& /*window*/, Key key, bool pressed)
	{
		switch (key)
		{
		case Key::W: _moveForward = pressed; break;
		case Key::S: _moveBack = pressed; break;
		case Key::A: _moveLeft = pressed; break;
		case Key::D: _moveRight = pressed; break;
		case Key::E: _moveUp = pressed; break;
		case Key::Q: _moveDown = pressed; break;
		case Key::LeftShift:
		case Key::RightShift: _fast = pressed; break;
		default: break;
		}
	}

	void CameraController::OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton button, bool pressed)
	{
		if (button == MouseButton::Right)
		{
			_looking = pressed;
			if (!pressed)
			{
				_haveLastMouse = false;
			}
		}
	}

	void CameraController::OnMouseMove(PlatformBaseWindow& /*window*/, float x, float y)
	{
		if (_looking)
		{
			if (_haveLastMouse)
			{
				const float deltaX{ x - _lastMouseX };
				const float deltaY{ y - _lastMouseY };
				_camera.yaw -= deltaX * kLookSensitivity;
				_camera.pitch -= deltaY * kLookSensitivity;
				if (_camera.pitch > kPitchLimit) { _camera.pitch = kPitchLimit; }
				else if (_camera.pitch < -kPitchLimit) { _camera.pitch = -kPitchLimit; }
			}
			_haveLastMouse = true;
		}
		_lastMouseX = x;
		_lastMouseY = y;
	}

	void CameraController::Update(float deltaSeconds)
	{
		Vector3f move{ 0.0f, 0.0f, 0.0f };
		if (_moveForward) { move += _camera.Forward(); }
		if (_moveBack) { move -= _camera.Forward(); }
		if (_moveRight) { move += _camera.Right(); }
		if (_moveLeft) { move -= _camera.Right(); }
		if (_moveUp) { move += Vector3f{ 0.0f, 1.0f, 0.0f }; }
		if (_moveDown) { move -= Vector3f{ 0.0f, 1.0f, 0.0f }; }

		const float speed{ (_fast ? kFastSpeed : kBaseSpeed) * deltaSeconds };
		_camera.position += move * speed;
	}
}
