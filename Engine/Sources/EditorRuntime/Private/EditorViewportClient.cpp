#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>

namespace zen
{
	namespace
	{
		constexpr float kLookSensitivity{ 0.0035f };  // ピクセルあたりのラジアン(look/orbit)
		constexpr float kPitchLimit{ 1.5f };          // ±約86度
		constexpr float kBaseSpeed{ 4.0f };           // m/s
		constexpr float kFastSpeed{ 16.0f };
		constexpr float kPanFactor{ 0.0015f };        // パン量 = dpx * focusDistance * これ
		constexpr float kDollyDragFactor{ 0.005f };   // Alt+RMB ドラッグの dolly 量 = dpx * focusDistance * これ
		constexpr float kWheelFactor{ 0.15f };        // ホイール1ノッチの dolly = focusDistance * これ
		constexpr float kMinFocusDistance{ 0.05f };
	}

	void EditorViewportClient::ApplyRotation()
	{
		_camera.rotation = Quaternion::FromRotationY(_yaw) * Quaternion::FromRotationX(_pitch);
	}

	InputReply EditorViewportClient::OnKey(PlatformBaseWindow& /*window*/, Key key, bool pressed)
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
		case Key::LeftAlt:
		case Key::RightAlt: _altDown = pressed; break;
		default: return InputReply::Unhandled(); // ナビ以外のキーは消費しない
		}
		return InputReply::Handled();
	}

	InputReply EditorViewportClient::OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton button, bool pressed)
	{
		// 素の LMB はギズモが優先(ホバー中のみ受理)。Alt+LMB(オービット)等のカメラ操作は従来通り。
		if (button == MouseButton::Left)
		{
			if (pressed && !_altDown && !_rmbDown && !_mmbDown && TransformGizmo::Get().BeginPress())
			{
				_gizmoDragging = true;
				return InputReply::Handled(); // カメラのドラッグ状態にしない
			}
			if (!pressed && _gizmoDragging)
			{
				TransformGizmo::Get().EndPress();
				_gizmoDragging = false;
				return InputReply::Handled();
			}
		}

		switch (button)
		{
		case MouseButton::Left: _lmbDown = pressed; break;
		case MouseButton::Middle: _mmbDown = pressed; break;
		case MouseButton::Right: _rmbDown = pressed; break;
		default: break;
		}
		if (!_lmbDown && !_mmbDown && !_rmbDown)
		{
			_haveLastMouse = false;
		}
		return InputReply::Handled(); // viewport がマウスボタンを消費(ドラッグ捕捉の起点)
	}

	InputReply EditorViewportClient::OnMouseMove(PlatformBaseWindow& /*window*/, float x, float y)
	{
		// ギズモドラッグ中はポインタだけ更新して消費(カメラを動かさない)。
		if (_gizmoDragging)
		{
			TransformGizmo::Get().SetPointer(x, y);
			_lastMouseX = x;
			_lastMouseY = y;
			return InputReply::Handled();
		}

		const bool anyDrag{ _lmbDown || _mmbDown || _rmbDown };
		if (!anyDrag)
		{
			TransformGizmo::Get().SetPointer(x, y); // ホバー判定用(カメラナビ中は据え置き)
		}
		if (anyDrag && _haveLastMouse)
		{
			const float dx{ x - _lastMouseX };
			const float dy{ y - _lastMouseY };
			if (_altDown && _lmbDown) { Orbit(dx, dy); }                                  // Maya/UE: Alt+LMB タンブル
			else if (_altDown && _mmbDown) { Pan(dx, dy); }                               // Maya: Alt+MMB トラック
			else if (_altDown && _rmbDown) { Dolly(-dx * _focusDistance * kDollyDragFactor); } // Maya: Alt+RMB ドリー
			else if (_rmbDown) { Look(dx, dy); }                                          // UE: RMB で視点回転
			else if (_mmbDown) { Pan(dx, dy); }                                           // 素の MMB でもパン
		}
		_haveLastMouse = anyDrag;
		_lastMouseX = x;
		_lastMouseY = y;
		return anyDrag ? InputReply::Handled() : InputReply::Unhandled(); // ドラッグ中のみ消費(ホバーは未消費)
	}

	InputReply EditorViewportClient::OnMouseWheel(PlatformBaseWindow& /*window*/, float /*deltaX*/, float deltaY)
	{
		Dolly(deltaY * _focusDistance * kWheelFactor); // ホイール上=前進(ズームイン)
		return InputReply::Handled();
	}

	void EditorViewportClient::Look(float dx, float dy)
	{
		_yaw -= dx * kLookSensitivity;
		_pitch -= dy * kLookSensitivity;
		if (_pitch > kPitchLimit) { _pitch = kPitchLimit; }
		else if (_pitch < -kPitchLimit) { _pitch = -kPitchLimit; }
		ApplyRotation();
	}

	void EditorViewportClient::Orbit(float dx, float dy)
	{
		const Vector3f pivot{ _camera.position + _camera.Forward() * _focusDistance };
		Look(dx, dy); // rotation 更新
		_camera.position = pivot - _camera.Forward() * _focusDistance;
	}

	void EditorViewportClient::Pan(float dx, float dy)
	{
		const float scale{ _focusDistance * kPanFactor };
		_camera.position -= _camera.Right() * (dx * scale);
		_camera.position += _camera.Up() * (dy * scale); // 画面 y は下向き
	}

	void EditorViewportClient::Dolly(float amount)
	{
		float newFocus{ _focusDistance - amount };
		if (newFocus < kMinFocusDistance)
		{
			amount = _focusDistance - kMinFocusDistance;
			newFocus = kMinFocusDistance;
		}
		_camera.position += _camera.Forward() * amount;
		_focusDistance = newFocus;
	}

	void EditorViewportClient::Update(float deltaSeconds)
	{
		if (!_rmbDown || _altDown) // UE フライ: RMB 押下中(Alt なし)のみ
		{
			return;
		}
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

	std::unique_ptr<IViewportClient> CreateEditorViewportClient()
	{
		return std::make_unique<EditorViewportClient>();
	}
}
