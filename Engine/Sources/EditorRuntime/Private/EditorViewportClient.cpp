#include <ZnInput/InputTypes.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnInput/InputSystem.h>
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
		constexpr float kWheelFactor{ 0.15f };        // ホイール1ノッチの前進量 = 基準距離 * これ
		constexpr float kMinWheelReference{ 1.0f };   // ホイール速度の基準距離の下限(近接/貫通後も動けるように)
		constexpr float kMinFocusDistance{ 0.05f };
		constexpr float kClickDragThresholdPx{ 4.0f }; // これ(×DPI)を超えて動いたらクリックではなくドラッグ
		constexpr float kPadStickDeadZone{ 0.24f }; // スティックの遊び(DeadZone modifier のカットオフ)
		constexpr float kPadTriggerDeadZone{ 0.1f };
		constexpr float kPadLookRate{ 2.5f };       // 右スティック全倒しの視点回転速度(rad/s)

		// エディタカメラのアクション名(BindInput で登録し Update で読む)
		constexpr const char8_t* kActionPadMoveForward{ u8"editorCamera.padMoveForward" };
		constexpr const char8_t* kActionPadMoveRight{ u8"editorCamera.padMoveRight" };
		constexpr const char8_t* kActionPadMoveUp{ u8"editorCamera.padMoveUp" };
		constexpr const char8_t* kActionPadLookYaw{ u8"editorCamera.padLookYaw" };
		constexpr const char8_t* kActionPadLookPitch{ u8"editorCamera.padLookPitch" };
		constexpr const char8_t* kActionPadFast{ u8"editorCamera.padFast" };
	}

	EditorViewportClient::EditorViewportClient() = default;

	EditorViewportClient::~EditorViewportClient()
	{
		if (_input != nullptr && _padContext != nullptr)
		{
			_input->RemoveMappingContext(*_padContext);
		}
	}

	void EditorViewportClient::BindInput(input::InputSystem& inputSystem)
	{
		_input = &inputSystem;

		const auto registerAxisAction{ [&inputSystem](const char8_t* const name)
		{
			inputSystem.RegisterAction(input::InputActionDesc{
				.name = String{ name }, .valueType = input::InputActionValueType::Axis1D });
		} };
		registerAxisAction(kActionPadMoveForward);
		registerAxisAction(kActionPadMoveRight);
		registerAxisAction(kActionPadMoveUp);
		registerAxisAction(kActionPadLookYaw);
		registerAxisAction(kActionPadLookPitch);
		inputSystem.RegisterAction(input::InputActionDesc{
			.name = String{ kActionPadFast }, .valueType = input::InputActionValueType::Bool });

		// 左スティック=前後左右、トリガ=上下(RT 上昇 / LT 下降)、右スティック=視点、LB=高速。
		// スティック上=+1(GameInput 規約)。UI フォーカス中は UiNav コンテキスト(高 priority)が
		// 同じコントロールを consume するので、ここへは届かない。
		_padContext = std::make_unique<input::InputMappingContext>(u8"EditorCameraPad");
		const auto axisBinding{ [](const char8_t* const action, const input::GamepadAxis axis,
			const float scale, const float deadZone)
		{
			input::InputBindingDesc binding{};
			binding.actionName = String{ action };
			binding.control = input::ControlId::FromGamepadAxis(axis);
			binding.valueScale = input::InputActionValue::Axis1D(scale);
			binding.modifiers.push_back(input::InputModifierDesc{
				.kind = input::ModifierKind::DeadZone, .parameter0 = deadZone });
			// 閾値 0 の Down トリガ = 非ゼロ値を常にイベント経路へ乗せる。既定(閾値 0.5)だと弱い入力が
			// 「値だけ上書き」経路に落ち、同一アクション複数バインド(RT/LT)の加算が壊れる。
			binding.triggers.push_back(input::InputTriggerDesc{
				.kind = input::TriggerKind::Down, .actuationThreshold = 0.0f });
			return binding;
		} };
		_padContext->AddBinding(axisBinding(kActionPadMoveForward, input::GamepadAxis::LeftY, 1.0f, kPadStickDeadZone));
		_padContext->AddBinding(axisBinding(kActionPadMoveRight, input::GamepadAxis::LeftX, 1.0f, kPadStickDeadZone));
		_padContext->AddBinding(axisBinding(kActionPadMoveUp, input::GamepadAxis::RightTrigger, 1.0f, kPadTriggerDeadZone));
		_padContext->AddBinding(axisBinding(kActionPadMoveUp, input::GamepadAxis::LeftTrigger, -1.0f, kPadTriggerDeadZone));
		_padContext->AddBinding(axisBinding(kActionPadLookYaw, input::GamepadAxis::RightX, 1.0f, kPadStickDeadZone));
		_padContext->AddBinding(axisBinding(kActionPadLookPitch, input::GamepadAxis::RightY, 1.0f, kPadStickDeadZone));
		input::InputBindingDesc fastBinding{};
		fastBinding.actionName = String{ kActionPadFast };
		fastBinding.control = input::ControlId::FromGamepadButton(input::GamepadButton::LeftShoulder);
		_padContext->AddBinding(fastBinding);
		inputSystem.AddMappingContext(*_padContext, 0);
	}

	void EditorViewportClient::ApplyRotation()
	{
		_camera.rotation = Quaternion::FromRotationY(_yaw) * Quaternion::FromRotationX(_pitch);
	}

	InputReply EditorViewportClient::OnKey(PlatformBaseWindow& /*window*/, Key key, bool pressed)
	{
		// エディタのグローバルショートカット転送(Ctrl+Z=Undo / Ctrl+Shift+Z・Ctrl+Y=Redo)。
		// 埋め込みビューポートはキーボードフォーカスがランタイム側にあり、そのままではエディタへ
		// 届かない(=ギズモ操作直後の Undo が「効かない」)ため、ここで拾ってエディタへ送り返す。
		if (pressed && _ctrlDown && !_rmbDown)
		{
			if (key == Key::Z)
			{
				_pendingEditorCommands.push_back(
					_fast ? PendingEditorCommand::Redo : PendingEditorCommand::Undo); // _fast = Shift 押下
				return InputReply::Handled();
			}
			if (key == Key::Y)
			{
				_pendingEditorCommands.push_back(PendingEditorCommand::Redo);
				return InputReply::Handled();
			}
		}

		// F = 選択をフレームに収める(注視点へ寄る)。RMB フライ中は WASD 移動に譲る。実際の bounds 計算と
		// カメラ移動はブリッジ(EditorPickingSubsystem)が行う — ここでは要求を積むだけ。
		if (pressed && !_rmbDown && key == Key::F)
		{
			_hasPendingFrameSelected = true;
			return InputReply::Handled();
		}

		// G = 開発アイコン(ビルボード)の表示トグル。表示状態の真実はエディタ側(チェックボックス+
		// 永続+明示値 push)なので、ローカルで切り替えずにコマンド転送する(Ctrl+Z と同じ経路)。
		if (pressed && !_rmbDown && key == Key::G)
		{
			_pendingEditorCommands.push_back(PendingEditorCommand::ToggleEditorIcons);
			return InputReply::Handled();
		}

		// ギズモのモード切替(W/E/R)。RMB フライ中はカメラ移動キーとして扱う(押下時のみ・ドラッグ中は無視)。
		if (pressed && !_rmbDown)
		{
			switch (key)
			{
			case Key::W: TransformGizmo::Get().SetMode(GizmoMode::Translate); break;
			case Key::E: TransformGizmo::Get().SetMode(GizmoMode::Rotate); break;
			case Key::R: TransformGizmo::Get().SetMode(GizmoMode::Scale); break;
			// X = 軸空間(World/Local)トグル。即時反映(ラウンドトリップ無し)。エディタへの同期は
			// SceneSync の状態 watcher が変化を検出して GizmoStateMsg を送る(双方向 LWW)。
			case Key::X:
				TransformGizmo::Get().SetSpace(TransformGizmo::Get().Space() == GizmoSpace::World
					? GizmoSpace::Local : GizmoSpace::World);
				break;
			default: break;
			}
		}

		switch (key)
		{
		// 矢印キー/PageUp・Down = RMB 不要の単独ナビ(↑↓=前後、←→=左右、Page=上下。Shift で高速)
		case Key::UpArrow: _arrowForward = pressed; break;
		case Key::DownArrow: _arrowBack = pressed; break;
		case Key::LeftArrow: _arrowLeft = pressed; break;
		case Key::RightArrow: _arrowRight = pressed; break;
		case Key::PageUp: _pageUp = pressed; break;
		case Key::PageDown: _pageDown = pressed; break;
		case Key::W: _moveForward = pressed; break;
		case Key::S: _moveBack = pressed; break;
		case Key::A: _moveLeft = pressed; break;
		case Key::D: _moveRight = pressed; break;
		case Key::E: _moveUp = pressed; break;
		case Key::Q: _moveDown = pressed; break;
		case Key::LeftShift:
		case Key::RightShift: _fast = pressed; break;
		case Key::LeftCtrl:
		case Key::RightCtrl:
			_ctrlDown = pressed;              // ピック修飾(トグル選択)用に状態だけ追跡し、
			return InputReply::Unhandled();   // キー自体は消費しない(ショートカット等へ流す)
		default: return InputReply::Unhandled(); // ナビ以外のキーは消費しない
		}
		return InputReply::Handled();
	}

	InputReply EditorViewportClient::OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton button, bool pressed,
		KeyModifier modifiers)
	{
		// 修飾はイベント同梱の modifiers を使う(OnKey の自前追跡はビューポートがフォーカスを
		// 持たない間の Alt 押下を取りこぼし、オービットが「空クリック=選択解除」に化ける)。
		const bool altDown{ EnumContainsFlags(modifiers, KeyModifier::Alt) };

		// ボタン状態を先に更新する(以降の早期 return で取りこぼさない)。
		switch (button)
		{
		case MouseButton::Left: _lmbDown = pressed; break;
		case MouseButton::Middle: _mmbDown = pressed; break;
		case MouseButton::Right: _rmbDown = pressed; break;
		default: break;
		}
		if (pressed)
		{
			// ドラッグ用モディファイアは押下時点で確定(ドラッグ途中に Alt を離しても挙動が化けない)。
			_dragAlt = altDown;
		}

		// 素の LMB はギズモが優先(ホバー中のみ受理)。Alt+LMB(オービット)等のカメラ操作は従来通り。
		if (button == MouseButton::Left)
		{
			if (pressed && !altDown && !_rmbDown && !_mmbDown)
			{
				if (TransformGizmo::Get().BeginPress())
				{
					_gizmoDragging = true;
					return InputReply::Handled(); // カメラのドラッグ状態にしない
				}
				// ギズモが取らなかった素の押下 = クリック候補。ここでは確定せず、release 時に
				// ドラッグ閾値内に留まっていた場合のみピックにする(ドラッグ操作と原理的に競合させない)。
				_clickPending = true;
				_clickStartX = _lastMouseX; // HAL はボタンの前に move を届けるので直近ホバー位置が最新
				_clickStartY = _lastMouseY;
				_clickModifiers = static_cast<uint8_t>(
					(EnumContainsFlags(modifiers, KeyModifier::Ctrl) ? 0x1 : 0x0) |
					(EnumContainsFlags(modifiers, KeyModifier::Shift) ? 0x2 : 0x0));
			}
			else if (pressed)
			{
				_clickPending = false; // Alt+LMB(オービット)や複数ボタン押下はクリックではない
			}
			if (!pressed)
			{
				if (_gizmoDragging)
				{
					TransformGizmo::Get().EndPress();
					_gizmoDragging = false;
				}
				else if (_clickPending)
				{
					// 閾値内で離された = クリック確定 → ピック要求(座標は押下位置)。
					_hasPendingPick = true;
					_pendingPickX = _clickStartX > 0.0f ? static_cast<uint32_t>(_clickStartX) : 0u;
					_pendingPickY = _clickStartY > 0.0f ? static_cast<uint32_t>(_clickStartY) : 0u;
					_pendingPickModifiers = _clickModifiers;
				}
				_clickPending = false;
			}
		}
		else if (pressed)
		{
			_clickPending = false; // LMB 押下中に他ボタン = クリックではない
		}

		if (!_lmbDown && !_mmbDown && !_rmbDown)
		{
			_haveLastMouse = false;
			_dragAlt = false;
		}
		return InputReply::Handled(); // viewport がマウスボタンを消費(ドラッグ捕捉の起点)
	}

	InputReply EditorViewportClient::OnMouseMove(PlatformBaseWindow& window, float x, float y)
	{
		// ギズモドラッグ中はポインタだけ更新して消費(カメラを動かさない)。
		if (_gizmoDragging)
		{
			TransformGizmo::Get().SetPointer(x, y);
			_lastMouseX = x;
			_lastMouseY = y;
			return InputReply::Handled();
		}

		// クリック候補はドラッグ閾値(物理 px・DPI 追従)を超えたら取り消す = ドラッグはピックにしない。
		if (_clickPending)
		{
			const float threshold{ kClickDragThresholdPx * window.GetDpiScale() };
			const float cx{ x - _clickStartX };
			const float cy{ y - _clickStartY };
			if (cx * cx + cy * cy > threshold * threshold)
			{
				_clickPending = false;
			}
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
			if (_dragAlt && _lmbDown) { Orbit(dx, dy); }                                  // Maya/UE: Alt+LMB タンブル
			else if (_dragAlt && _mmbDown) { Pan(dx, dy); }                               // Maya: Alt+MMB トラック
			else if (_dragAlt && _rmbDown) { Dolly(-dx * _focusDistance * kDollyDragFactor); } // Maya: Alt+RMB ドリー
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
		// ホイール = 視線方向への前進。注視点で頭打ちにせず、その先へも貫ける(Dolly と違い移動量を
		// クランプしない)。速度は「近くを見るほど遅く/遠いほど速い」よう focusDistance に比例させるが、
		// 近接/貫通後に動けなくならないよう基準距離に下限(kMinWheelReference)を設ける。
		const float reference{ _focusDistance > kMinWheelReference ? _focusDistance : kMinWheelReference };
		const float amount{ deltaY * reference * kWheelFactor }; // ホイール上=前進(ズームイン)
		_camera.position += _camera.Forward() * amount;
		// オービット/パンのピボット(focusDistance)は前方に維持: 進んだ分だけ詰め、下限でクランプする。
		const float newFocus{ _focusDistance - amount };
		_focusDistance = (newFocus < kMinFocusDistance) ? kMinFocusDistance : newFocus;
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

	void EditorViewportClient::ApplyGamepad(float deltaSeconds, Vector3f& move, bool& fast)
	{
		if (_input == nullptr)
		{
			return;
		}

		// アクション値を読むだけ(デバイス/ポーリングは EngineLoop 側)。アナログのまま加算。
		move += _camera.Forward() * _input->GetActionValue(kActionPadMoveForward).x;
		move += _camera.Right() * _input->GetActionValue(kActionPadMoveRight).x;
		move += Vector3f{ 0.0f, 1.0f, 0.0f } * _input->GetActionValue(kActionPadMoveUp).x;
		if (_input->GetActionValue(kActionPadFast).AsBool())
		{
			fast = true;
		}

		// 右スティック=視点(レート制。スティック上=見上げ)。
		const float lookYaw{ _input->GetActionValue(kActionPadLookYaw).x };
		const float lookPitch{ _input->GetActionValue(kActionPadLookPitch).x };
		if (lookYaw != 0.0f || lookPitch != 0.0f)
		{
			_yaw -= lookYaw * kPadLookRate * deltaSeconds;
			_pitch += lookPitch * kPadLookRate * deltaSeconds;
			if (_pitch > kPitchLimit) { _pitch = kPitchLimit; }
			else if (_pitch < -kPitchLimit) { _pitch = -kPitchLimit; }
			ApplyRotation();
		}
	}

	void EditorViewportClient::Update(float deltaSeconds)
	{
		Vector3f move{ 0.0f, 0.0f, 0.0f };
		if (_rmbDown && !_dragAlt) // UE フライ: WASD/E/Q は RMB 押下中(Alt なし)のみ
		{
			if (_moveForward) { move += _camera.Forward(); }
			if (_moveBack) { move -= _camera.Forward(); }
			if (_moveRight) { move += _camera.Right(); }
			if (_moveLeft) { move -= _camera.Right(); }
			if (_moveUp) { move += Vector3f{ 0.0f, 1.0f, 0.0f }; }
			if (_moveDown) { move -= Vector3f{ 0.0f, 1.0f, 0.0f }; }
		}

		// 矢印キー/PageUp・Down とゲームパッドは RMB 不要の単独ナビ。
		if (_arrowForward) { move += _camera.Forward(); }
		if (_arrowBack) { move -= _camera.Forward(); }
		if (_arrowRight) { move += _camera.Right(); }
		if (_arrowLeft) { move -= _camera.Right(); }
		if (_pageUp) { move += Vector3f{ 0.0f, 1.0f, 0.0f }; }
		if (_pageDown) { move -= Vector3f{ 0.0f, 1.0f, 0.0f }; }

		bool fast{ _fast };
		ApplyGamepad(deltaSeconds, move, fast);

		const float speed{ (fast ? kFastSpeed : kBaseSpeed) * deltaSeconds };
		_camera.position += move * speed;
	}

	void EditorViewportClient::SetCameraPose(const Vector3f& position, float yawRadians, float pitchRadians, float fovYRadians)
	{
		_camera.position = position;
		_yaw = yawRadians;
		_pitch = (pitchRadians > kPitchLimit) ? kPitchLimit : ((pitchRadians < -kPitchLimit) ? -kPitchLimit : pitchRadians);
		if (fovYRadians > 0.0f)
		{
			_camera.fovYRadians = fovYRadians;
		}
		ApplyRotation(); // _yaw/_pitch → _camera.rotation(以降のマウス操作と整合)
	}

	bool EditorViewportClient::GetCameraPose(Vector3f& outPosition, float& outYawRadians,
		float& outPitchRadians, float& outFovYRadians) const
	{
		outPosition = _camera.position;
		outYawRadians = _yaw;
		outPitchRadians = _pitch;
		outFovYRadians = _camera.fovYRadians;
		return true;
	}

	bool EditorViewportClient::TryConsumePendingFrameSelected()
	{
		if (!_hasPendingFrameSelected)
		{
			return false;
		}
		_hasPendingFrameSelected = false;
		return true;
	}

	void EditorViewportClient::FocusOn(const Vector3f& center, float distance)
	{
		// 視線方向はそのまま、注視点 center から distance だけ後ろへ下がった位置へ。
		// focusDistance も更新するので、以降のオービット/パン/ドリーが center を軸に回る。
		_focusDistance = (distance < kMinFocusDistance) ? kMinFocusDistance : distance;
		_camera.position = center - _camera.Forward() * _focusDistance;
	}

	IViewportClient::PendingEditorCommand EditorViewportClient::TryConsumePendingEditorCommand()
	{
		if (_pendingEditorCommands.empty())
		{
			return PendingEditorCommand::None;
		}
		const PendingEditorCommand command{ _pendingEditorCommands.front() };
		_pendingEditorCommands.erase(_pendingEditorCommands.begin());
		return command;
	}

	bool EditorViewportClient::TryConsumePendingPick(uint32_t& outX, uint32_t& outY, uint8_t& outModifiers)
	{
		if (!_hasPendingPick)
		{
			return false;
		}
		_hasPendingPick = false;
		outX = _pendingPickX;
		outY = _pendingPickY;
		outModifiers = _pendingPickModifiers;
		return true;
	}

	std::unique_ptr<IViewportClient> CreateEditorViewportClient()
	{
		return std::make_unique<EditorViewportClient>();
	}
}
