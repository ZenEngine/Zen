#include <ZnInput/Gamepad.h>
#include <ZnInput/InputTypes.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnInput/InputSystem.h>

#include <cstdint>
#include <cstddef>
#include <gtest/gtest.h>

namespace
{
	using namespace zen;
	using namespace zen::input;

	class FakeGamepadDevice final : public IGamepadDevice
	{
	public:
		bool Poll(const uint8_t deviceIndex, GamepadState& outState) override
		{
			if (deviceIndex != 0)
			{
				outState = {};
				return false;
			}

			outState = state;
			return state.connected;
		}

		GamepadState state{};
	};

	InputBindingDesc MakeBinding(const char8_t* actionName, const ControlId control)
	{
		InputBindingDesc binding{};
		binding.actionName = actionName;
		binding.control = control;
		return binding;
	}
}

TEST(InputSystemTest, PollGamepadDeviceAppliesPolledState)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Confirm", .valueType = InputActionValueType::Bool });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(MakeBinding(u8"Confirm", ControlId::FromGamepadButton(GamepadButton::FaceDown)));
	input.AddMappingContext(gameplay, 0);

	FakeGamepadDevice device{};
	device.state.connected = true;
	device.state.buttons[static_cast<size_t>(GamepadButton::FaceDown)] = true;

	input.PollGamepadDevice(device, 2);
	input.Tick(1.0f / 60.0f);

	EXPECT_EQ(input.GetActionEvent(u8"Confirm"), InputTriggerEvent::Started);
}

TEST(InputSystemTest, DownTriggerReportsStartedOngoingAndCompleted)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Jump", .valueType = InputActionValueType::Bool });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(MakeBinding(u8"Jump", ControlId::FromKey(Key::Space)));
	input.AddMappingContext(gameplay, 0);

	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(true));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Jump"), InputTriggerEvent::Started);
	EXPECT_TRUE(input.GetActionValue(u8"Jump").AsBool());

	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Jump"), InputTriggerEvent::Ongoing);
	EXPECT_TRUE(input.GetActionValue(u8"Jump").AsBool());

	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(false));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Jump"), InputTriggerEvent::Completed);
	EXPECT_FALSE(input.GetActionValue(u8"Jump").AsBool());
}

TEST(InputSystemTest, PressedTriggerOnlyFiresOnRisingEdge)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Fire", .valueType = InputActionValueType::Bool });

	InputBindingDesc binding = MakeBinding(u8"Fire", ControlId::FromMouseButton(MouseButton::Left));
	binding.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Pressed });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(binding);
	input.AddMappingContext(gameplay, 0);

	input.SetControlValue(ControlId::FromMouseButton(MouseButton::Left), InputActionValue::Bool(true));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Fire"), InputTriggerEvent::Triggered);

	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Fire"), InputTriggerEvent::None);

	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Fire"), InputTriggerEvent::None);
}

TEST(InputSystemTest, HigherPriorityContextConsumesControl)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Jump", .valueType = InputActionValueType::Bool });
	input.RegisterAction(InputActionDesc{ .name = u8"Accept", .valueType = InputActionValueType::Bool });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(MakeBinding(u8"Jump", ControlId::FromKey(Key::Space)));

	InputMappingContext menu{ u8"Menu" };
	menu.AddBinding(MakeBinding(u8"Accept", ControlId::FromKey(Key::Space)));

	input.AddMappingContext(gameplay, 0);
	input.AddMappingContext(menu, 100);
	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(true));
	input.Tick(1.0f / 60.0f);

	EXPECT_EQ(input.GetActionEvent(u8"Accept"), InputTriggerEvent::Started);
	EXPECT_EQ(input.GetActionEvent(u8"Jump"), InputTriggerEvent::None);
}

TEST(InputSystemTest, DeadZoneAndNegateModifierFilterAnalogNoise)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"MoveX", .valueType = InputActionValueType::Axis1D });

	InputBindingDesc binding = MakeBinding(u8"MoveX", ControlId::FromGamepadAxis(GamepadAxis::LeftX));
	binding.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Down, .actuationThreshold = 0.01f });
	binding.modifiers.push_back(InputModifierDesc{ .kind = ModifierKind::DeadZone, .parameter0 = 0.25f });
	binding.modifiers.push_back(InputModifierDesc{ .kind = ModifierKind::NegateX });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(binding);
	input.AddMappingContext(gameplay, 0);

	input.SetControlValue(ControlId::FromGamepadAxis(GamepadAxis::LeftX), InputActionValue::Axis1D(0.1f));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"MoveX"), InputTriggerEvent::None);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"MoveX").Axis1D(), 0.0f);

	input.SetControlValue(ControlId::FromGamepadAxis(GamepadAxis::LeftX), InputActionValue::Axis1D(0.5f));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"MoveX"), InputTriggerEvent::Started);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"MoveX").Axis1D(), -0.5f);
}

TEST(InputSystemTest, GamepadStateUpdatesButtonAndAxisControls)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Confirm", .valueType = InputActionValueType::Bool });
	input.RegisterAction(InputActionDesc{ .name = u8"AimX", .valueType = InputActionValueType::Axis1D });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(MakeBinding(u8"Confirm", ControlId::FromGamepadButton(GamepadButton::FaceDown)));

	InputBindingDesc axisBinding = MakeBinding(u8"AimX", ControlId::FromGamepadAxis(GamepadAxis::RightX));
	axisBinding.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Down, .actuationThreshold = 0.01f });
	gameplay.AddBinding(axisBinding);
	input.AddMappingContext(gameplay, 0);

	GamepadState state{};
	state.connected = true;
	state.buttons[static_cast<size_t>(GamepadButton::FaceDown)] = true;
	state.axes[static_cast<size_t>(GamepadAxis::RightX)] = 0.75f;

	input.SetGamepadState(0, state);
	input.Tick(1.0f / 60.0f);

	EXPECT_EQ(input.GetActionEvent(u8"Confirm"), InputTriggerEvent::Started);
	EXPECT_EQ(input.GetActionEvent(u8"AimX"), InputTriggerEvent::Started);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"AimX").Axis1D(), 0.75f);
}

TEST(InputSystemTest, HoldTriggerFiresAfterDurationAndCompletes)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Charge", .valueType = InputActionValueType::Bool });

	InputBindingDesc binding = MakeBinding(u8"Charge", ControlId::FromKey(Key::E));
	binding.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Hold, .durationSeconds = 0.25f });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(binding);
	input.AddMappingContext(gameplay, 0);

	input.SetControlValue(ControlId::FromKey(Key::E), InputActionValue::Bool(true));
	input.Tick(0.1f);
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Started);

	input.Tick(0.1f); // 保持 0.1s
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Ongoing);

	input.Tick(0.1f); // 保持 0.2s
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Ongoing);

	input.Tick(0.1f); // 保持 0.3s >= 0.25s
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Triggered);

	input.Tick(0.1f); // 発火後は Ongoing
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Ongoing);

	input.SetControlValue(ControlId::FromKey(Key::E), InputActionValue::Bool(false));
	input.Tick(0.1f);
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Completed);
}

TEST(InputSystemTest, HoldTriggerCancelsOnEarlyRelease)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Charge", .valueType = InputActionValueType::Bool });

	InputBindingDesc binding = MakeBinding(u8"Charge", ControlId::FromKey(Key::E));
	binding.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Hold, .durationSeconds = 0.5f });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(binding);
	input.AddMappingContext(gameplay, 0);

	input.SetControlValue(ControlId::FromKey(Key::E), InputActionValue::Bool(true));
	input.Tick(0.1f);
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Started);

	input.SetControlValue(ControlId::FromKey(Key::E), InputActionValue::Bool(false));
	input.Tick(0.1f); // 0.5s 前に離した
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Canceled);

	// 次のプレスでは状態がリセットされている(再び Started から)。
	input.SetControlValue(ControlId::FromKey(Key::E), InputActionValue::Bool(true));
	input.Tick(0.1f);
	EXPECT_EQ(input.GetActionEvent(u8"Charge"), InputTriggerEvent::Started);
}

TEST(InputSystemTest, TapTriggerFiresOnQuickReleaseAndCancelsOnLongPress)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Dodge", .valueType = InputActionValueType::Bool });

	InputBindingDesc binding = MakeBinding(u8"Dodge", ControlId::FromKey(Key::Space));
	binding.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Tap, .durationSeconds = 0.2f });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(binding);
	input.AddMappingContext(gameplay, 0);

	// 短押し → Triggered。
	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(true));
	input.Tick(0.05f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::Started);
	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(false));
	input.Tick(0.05f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::Triggered);

	// 長押し → 猶予超過の時点で Canceled、離しても発火しない。
	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(true));
	input.Tick(0.05f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::Started);
	input.Tick(0.15f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::Ongoing); // 0.15s <= 0.2s
	input.Tick(0.15f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::Canceled); // 0.3s > 0.2s
	input.Tick(0.1f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::None); // 解決済みプレスは沈黙
	input.SetControlValue(ControlId::FromKey(Key::Space), InputActionValue::Bool(false));
	input.Tick(0.1f);
	EXPECT_EQ(input.GetActionEvent(u8"Dodge"), InputTriggerEvent::None);
}

TEST(InputSystemTest, RadialDeadZoneRescalesByVectorLength)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Move", .valueType = InputActionValueType::Axis2D });

	// スティック 2 軸を 1 本のアクションへ(X 軸バインドは素通し、Y 軸バインドは SwizzleYX で Y 成分へ)。
	InputBindingDesc bindX = MakeBinding(u8"Move", ControlId::FromGamepadAxis(GamepadAxis::LeftX));
	bindX.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Down, .actuationThreshold = 0.0f });
	InputBindingDesc bindY = MakeBinding(u8"Move", ControlId::FromGamepadAxis(GamepadAxis::LeftY));
	bindY.modifiers.push_back(InputModifierDesc{ .kind = ModifierKind::SwizzleYX });
	bindY.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Down, .actuationThreshold = 0.0f });

	InputMappingContext gameplay{ u8"Gameplay" };
	gameplay.AddBinding(bindX);
	gameplay.AddBinding(bindY);
	input.AddMappingContext(gameplay, 0);

	input.SetControlValue(ControlId::FromGamepadAxis(GamepadAxis::LeftX), InputActionValue::Axis1D(0.6f));
	input.SetControlValue(ControlId::FromGamepadAxis(GamepadAxis::LeftY), InputActionValue::Axis1D(0.8f));
	input.Tick(1.0f / 60.0f);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"Move").x, 0.6f);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"Move").y, 0.8f);

	// 放射状デッドゾーンは成分でなくベクトル長で判定する(0.6/0.8 のノルム=1.0 は素通し、
	// 短いベクトルは長さで再スケール)。
	InputSystem radial{};
	radial.RegisterAction(InputActionDesc{ .name = u8"Aim", .valueType = InputActionValueType::Axis2D });
	InputBindingDesc bindAim = MakeBinding(u8"Aim", ControlId::FromGamepadAxis(GamepadAxis::RightX));
	bindAim.modifiers.push_back(InputModifierDesc{ .kind = ModifierKind::DeadZoneRadial, .parameter0 = 0.25f });
	bindAim.triggers.push_back(InputTriggerDesc{ .kind = TriggerKind::Down, .actuationThreshold = 0.0f });
	InputMappingContext aimContext{ u8"Aim" };
	aimContext.AddBinding(bindAim);
	radial.AddMappingContext(aimContext, 0);

	// 下限以下 → 0。
	radial.SetControlValue(ControlId::FromGamepadAxis(GamepadAxis::RightX), InputActionValue::Axis1D(0.2f));
	radial.Tick(1.0f / 60.0f);
	EXPECT_FLOAT_EQ(radial.GetActionValue(u8"Aim").x, 0.0f);

	// 下限〜1 は 0〜1 へ再スケール(0.625 → (0.625-0.25)/0.75 = 0.5)。
	radial.SetControlValue(ControlId::FromGamepadAxis(GamepadAxis::RightX), InputActionValue::Axis1D(0.625f));
	radial.Tick(1.0f / 60.0f);
	EXPECT_NEAR(radial.GetActionValue(u8"Aim").x, 0.5f, 1e-4f);
}

// 注入(Docs/Design/GameVerificationLoop.md §4.1): バインド評価の後にアクション状態を上書きする。delay の後に holdTicks の間だけ効き、
// 最初の Tick は Started(pressed 指定なら Triggered)、継続は Ongoing、終了で Completed を 1 回出して消える。
TEST(InputSystemTest, InjectOverridesActionForHeldTicks)
{
	InputSystem input{};
	input.RegisterAction(InputActionDesc{ .name = u8"Move", .valueType = InputActionValueType::Axis1D });
	EXPECT_FALSE(input.Inject(u8"Nope", InputActionValue::Axis1D(1.0f), 0, 1));
	EXPECT_TRUE(input.Inject(u8"Move", InputActionValue::Axis1D(0.5f), 1, 2));

	input.Tick(1.0f / 60.0f); // delay 1: まだ効かない
	EXPECT_FALSE(input.FindActionState(u8"Move")->active);
	input.Tick(1.0f / 60.0f); // 1 tick 目
	EXPECT_TRUE(input.FindActionState(u8"Move")->active);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"Move").x, 0.5f);
	EXPECT_EQ(input.GetActionEvent(u8"Move"), InputTriggerEvent::Started);
	input.Tick(1.0f / 60.0f); // 2 tick 目
	EXPECT_EQ(input.GetActionEvent(u8"Move"), InputTriggerEvent::Ongoing);
	input.Tick(1.0f / 60.0f); // 期限切れ: Completed
	EXPECT_FALSE(input.FindActionState(u8"Move")->active);
	EXPECT_EQ(input.GetActionEvent(u8"Move"), InputTriggerEvent::Completed);
	EXPECT_EQ(input.InjectionCount(), 0u);
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Move"), InputTriggerEvent::None);

	// pressed 指定 = 最初の Tick が Triggered(Pressed バインドと同じ見え方)。後勝ち: 重なる注入は後のものの値。
	EXPECT_TRUE(input.Inject(u8"Move", InputActionValue::Axis1D(1.0f), 0, 2, true));
	EXPECT_TRUE(input.Inject(u8"Move", InputActionValue::Axis1D(-1.0f), 0, 1, true));
	input.Tick(1.0f / 60.0f);
	EXPECT_EQ(input.GetActionEvent(u8"Move"), InputTriggerEvent::Triggered);
	EXPECT_FLOAT_EQ(input.GetActionValue(u8"Move").x, -1.0f);
	input.ClearInjections();
	EXPECT_EQ(input.InjectionCount(), 0u);
}
