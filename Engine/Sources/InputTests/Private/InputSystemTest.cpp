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
