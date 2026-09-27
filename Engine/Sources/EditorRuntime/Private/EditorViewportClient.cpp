#include <ZnInput/InputTypes.h>
#include <ZnEditorRuntime/EditorViewportClient.h>
#include <ZnEditorRuntime/EditorCameraSpeed.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderCore/ViewAxesWidget.h> // 右上の座標軸ナビ(レイアウト/ヒット/ホバー共有)
#include <ZnInput/InputSystem.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Console/Console.h>
#include <cmath>

namespace zen
{
	namespace
	{
		constexpr float kLookSensitivity{ 0.0035f };  // ピクセルあたりのラジアン(look/orbit)
		constexpr float kPitchLimit{ 1.5f };          // ±約86度
		// フライ(WASD/矢印/パッド)の速度はカメラ速度段階(camera.speed 1..8)で決める。オービット/パン/ドリー/
		// ホイールが注視距離に比例するのに対し、フライだけは固定速度(UE のカメラ速度スライダと同じ規則)。
		// 段階 4 = 4 m/s を基準に 1 段ごと 2 倍(0.5 〜 64 m/s)。Shift(+パッド LB)は一律 ×4。
		constexpr float kFlySpeedByLevel[kCameraSpeedLevelMax]{ 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 32.0f, 64.0f };
		constexpr float kFastMultiplier{ 4.0f };
		constexpr float kPanFactor{ 0.0015f };        // パン量 = dpx * focusDistance * これ
		constexpr float kDollyDragFactor{ 0.005f };   // Alt+RMB ドラッグの dolly 量 = dpx * focusDistance * これ
		constexpr float kWheelFactor{ 0.15f };        // ホイール1ノッチの前進量 = 基準距離 * これ
		constexpr float kMinWheelReference{ 1.0f };   // ホイール速度の基準距離の下限(近接/貫通後も動けるように)
		constexpr float kMinFocusDistance{ 0.05f };
		// ズームアウト上限(100km)。fp32 絶対ワールド座標の精度維持が目的: これ以上引くと
		// カメラ座標の ULP が cm 級を超え、レイ復元・グリッド位相・深度再投影が壊れ始める。
		constexpr float kMaxFocusDistance{ 1.0e5f };
		constexpr float kClickDragThresholdPx{ 4.0f }; // これ(×DPI)を超えて動いたらクリックではなくドラッグ
		constexpr float kAxisSnapSeconds{ 0.18f };  // 座標軸ナビのクリック → 軸視への補間時間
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

		// カメラ速度段階の真実(全エディタビューポート共通)。エディタのスライダは console command で
		// これを書き、RMB+ホイールも同じ変数を動かす。範囲外の値は読み側でクランプする。
		CVarInt g_cvarCameraSpeed{ u8"camera.speed", kCameraSpeedLevelDefault,
			u8"エディタカメラのフライ(WASD/矢印/パッド)速度段階 1..8(4 = 4 m/s、1 段で 2 倍)。RMB+ホイールでも変更" };
	}

	uint8_t GetCameraSpeedLevel() noexcept
	{
		const int32_t level{ g_cvarCameraSpeed.Get() };
		return static_cast<uint8_t>(level < kCameraSpeedLevelMin ? kCameraSpeedLevelMin
			: level > kCameraSpeedLevelMax ? kCameraSpeedLevelMax : level);
	}

	void SetCameraSpeedLevel(const uint8_t level)
	{
		const uint8_t clamped{ level < kCameraSpeedLevelMin ? kCameraSpeedLevelMin
			: level > kCameraSpeedLevelMax ? kCameraSpeedLevelMax : level };
		if (clamped != GetCameraSpeedLevel())
		{
			g_cvarCameraSpeed.Set(clamped);
		}
	}

	EditorViewportClient::EditorViewportClient() = default;

	EditorViewportClient::~EditorViewportClient()
	{
		if (_input != nullptr && _padContext != nullptr)
		{
			_input->RemoveMappingContext(*_padContext);
		}
		SetViewAxesHover(_viewportId.raw, kViewAxesHitNone); // 共有ストアへ stale なホバーを残さない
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

	void EditorViewportClient::SetInputActive(const bool active)
	{
		// パッドのマッピングコンテキストは配送対象に載っている間だけ積む(外れている間=実行モード中は
		// ゲーム側のアクションとスティックを取り合わない)。AddMappingContext は同一コンテキストの再登録を吸収する。
		if (_input != nullptr && _padContext != nullptr)
		{
			if (active)
			{
				_input->AddMappingContext(*_padContext, 0);
			}
			else
			{
				_input->RemoveMappingContext(*_padContext);
			}
		}
		if (!active)
		{
			// 押下中/ドラッグ中の状態を落とす(外れた後は key-up/button-up が届かないため、戻ったときに
			// 「押しっぱなし」や「ドラッグ継続」で始まらないようにする)。視点(カメラ)はそのまま保つ。
			_moveForward = _moveBack = _moveLeft = _moveRight = _moveUp = _moveDown = false;
			_arrowForward = _arrowBack = _arrowLeft = _arrowRight = _pageUp = _pageDown = false;
			_fast = _ctrlDown = _dragAlt = false;
			_gizmoDragging = _lmbDown = _mmbDown = _rmbDown = false;
			_haveLastMouse = false;
			_clickPending = false;
			_hasPendingPick = false;
			_viewAxesPressed = _viewAxesOrbiting = false;
			_snapActive = false;
			_pendingEditorCommands.clear();
			ClearViewAxesHover();
		}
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

		// End = 選択を床へスナップ(直下の地形/メッシュ上面へ落とす)。F と同じく要求を積むだけで、
		// 接地計算と書き戻し(Undo 用の Begin/Commit 送信)はブリッジ側(SceneSync)が行う。
		if (pressed && !_rmbDown && key == Key::End)
		{
			_hasPendingSnapToFloor = true;
			return InputReply::Handled();
		}

		// G = 開発アイコン(ビルボード)の表示トグル。表示状態の真実はエディタ側(チェックボックス+
		// 永続+明示値 push)なので、ローカルで切り替えずにコマンド転送する(Ctrl+Z と同じ経路)。
		if (pressed && !_rmbDown && key == Key::G)
		{
			_pendingEditorCommands.push_back(PendingEditorCommand::ToggleEditorIcons);
			return InputReply::Handled();
		}

		// Delete = 選択エンティティの削除。選択もモデルもエディタ側が真実(Undo 可の経路)なので、
		// ローカルでは消さずコマンドを転送する(Ctrl+Z と同じ経路)。RMB フライ中は無視。
		if (pressed && !_rmbDown && key == Key::Delete)
		{
			_pendingEditorCommands.push_back(PendingEditorCommand::DeleteSelection);
			return InputReply::Handled();
		}

		// [ / ] = 地形ブラシの半径(ツール捕捉中のみ)。ブラシ状態の真実はエディタ側なのでコマンド転送する。
		if (pressed && !_rmbDown && _toolCapture && (key == Key::LeftBracket || key == Key::RightBracket))
		{
			_pendingEditorCommands.push_back(key == Key::LeftBracket
				? PendingEditorCommand::TerrainBrushSmaller : PendingEditorCommand::TerrainBrushLarger);
			return InputReply::Handled();
		}

		// ギズモのモード切替(Q/W/E/R)。RMB フライ中はカメラ移動キーとして扱う(押下時のみ・ドラッグ中は無視)。
		if (pressed && !_rmbDown)
		{
			switch (key)
			{
			case Key::Q: TransformGizmo::Get().SetMode(GizmoMode::Select); break;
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
			// 右上の座標軸ナビが最優先(最前面に描かれるオーバーレイ。ギズモ/ピックと領域は重ならない)。
			// クリック=軸スナップ / ドラッグ=オービット。確定は release 時(ドラッグ閾値で判別)。
			if (pressed && !altDown && !_rmbDown && !_mmbDown && _viewAxesHover != kViewAxesHitNone)
			{
				_viewAxesPressed = true;
				_viewAxesOrbiting = false;
				_viewAxesPressX = _lastMouseX;
				_viewAxesPressY = _lastMouseY;
				_snapActive = false; // 補間中の再操作は中断
				return InputReply::Handled();
			}
			if (!pressed && _viewAxesPressed)
			{
				if (!_viewAxesOrbiting && _viewAxesHover >= 0 && _viewAxesHover <= 5)
				{
					StartAxisSnap(static_cast<uint8_t>(_viewAxesHover)); // 閾値内で離した=軸クリック
				}
				_viewAxesPressed = false;
				_viewAxesOrbiting = false;
				_haveLastMouse = false;
				return InputReply::Handled();
			}
			if (pressed && !altDown && !_rmbDown && !_mmbDown && _toolCapture)
			{
				// ツール捕捉(地形ブラシ): ギズモ/クリックピックへ渡さずドラッグとして追跡する。
				_toolDragging = true;
				_clickPending = false;
				return InputReply::Handled();
			}
			if (!pressed && _toolDragging)
			{
				_toolDragging = false;
				_haveLastMouse = false;
				return InputReply::Handled();
			}
			if (pressed && !altDown && !_rmbDown && !_mmbDown)
			{
				// ギズモは担当 view(フォーカスペイン)でのみ掴める。非フォーカスペインへの初回クリックは
				// 前ペインの stale なホバーで誤捕捉しない(0 = 制限なし=単一 viewport 互換)。
				TransformGizmo& gizmo{ TransformGizmo::Get() };
				const bool gizmoOwnsView{ gizmo.ActiveViewId() == 0 || gizmo.ActiveViewId() == _viewportId.raw };
				if (gizmoOwnsView && gizmo.BeginPress())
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

	void EditorViewportClient::SetToolCapture(const bool capture)
	{
		_toolCapture = capture;
		if (!capture)
		{
			_toolDragging = false;
		}
	}

	bool EditorViewportClient::GetToolPointer(float& outX, float& outY, bool& outDragging) const
	{
		outX = _lastMouseX;
		outY = _lastMouseY;
		outDragging = _toolDragging;
		return true;
	}

	InputReply EditorViewportClient::OnMouseMove(PlatformBaseWindow& window, float x, float y)
	{
		// ツール捕捉中のドラッグ: ポインタだけ更新して消費(カメラを動かさない)。筆圧は窓が WM_POINTER から読んだ値。
		_toolPressure = window.GetPenPressure();
		if (_toolDragging)
		{
			_lastMouseX = x;
			_lastMouseY = y;
			return InputReply::Handled();
		}
		// ギズモドラッグ中はポインタだけ更新して消費(カメラを動かさない)。
		if (_gizmoDragging)
		{
			TransformGizmo::Get().SetPointer(x, y);
			_lastMouseX = x;
			_lastMouseY = y;
			return InputReply::Handled();
		}

		// 座標軸ナビの押下中: 閾値を超えたらオービットに確定(以降 release までカメラをタンブル)。
		if (_viewAxesPressed)
		{
			if (!_viewAxesOrbiting)
			{
				const float threshold{ kClickDragThresholdPx * window.GetDpiScale() };
				const float cx{ x - _viewAxesPressX };
				const float cy{ y - _viewAxesPressY };
				if (cx * cx + cy * cy > threshold * threshold)
				{
					_viewAxesOrbiting = true;
				}
			}
			if (_viewAxesOrbiting && _haveLastMouse)
			{
				Orbit(x - _lastMouseX, y - _lastMouseY);
			}
			_haveLastMouse = true;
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
			UpdateViewAxesHover(window, x, y);      // 座標軸ナビのホバー(描画パスの強調と共有)
		}
		else
		{
			ClearViewAxesHover(); // カメラナビ中はウィジェットの強調を消す
		}
		if (anyDrag && _haveLastMouse)
		{
			const float dx{ x - _lastMouseX };
			const float dy{ y - _lastMouseY };
			if (_axisView != 0)
			{
				// 軸固定ビュー(正射影): 回転・ドリーは無し。どのドラッグ操作もパンに割り当てる
				// (UE の正射影ビューポートと同じ。ズームはホイール)。
				if ((_dragAlt && _lmbDown) || _mmbDown || _rmbDown) { Pan(dx, dy); }
			}
			else if (_dragAlt && _lmbDown) { Orbit(dx, dy); }                             // Maya/UE: Alt+LMB タンブル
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
		// RMB フライ中のホイール = カメラ速度段階の増減(UE と同じ。前進はしない)。Alt+RMB(ドリー)中は除く。
		if (_axisView == 0 && _rmbDown && !_dragAlt)
		{
			const int32_t step{ deltaY > 0.0f ? 1 : deltaY < 0.0f ? -1 : 0 };
			if (step != 0)
			{
				const int32_t next{ static_cast<int32_t>(GetCameraSpeedLevel()) + step };
				SetCameraSpeedLevel(static_cast<uint8_t>(next < kCameraSpeedLevelMin ? kCameraSpeedLevelMin
					: next > kCameraSpeedLevelMax ? kCameraSpeedLevelMax : next));
			}
			return InputReply::Handled();
		}
		_snapActive = false; // ホイール(前進)も軸スナップ補間を中断
		// 正射影: ホイール = ズーム(画面半高の増減)。前進してもパースが無いので絵が変わらないため。
		if (_camera.projection == CameraProjection::Orthographic)
		{
			constexpr float kOrthoZoomStep{ 0.12f }; // 1 ノッチで約 ±12%
			constexpr float kMinOrthoHalfHeight{ 0.01f };
			constexpr float kMaxOrthoHalfHeight{ 1.0e5f };
			const float scaled{ _camera.orthoHalfHeight * std::exp(-deltaY * kOrthoZoomStep) };
			_camera.orthoHalfHeight = (scaled < kMinOrthoHalfHeight) ? kMinOrthoHalfHeight
				: (scaled > kMaxOrthoHalfHeight) ? kMaxOrthoHalfHeight : scaled;
			return InputReply::Handled();
		}
		const float reference{ _focusDistance > kMinWheelReference ? _focusDistance : kMinWheelReference };
		float amount{ deltaY * reference * kWheelFactor }; // ホイール上=前進(ズームイン)
		// ズームアウトは上限で頭打ち(移動量も同期して減らす=上限到達後は後退しない)。
		float newFocus{ _focusDistance - amount };
		if (newFocus > kMaxFocusDistance)
		{
			amount = _focusDistance - kMaxFocusDistance;
			newFocus = kMaxFocusDistance;
		}
		_camera.position += _camera.Forward() * amount;
		// オービット/パンのピボット(focusDistance)は前方に維持: 進んだ分だけ詰め、下限でクランプする。
		_focusDistance = (newFocus < kMinFocusDistance) ? kMinFocusDistance : newFocus;
		return InputReply::Handled();
	}

	void EditorViewportClient::SetAxisView(const uint8_t axisView)
	{
		if (_axisView == axisView)
		{
			return;
		}
		_axisView = axisView;
		_snapActive = false;
		if (axisView == 0)
		{
			// 自由透視へ復帰(向きは軸ビューのまま=カメラが飛ばない)。ピッチは操作系の制限内へ戻す。
			_camera.projection = CameraProjection::Perspective;
			_pitch = (_pitch > kPitchLimit) ? kPitchLimit : ((_pitch < -kPitchLimit) ? -kPitchLimit : _pitch);
			ApplyRotation();
			return;
		}
		// 注視点(focusDistance 先)を保ったまま軸向きへ配置し、正射影に切り替える。
		// 初期ズームは透視の見かけに合わせる(halfHeight = distance × tan(fovY/2))。
		const Vector3f pivot{ _camera.position + _camera.Forward() * _focusDistance };
		float yaw{ _yaw };
		float pitch{ 0.0f };
		switch (axisView)
		{
		case 1: pitch = -(Math::Pi * 0.5f); yaw = 0.0f; break; // Top(+Y から見下ろし)
		case 2: pitch = +(Math::Pi * 0.5f); yaw = 0.0f; break; // Bottom
		case 3: yaw = 0.0f; break;                             // Front(+Z から -Z を見る)
		case 4: yaw = Math::Pi; break;                         // Back
		case 5: yaw = -(Math::Pi * 0.5f); break;               // Left(-X から +X を見る)
		case 6: yaw = +(Math::Pi * 0.5f); break;               // Right(+X から -X を見る)
		default: break;
		}
		_yaw = yaw;
		_pitch = pitch;
		ApplyRotation();
		_camera.position = pivot - _camera.Forward() * _focusDistance;
		_camera.orthoHalfHeight = _focusDistance * std::tan(_camera.fovYRadians * 0.5f);
		_camera.projection = CameraProjection::Orthographic;
	}

	void EditorViewportClient::Look(float dx, float dy)
	{
		_snapActive = false; // ユーザーのカメラ操作は軸スナップ補間より優先(中断)
		if (_axisView != 0)
		{
			return; // 軸固定ビュー中は回転しない(パン+ズームのみ=DCC の正射影ビュー)
		}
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
		_snapActive = false;
		// 正射影は距離でスケールしない(画面半高がそのままワールド/px の係数)。
		const float scale{ _camera.projection == CameraProjection::Orthographic
			? _camera.orthoHalfHeight * 2.0f * kPanFactor : _focusDistance * kPanFactor };
		_camera.position -= _camera.Right() * (dx * scale);
		_camera.position += _camera.Up() * (dy * scale); // 画面 y は下向き
	}

	void EditorViewportClient::Dolly(float amount)
	{
		_snapActive = false;
		float newFocus{ _focusDistance - amount };
		if (newFocus < kMinFocusDistance)
		{
			amount = _focusDistance - kMinFocusDistance;
			newFocus = kMinFocusDistance;
		}
		else if (newFocus > kMaxFocusDistance)
		{
			amount = _focusDistance - kMaxFocusDistance;
			newFocus = kMaxFocusDistance;
		}
		_camera.position += _camera.Forward() * amount;
		_focusDistance = newFocus;
	}

	void EditorViewportClient::UpdateViewAxesHover(PlatformBaseWindow& window, const float x, const float y)
	{
		// 軸固定ビュー中は座標軸ナビの操作(クリックスナップ/ドラッグオービット)を受けない
		// (向きの変更はペインのツールバー=視点コンボが唯一の入口。表示自体はパスが描く)。
		if (_axisView != 0)
		{
			ClearViewAxesHover();
			return;
		}
		// viewport 寸法は ViewportClientList の通知値を優先(分割ペイン対応。座標もローカルで届く)。
		// 未通知(プレビュー窓の直結経路)は従来どおり窓クライアント全面とみなす。
		uint32_t width{ _viewportWidth };
		uint32_t height{ _viewportHeight };
		if (width == 0 || height == 0)
		{
			window.GetClientSize(width, height);
		}
		// ワールド軸のビュー空間像 = カメラ回転の逆(共役)× 単位軸(WorldToView 回転部の列と同値)。
		const Quaternion inverseRotation{ _camera.rotation.Conjugated() };
		const Vector3f axisView[3]{
			inverseRotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }),
			inverseRotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }),
			inverseRotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }),
		};
		const ViewAxesLayout layout{ ComputeViewAxesLayout(axisView,
			static_cast<float>(width), static_cast<float>(height)) };
		const int32_t hover{ HitTestViewAxes(layout, x, y) };
		if (hover != _viewAxesHover)
		{
			_viewAxesHover = hover;
			SetViewAxesHover(_viewportId.raw, hover);
		}
	}

	void EditorViewportClient::ClearViewAxesHover()
	{
		if (_viewAxesHover != kViewAxesHitNone)
		{
			_viewAxesHover = kViewAxesHitNone;
			SetViewAxesHover(_viewportId.raw, kViewAxesHitNone);
		}
	}

	void EditorViewportClient::StartAxisSnap(const uint8_t axis)
	{
		// クリックした軸が視点側を向く = カメラ前方はその軸の逆(+X クリック → +X 側から原点方向を見る)。
		const uint32_t direction{ axis % 3u };
		const float sign{ axis < 3u ? 1.0f : -1.0f };
		float targetYaw{ _yaw };
		float targetPitch{ 0.0f };
		if (direction == 0u) // ±X: forward = ∓X
		{
			targetYaw = sign * (Math::Pi * 0.5f);
		}
		else if (direction == 2u) // ±Z: forward = ∓Z
		{
			targetYaw = (sign > 0.0f) ? 0.0f : Math::Pi;
		}
		else // ±Y: 真上/真下からの俯瞰・仰視(yaw は現状維持=画面の向きが不意に回らない)
		{
			targetPitch = -sign * (Math::Pi * 0.5f);
		}
		// yaw は最短経路で補間する(±2π の巻き)。
		const float twoPi{ 2.0f * Math::Pi };
		float deltaYaw{ std::fmod(targetYaw - _yaw, twoPi) };
		if (deltaYaw > Math::Pi) { deltaYaw -= twoPi; }
		else if (deltaYaw < -Math::Pi) { deltaYaw += twoPi; }

		_snapPivot = _camera.position + _camera.Forward() * _focusDistance; // 注視点は維持
		_snapStartYaw = _yaw;
		_snapStartPitch = _pitch;
		_snapTargetYaw = _yaw + deltaYaw;
		_snapTargetPitch = targetPitch;
		_snapTime = 0.0f;
		_snapActive = true;
	}

	void EditorViewportClient::ApplyGamepad(float deltaSeconds, Vector3f& move, bool& fast)
	{
		if (_input == nullptr || _axisView != 0) // 軸固定ビュー中はパッドナビも無効(回転・移動とも)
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
		if (_axisView == 0 && _rmbDown && !_dragAlt) // UE フライ: WASD/E/Q は RMB 押下中(Alt なし)のみ
		{
			if (_moveForward) { move += _camera.Forward(); }
			if (_moveBack) { move -= _camera.Forward(); }
			if (_moveRight) { move += _camera.Right(); }
			if (_moveLeft) { move -= _camera.Right(); }
			if (_moveUp) { move += Vector3f{ 0.0f, 1.0f, 0.0f }; }
			if (_moveDown) { move -= Vector3f{ 0.0f, 1.0f, 0.0f }; }
		}

		// 矢印キー/PageUp・Down とゲームパッドは RMB 不要の単独ナビ(軸固定ビュー中は無効)。
		if (_axisView == 0)
		{
			if (_arrowForward) { move += _camera.Forward(); }
			if (_arrowBack) { move -= _camera.Forward(); }
			if (_arrowRight) { move += _camera.Right(); }
			if (_arrowLeft) { move -= _camera.Right(); }
			if (_pageUp) { move += Vector3f{ 0.0f, 1.0f, 0.0f }; }
			if (_pageDown) { move -= Vector3f{ 0.0f, 1.0f, 0.0f }; }
		}

		bool fast{ _fast };
		ApplyGamepad(deltaSeconds, move, fast);

		const float flySpeed{ kFlySpeedByLevel[GetCameraSpeedLevel() - kCameraSpeedLevelMin] };
		const float speed{ (fast ? flySpeed * kFastMultiplier : flySpeed) * deltaSeconds };
		_camera.position += move * speed;

		// 軸スナップ補間(座標軸ナビのクリック)。移動入力が入ったら中断=ユーザー操作優先。
		if (_snapActive)
		{
			if (Vector3f::Dot(move, move) > 0.0f)
			{
				_snapActive = false;
			}
			else
			{
				_snapTime += deltaSeconds;
				const float t{ _snapTime / kAxisSnapSeconds };
				if (t >= 1.0f)
				{
					_yaw = _snapTargetYaw;
					_pitch = _snapTargetPitch;
					_snapActive = false;
				}
				else
				{
					const float s{ t * t * (3.0f - 2.0f * t) }; // smoothstep
					_yaw = _snapStartYaw + (_snapTargetYaw - _snapStartYaw) * s;
					_pitch = _snapStartPitch + (_snapTargetPitch - _snapStartPitch) * s;
				}
				ApplyRotation();
				_camera.position = _snapPivot - _camera.Forward() * _focusDistance; // 注視点を軸に回す
			}
		}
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

	bool EditorViewportClient::TryConsumePendingSnapSelectionToFloor()
	{
		if (!_hasPendingSnapToFloor)
		{
			return false;
		}
		_hasPendingSnapToFloor = false;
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
		_focusDistance = (distance < kMinFocusDistance) ? kMinFocusDistance
			: (distance > kMaxFocusDistance) ? kMaxFocusDistance : distance;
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
