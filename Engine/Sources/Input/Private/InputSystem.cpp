#include <ZnInput/InputTypes.h>
#include <ZnCore/Strings/String.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/InputSystem.h>
#include <ZnCore/Containers/Span.h>

#include <algorithm>
#include <cmath>
#include <vector>
#include <cstdint>
#include <cstddef>

namespace zen::input
{
	namespace
	{
		[[nodiscard]] bool ContainsControl(const std::vector<ControlId>& controls, const ControlId control) noexcept
		{
			return std::find(controls.begin(), controls.end(), control) != controls.end();
		}

		[[nodiscard]] float AbsMax(const InputActionValue value) noexcept
		{
			return std::max({ std::fabs(value.x), std::fabs(value.y), std::fabs(value.z) });
		}

		void AccumulateValue(InputActionValue& target, const InputActionValue value) noexcept
		{
			target.x += value.x;
			target.y += value.y;
			target.z += value.z;
		}
	}

	InputMappingContext::InputMappingContext(const StringView name)
		: _name{ name }
	{
	}

	void InputMappingContext::AddBinding(const InputBindingDesc& binding)
	{
		_bindings.push_back(binding);
	}

	void InputSystem::RegisterAction(const InputActionDesc& action)
	{
		if (RuntimeAction* existingAction = FindAction(action.name); existingAction != nullptr)
		{
			existingAction->desc = action;
			existingAction->state.actionName = action.name;
			return;
		}

		RuntimeAction runtimeAction{};
		runtimeAction.desc = action;
		runtimeAction.state.actionName = action.name;
		_actions.push_back(runtimeAction);
	}

	void InputSystem::AddMappingContext(const InputMappingContext& context, const int32_t priority)
	{
		RemoveMappingContext(context);
		_contexts.push_back(MappingContextEntry{ .context = &context, .priority = priority });
		std::sort(
			_contexts.begin(),
			_contexts.end(),
			[](const MappingContextEntry& lhs, const MappingContextEntry& rhs)
			{
				return lhs.priority > rhs.priority;
			});
	}

	void InputSystem::RemoveMappingContext(const InputMappingContext& context)
	{
		std::erase_if(
			_contexts,
			[&context](const MappingContextEntry& entry)
			{
				return entry.context == &context;
			});
	}

	void InputSystem::ClearMappingContexts()
	{
		_contexts.clear();
	}

	void InputSystem::QueueRawInput(const RawInputEvent& event)
	{
		_queuedEvents.push_back(event);
	}

	void InputSystem::SetControlValue(const ControlId control, const InputActionValue value)
	{
		if (ControlState* existingControl = FindControl(control); existingControl != nullptr)
		{
			existingControl->value = value;
			return;
		}

		_controls.push_back(ControlState{ .control = control, .value = value });
	}

	void InputSystem::SetGamepadState(const uint8_t deviceIndex, const GamepadState& state)
	{
		for (size_t index = 0; index < MaxGamepadButtonCount; ++index)
		{
			const GamepadButton button = static_cast<GamepadButton>(index);
			SetControlValue(ControlId::FromGamepadButton(button, deviceIndex), InputActionValue::Bool(state.connected && state.buttons[index]));
		}

		for (size_t index = 0; index < MaxGamepadAxisCount; ++index)
		{
			const GamepadAxis axis = static_cast<GamepadAxis>(index);
			SetControlValue(ControlId::FromGamepadAxis(axis, deviceIndex), InputActionValue::Axis1D(state.connected ? state.axes[index] : 0.0f));
		}
	}

	void InputSystem::PollGamepadDevice(IGamepadDevice& device, const uint8_t maxDeviceCount)
	{
		for (uint8_t deviceIndex = 0; deviceIndex < maxDeviceCount; ++deviceIndex)
		{
			GamepadState state{};
			const bool connected = device.Poll(deviceIndex, state);
			state.connected = connected && state.connected;
			SetGamepadState(deviceIndex, state);
		}
	}

	void InputSystem::Tick([[maybe_unused]] const float deltaSeconds)
	{
		for (const RawInputEvent& event : _queuedEvents)
		{
			SetControlValue(event.control, event.value);
		}
		_queuedEvents.clear();

		for (RuntimeAction& action : _actions)
		{
			action.wasActive = action.state.active;
			action.consumedThisFrame = false;
			action.state.value = {};
			action.state.event = InputTriggerEvent::None;
			action.state.active = false;
		}

		std::vector<ControlId> consumedControls{};
		consumedControls.reserve(_contexts.size());

		for (const MappingContextEntry& entry : _contexts)
		{
			if (entry.context == nullptr)
			{
				continue;
			}

			for (const InputBindingDesc& binding : entry.context->GetBindings())
			{
				if (binding.consumeInput && ContainsControl(consumedControls, binding.control))
				{
					continue;
				}

				RuntimeAction* action = FindAction(binding.actionName);
				if (action == nullptr)
				{
					continue;
				}

				InputActionValue value = ApplyScale(ReadControl(binding.control), binding.valueScale);
				for (const InputModifierDesc& modifier : binding.modifiers)
				{
					value = ApplyModifier(value, modifier);
				}

				const InputTriggerEvent triggerEvent = EvaluateTrigger(*action, value, binding.triggers);
				if (triggerEvent == InputTriggerEvent::None)
				{
					if (IsActuated(value, 0.0f))
					{
						action->state.value = value;
						action->state.active = true;
					}
					continue;
				}

				if (action->state.event == InputTriggerEvent::None)
				{
					action->state.value = value;
					action->state.event = triggerEvent;
				}
				else
				{
					AccumulateValue(action->state.value, value);
					if (triggerEvent == InputTriggerEvent::Triggered || triggerEvent == InputTriggerEvent::Started)
					{
						action->state.event = triggerEvent;
					}
				}
				action->state.active = IsActuated(action->state.value, 0.0f);

				if (binding.consumeInput)
				{
					consumedControls.push_back(binding.control);
				}
			}
		}
	}

	const InputActionState* InputSystem::FindActionState(const StringView actionName) const
	{
		const RuntimeAction* action = FindAction(actionName);
		return action != nullptr ? &action->state : nullptr;
	}

	InputActionValue InputSystem::GetActionValue(const StringView actionName) const
	{
		const InputActionState* state = FindActionState(actionName);
		return state != nullptr ? state->value : InputActionValue{};
	}

	InputTriggerEvent InputSystem::GetActionEvent(const StringView actionName) const
	{
		const InputActionState* state = FindActionState(actionName);
		return state != nullptr ? state->event : InputTriggerEvent::None;
	}

	InputSystem::RuntimeAction* InputSystem::FindAction(const StringView actionName)
	{
		const auto it = std::find_if(
			_actions.begin(),
			_actions.end(),
			[actionName](const RuntimeAction& action)
			{
				return action.desc.name.ToView() == actionName;
			});
		return it != _actions.end() ? &(*it) : nullptr;
	}

	const InputSystem::RuntimeAction* InputSystem::FindAction(const StringView actionName) const
	{
		const auto it = std::find_if(
			_actions.begin(),
			_actions.end(),
			[actionName](const RuntimeAction& action)
			{
				return action.desc.name.ToView() == actionName;
			});
		return it != _actions.end() ? &(*it) : nullptr;
	}

	InputSystem::ControlState* InputSystem::FindControl(const ControlId control)
	{
		const auto it = std::find_if(
			_controls.begin(),
			_controls.end(),
			[control](const ControlState& state)
			{
				return state.control == control;
			});
		return it != _controls.end() ? &(*it) : nullptr;
	}

	const InputSystem::ControlState* InputSystem::FindControl(const ControlId control) const
	{
		const auto it = std::find_if(
			_controls.begin(),
			_controls.end(),
			[control](const ControlState& state)
			{
				return state.control == control;
			});
		return it != _controls.end() ? &(*it) : nullptr;
	}

	InputActionValue InputSystem::ReadControl(const ControlId control) const
	{
		const ControlState* state = FindControl(control);
		return state != nullptr ? state->value : InputActionValue{};
	}

	InputActionValue InputSystem::ApplyScale(const InputActionValue value, const InputActionValue scale) noexcept
	{
		return InputActionValue{
			.x = value.x * scale.x,
			.y = value.y * scale.y,
			.z = value.z * scale.z
		};
	}

	InputActionValue InputSystem::ApplyModifier(InputActionValue value, const InputModifierDesc& modifier) noexcept
	{
		switch (modifier.kind)
		{
		case ModifierKind::None:
			break;
		case ModifierKind::NegateX:
			value.x = -value.x;
			break;
		case ModifierKind::DeadZone:
		{
			const float threshold = modifier.parameter0 > 0.0f ? modifier.parameter0 : 0.0f;
			value.x = std::fabs(value.x) >= threshold ? value.x : 0.0f;
			value.y = std::fabs(value.y) >= threshold ? value.y : 0.0f;
			value.z = std::fabs(value.z) >= threshold ? value.z : 0.0f;
			break;
		}
		case ModifierKind::Scale:
			value.x *= modifier.parameter0;
			value.y *= modifier.parameter0;
			value.z *= modifier.parameter0;
			break;
		}
		return value;
	}

	bool InputSystem::IsActuated(const InputActionValue value, const float threshold) noexcept
	{
		return AbsMax(value) > threshold;
	}

	InputTriggerEvent InputSystem::EvaluateTrigger(
		const RuntimeAction& action,
		const InputActionValue value,
		const zen::Span<const InputTriggerDesc> triggers) noexcept
	{
		const InputTriggerDesc defaultTrigger{};
		const zen::Span<const InputTriggerDesc> effectiveTriggers =
			triggers.empty() ? zen::Span<const InputTriggerDesc>{ &defaultTrigger, 1 } : triggers;

		for (const InputTriggerDesc& trigger : effectiveTriggers)
		{
			const bool activeNow = IsActuated(value, trigger.actuationThreshold);
			switch (trigger.kind)
			{
			case TriggerKind::Down:
				if (activeNow)
				{
					return action.wasActive ? InputTriggerEvent::Ongoing : InputTriggerEvent::Started;
				}
				if (action.wasActive)
				{
					return InputTriggerEvent::Completed;
				}
				break;
			case TriggerKind::Pressed:
				if (activeNow && !action.wasActive)
				{
					return InputTriggerEvent::Triggered;
				}
				break;
			case TriggerKind::Released:
				if (!activeNow && action.wasActive)
				{
					return InputTriggerEvent::Triggered;
				}
				break;
			}
		}

		return InputTriggerEvent::None;
	}
}
