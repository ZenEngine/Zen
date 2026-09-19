#include <ZnInput/InputSettings.h>
#include <ZnInput/InputMappingSet.h>
#include <ZnInput/KeyboardMouseBridge.h>
#include <ZnInput/PlayerInput.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnInput/InputSystem.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>

#include <gtest/gtest.h>
#include <iterator>

namespace
{
	using namespace zen;
	using namespace zen::input;

	// リスナー呼び出しに渡すだけの窓(入力橋渡しは窓の中身を見ない)。
	class FakeWindow final : public PlatformBaseWindow
	{
	public:
		void Show() override {}
		void Hide() override {}
		void* GetWindowHandle() const noexcept override { return nullptr; }
		void GetClientSize(uint32_t& outWidth, uint32_t& outHeight) const override { outWidth = 1; outHeight = 1; }
		float GetDpiScale() const override { return 1.0f; }
		void SetCursorShape(CursorShape) override {}
	};

	InputBindingDesc MakeBinding(const char8_t* action, const char8_t* control, const float scale = 1.0f,
		const bool swizzle = false, const TriggerKind trigger = TriggerKind::Down, const float threshold = 0.0f)
	{
		InputBindingDesc binding{};
		binding.actionName = action;
		EXPECT_TRUE(ParseControlId(control, binding.control)) << reinterpret_cast<const char*>(control);
		binding.valueScale = InputActionValue::Axis1D(scale);
		if (swizzle)
		{
			binding.modifiers.push_back(InputModifierDesc{ .kind = ModifierKind::SwizzleYX });
		}
		binding.triggers.push_back(InputTriggerDesc{ .kind = trigger, .actuationThreshold = threshold });
		return binding;
	}

	// アセット cook 相当の定義を手組みする(Gameplay: Move=WASD+LeftX / Jump=Space、Menu: Pause=Escape)。
	InputSettings MakeSampleSettings()
	{
		InputSettings settings{};
		settings.actions.push_back(InputActionDesc{ .name = u8"Move", .valueType = InputActionValueType::Axis2D });
		settings.actions.push_back(InputActionDesc{ .name = u8"Jump", .valueType = InputActionValueType::Bool });
		settings.actions.push_back(InputActionDesc{ .name = u8"Pause", .valueType = InputActionValueType::Bool });

		InputContextDesc gameplay{};
		gameplay.name = u8"Gameplay";
		gameplay.id = Guid{ 0x1111u, 0x2222u };
		gameplay.bindings.push_back(MakeBinding(u8"Move", u8"Key.W", 1.0f, true));
		gameplay.bindings.push_back(MakeBinding(u8"Move", u8"Key.D", 1.0f));
		gameplay.bindings.push_back(MakeBinding(u8"Move", u8"GamepadAxis.LeftX", 1.0f));
		gameplay.bindings.push_back(MakeBinding(u8"Jump", u8"Key.Space", 1.0f, false, TriggerKind::Pressed, 0.5f));
		settings.contexts.push_back(std::move(gameplay));

		InputContextDesc menu{};
		menu.name = u8"Menu";
		menu.id = Guid{ 0x3333u, 0x4444u };
		menu.priority = 100;
		menu.bindings.push_back(MakeBinding(u8"Pause", u8"Key.Escape", 1.0f, false, TriggerKind::Down, 0.5f));
		menu.bindings.push_back(MakeBinding(u8"Pause", u8"Gamepad.Start", 1.0f, false, TriggerKind::Down, 0.5f));
		settings.contexts.push_back(std::move(menu));
		return settings;
	}

	void AddAll(InputMappingSet& set, const InputSettings& settings, const bool activeByDefault)
	{
		const Span<const InputActionDesc> actions{ settings.actions.data(), settings.actions.size() };
		for (const InputContextDesc& context : settings.contexts)
		{
			set.AddContext(context, actions, activeByDefault);
		}
	}
}

TEST(InputSettingsTest, ParseControlIdCoversEveryDevice)
{
	ControlId control{};
	ASSERT_TRUE(ParseControlId(u8"Key.W", control));
	EXPECT_EQ(control, ControlId::FromKey(Key::W));
	ASSERT_TRUE(ParseControlId(u8"key.leftshift", control)); // 大文字小文字非依存
	EXPECT_EQ(control, ControlId::FromKey(Key::LeftShift));
	ASSERT_TRUE(ParseControlId(u8"Mouse.Right", control));
	EXPECT_EQ(control, ControlId::FromMouseButton(MouseButton::Right));
	ASSERT_TRUE(ParseControlId(u8"MouseAxis.WheelY", control));
	EXPECT_EQ(control, ControlId::FromMouseAxis(MouseAxis::WheelY));
	ASSERT_TRUE(ParseControlId(u8"Gamepad.Start@2", control));
	EXPECT_EQ(control, ControlId::FromGamepadButton(GamepadButton::Start, 2));
	ASSERT_TRUE(ParseControlId(u8"GamepadAxis.RightY", control));
	EXPECT_EQ(control, ControlId::FromGamepadAxis(GamepadAxis::RightY));

	EXPECT_FALSE(ParseControlId(u8"Key.NoSuchKey", control));
	EXPECT_FALSE(ParseControlId(u8"Joystick.A", control));
	EXPECT_FALSE(ParseControlId(u8"Key", control));
	EXPECT_FALSE(ParseControlId(u8"Gamepad.Start@x", control));
}

TEST(InputMappingSetTest, AddContextRegistersActionsAndTogglesByNameOrId)
{
	const InputSettings settings{ MakeSampleSettings() };
	InputSystem input{};
	InputMappingSet set{};
	set.Bind(input);
	AddAll(set, settings, /*activeByDefault*/ false);
	EXPECT_EQ(set.ContextCount(), 2u);
	EXPECT_EQ(set.ActiveContextCount(), 0u); // AddContext は積まない

	// 積む前はバインドが効かない(アクション自体は登録済み)。
	input.SetControlValue(ControlId::FromKey(Key::W), InputActionValue::Bool(true));
	input.Tick(1.0f / 60.0f);
	ASSERT_NE(input.FindActionState(u8"Move"), nullptr);
	EXPECT_FALSE(input.FindActionState(u8"Move")->active);

	EXPECT_TRUE(set.SetContextActive(Guid{ 0x1111u, 0x2222u }, true)); // id 指定
	EXPECT_TRUE(set.IsContextActive(u8"Gameplay"));
	EXPECT_FALSE(set.IsContextActive(u8"Menu"));
	input.SetControlValue(ControlId::FromKey(Key::D), InputActionValue::Bool(true));
	input.Tick(1.0f / 60.0f);
	const InputActionValue move{ input.GetActionValue(u8"Move") };
	EXPECT_FLOAT_EQ(move.x, 1.0f); // D
	EXPECT_FLOAT_EQ(move.y, 1.0f); // W(SwizzleYX)

	EXPECT_TRUE(set.SetContextActive(u8"Menu", true)); // 名前指定
	EXPECT_TRUE(set.SetContextActive(u8"Menu", true)); // 冪等
	EXPECT_EQ(set.ActiveContextCount(), 2u);
	input.SetControlValue(ControlId::FromKey(Key::Escape), InputActionValue::Bool(true));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Pause"), InputTriggerEvent::Started);

	EXPECT_FALSE(set.SetContextActive(u8"NoSuchContext", true));
	EXPECT_FALSE(set.SetContextActive(Guid{ 9u, 9u }, true));

	// RemoveContext で降ろして取り除く。無い id は false。
	EXPECT_TRUE(set.RemoveContext(Guid{ 0x3333u, 0x4444u }));
	EXPECT_FALSE(set.RemoveContext(Guid{ 0x3333u, 0x4444u }));
	EXPECT_EQ(set.ContextCount(), 1u);
	input.Tick(1.0f / 60.0f);
	EXPECT_FALSE(input.FindActionState(u8"Pause")->active);

	set.DeactivateAll();
	EXPECT_EQ(set.ActiveContextCount(), 0u);
	input.Tick(1.0f / 60.0f);
	EXPECT_FALSE(input.FindActionState(u8"Move")->active);
}

TEST(InputMappingSetTest, DefaultsSurviveEjectAndScriptContextsDoNot)
{
	// possess/eject の往復: 既定(PlayerInputComponent 由来=activeByDefault)は戻り、C# が積んだものは戻らない。
	const InputSettings settings{ MakeSampleSettings() };
	InputSystem input{};
	InputMappingSet set{};
	set.Bind(input);
	const Span<const InputActionDesc> actions{ settings.actions.data(), settings.actions.size() };
	set.AddContext(settings.contexts[0], actions, /*activeByDefault*/ true);  // Gameplay=既定
	set.AddContext(settings.contexts[1], actions, /*activeByDefault*/ false); // Menu=状態依存
	set.ActivateDefaults();
	EXPECT_TRUE(set.SetContextActive(u8"Menu", true));
	EXPECT_EQ(set.ActiveContextCount(), 2u);

	set.DeactivateAll();   // eject
	set.ActivateDefaults(); // possess
	EXPECT_TRUE(set.IsContextActive(u8"Gameplay"));
	EXPECT_FALSE(set.IsContextActive(u8"Menu"));

	// 同じ id を再 AddContext すると差し替え(積んだ状態は一旦解除)。
	InputContextDesc replaced{ settings.contexts[0] };
	replaced.bindings.clear();
	set.AddContext(replaced, actions, true);
	EXPECT_EQ(set.ContextCount(), 2u);
	EXPECT_FALSE(set.IsContextActive(u8"Gameplay"));
}

TEST(KeyboardMouseBridgeTest, FeedsKeysButtonsAndPerFrameMouseAxes)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Fire", .valueType = InputActionValueType::Bool });
	input.RegisterAction(InputActionDesc{ .name = u8"Forward", .valueType = InputActionValueType::Bool });
	input.RegisterAction(InputActionDesc{ .name = u8"LookX", .valueType = InputActionValueType::Axis1D });
	input.RegisterAction(InputActionDesc{ .name = u8"Wheel", .valueType = InputActionValueType::Axis1D });
	InputMappingContext context{ u8"Test" };
	context.AddBinding(MakeBinding(u8"Fire", u8"Mouse.Left"));
	context.AddBinding(MakeBinding(u8"Forward", u8"Key.W"));
	context.AddBinding(MakeBinding(u8"LookX", u8"MouseAxis.X"));
	context.AddBinding(MakeBinding(u8"Wheel", u8"MouseAxis.WheelY"));
	input.AddMappingContext(context, 0);

	FakeWindow window{};
	KeyboardMouseBridge bridge{};

	// キー/ボタンはこのフレームの変化として記録。イベントは消費しない。
	EXPECT_FALSE(bridge.OnKey(window, Key::W, true).IsHandled());
	EXPECT_FALSE(bridge.OnMouseButton(window, MouseButton::Left, true, KeyModifier::None).IsHandled());
	// マウス軸はフレーム内累積(最初の移動は基準点=デルタ無し)。
	(void)bridge.OnMouseMove(window, 100.0f, 100.0f);
	(void)bridge.OnMouseMove(window, 110.0f, 100.0f);
	(void)bridge.OnMouseMove(window, 115.0f, 100.0f);
	(void)bridge.OnMouseWheel(window, 0.0f, 2.0f);
	bridge.ApplyTo(input);
	bridge.EndFrame();
	input.Tick(1.0f / 60.0f);
	EXPECT_TRUE(input.FindActionState(u8"Forward")->active);
	EXPECT_TRUE(input.FindActionState(u8"Fire")->active);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"LookX").x, 15.0f);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"Wheel").x, 2.0f);

	// 次フレームは移動が無ければ軸は 0 に戻る(状態ではなく量)。押下は保持。
	bridge.ApplyTo(input);
	bridge.EndFrame();
	input.Tick(1.0f / 60.0f);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"LookX").x, 0.0f);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"Wheel").x, 0.0f);
	EXPECT_TRUE(input.FindActionState(u8"Forward")->active);

	// フォーカス喪失で押下を全て離す(key-up 取りこぼし対策)。離しは次の ApplyTo で配られる。
	bridge.OnFocusChanged(window, false);
	bridge.ApplyTo(input);
	bridge.EndFrame();
	input.Tick(1.0f / 60.0f);
	EXPECT_FALSE(input.FindActionState(u8"Forward")->active);
	EXPECT_FALSE(input.FindActionState(u8"Fire")->active);
}

TEST(PlayerInputTest, DevicesAndContextsAreScopedPerPlayer)
{
	const InputSettings settings{ MakeSampleSettings() };

	// プレイヤー 0 = キーボード+物理パッド 0、プレイヤー 1 = 物理パッド 2 のみ(ローカル 0 として読む)。
	PlayerInputRegistry registry{};
	ASSERT_EQ(registry.Add(PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 }), 0);
	ASSERT_EQ(registry.Add(PlayerInputDesc{ .keyboardMouse = false, .gamepadMask = 0x04 }), 1);
	PlayerInput& player0{ *registry.Get(0) };
	PlayerInput& player1{ *registry.Get(1) };
	EXPECT_EQ(registry.Get(2), nullptr);
	const Span<const InputActionDesc> actions{ settings.actions.data(), settings.actions.size() };
	player0.Mappings().AddContext(settings.contexts[0], actions, true);
	player1.Mappings().AddContext(settings.contexts[0], actions, true);
	player1.Mappings().AddContext(settings.contexts[1], actions, false);
	player0.Mappings().ActivateDefaults();
	player1.Mappings().ActivateDefaults();

	FakeWindow window{};
	KeyboardMouseBridge keyboard{};
	(void)keyboard.OnKey(window, Key::D, true);
	GamepadState pads[4]{};
	pads[0].connected = true;
	pads[0].axes[static_cast<size_t>(GamepadAxis::LeftX)] = -0.5f;
	pads[2].connected = true;
	pads[2].axes[static_cast<size_t>(GamepadAxis::LeftX)] = 0.75f;
	pads[2].buttons[static_cast<size_t>(GamepadButton::Start)] = true;

	const Span<const GamepadState> padSpan{ pads, std::size(pads) };
	player0.Tick(1.0f / 60.0f, &keyboard, padSpan);
	player1.Tick(1.0f / 60.0f, &keyboard, padSpan);
	keyboard.EndFrame();

	// P0: キー D(+1) と パッド 0 の LeftX(-0.5) が加算される。キーボードは P1 には届かない。
	EXPECT_FLOAT_EQ(player0.System().GetActionValue(u8"Move").x, 0.5f);
	EXPECT_FLOAT_EQ(player1.System().GetActionValue(u8"Move").x, 0.75f);

	// コンテキストはプレイヤー単位: P1 だけ Menu を積むと P1 だけ Pause が効く。
	EXPECT_TRUE(player1.Mappings().SetContextActive(u8"Menu", true));
	player0.Tick(1.0f / 60.0f, &keyboard, padSpan);
	player1.Tick(1.0f / 60.0f, &keyboard, padSpan);
	keyboard.EndFrame();
	EXPECT_FALSE(player0.System().FindActionState(u8"Pause")->active); // P0 は Menu を積んでいない
	EXPECT_TRUE(player1.System().FindActionState(u8"Pause")->active);

	// 割り当てを外すと次フレームでローカルパッドは未接続として書かれ、値が残らない。
	player1.SetDesc(PlayerInputDesc{ .keyboardMouse = false, .gamepadMask = 0x00 });
	player1.Tick(1.0f / 60.0f, &keyboard, padSpan);
	EXPECT_FLOAT_EQ(player1.System().GetActionValue(u8"Move").x, 0.0f);
}
