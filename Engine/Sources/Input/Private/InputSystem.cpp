#include <ZnInput/InputSystem.h>
#include <ZnCore/Containers/Span.h>

#include <algorithm>
#include <cmath>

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
		runtimeAction.nameHash = HashActionName(action.name.ToView());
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

	void InputSystem::Tick(const float deltaSeconds)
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

			// 時間系トリガー(Hold/Tap)の経過時間。押しっぱなしなら加算、離れていたらリセット。
			// (この後のバインド評価が「今フレーム終端までの保持時間」で比較できる)
			if (action.wasActive)
			{
				action.heldSeconds += deltaSeconds;
			}
			else
			{
				action.heldSeconds = 0.0f;
				action.pressResolved = false;
			}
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

		ApplyInjections(); // 注入はバインド評価の後(デバイス由来の値を上書き)
	}

	bool InputSystem::Inject(const StringView actionName, const InputActionValue value, const uint32_t delayTicks,
		const uint32_t holdTicks, const bool pressedEvent)
	{
		if (FindAction(actionName) == nullptr)
		{
			return false;
		}
		_injections.push_back(Injection{
			.nameHash = HashActionName(actionName),
			.value = value,
			.delayTicks = delayTicks,
			.holdTicks = holdTicks == 0 ? 1u : holdTicks,
			.pressedEvent = pressedEvent,
			.started = false,
		});
		return true;
	}

	void InputSystem::ClearInjections()
	{
		_injections.clear();
	}

	void InputSystem::ApplyInjections()
	{
		if (_injections.empty())
		{
			return;
		}
		// 同じアクションの重なる注入は後勝ち(順に上書きする)。期限切れは Completed を 1 回出してから消える。
		for (Injection& injection : _injections)
		{
			if (injection.delayTicks > 0)
			{
				--injection.delayTicks;
				continue;
			}
			RuntimeAction* action{ nullptr };
			for (RuntimeAction& candidate : _actions)
			{
				if (candidate.nameHash == injection.nameHash)
				{
					action = &candidate;
					break;
				}
			}
			if (action == nullptr)
			{
				injection.holdTicks = 0;
				continue;
			}
			if (injection.holdTicks > 0)
			{
				action->state.value = injection.value;
				action->state.active = IsActuated(injection.value, 0.0f);
				if (!injection.started)
				{
					injection.started = true;
					action->state.event = injection.pressedEvent ? InputTriggerEvent::Triggered : InputTriggerEvent::Started;
				}
				else
				{
					action->state.event = InputTriggerEvent::Ongoing;
				}
				--injection.holdTicks;
			}
			else
			{
				action->state.value = {};
				action->state.active = false;
				action->state.event = InputTriggerEvent::Completed;
				injection.completed = true;
			}
		}
		// 期限切れは Completed を出した Tick の最後に消す(hold を使い切った Tick で消すと Completed が出ない)。
		std::erase_if(_injections, [](const Injection& injection) { return injection.completed; });
		// アクションが無かった注入(holdTicks を 0 にした未開始のもの)も捨てる
		std::erase_if(_injections, [](const Injection& injection) { return injection.holdTicks == 0 && !injection.started; });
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

	int32_t InputSystem::SnapshotActions(InputActionSnapshot* out, const int32_t capacity) const
	{
		const int32_t count = static_cast<int32_t>(
			std::min(_actions.size(), static_cast<size_t>(std::max(capacity, 0))));
		for (int32_t index = 0; index < count; ++index)
		{
			const RuntimeAction& action = _actions[static_cast<size_t>(index)];
			out[index] = InputActionSnapshot{
				.nameHash = action.nameHash,
				.value = action.state.value,
				.event = action.state.event,
				.active = action.state.active,
			};
		}
		return count;
	}

	uint32_t InputSystem::HashActionName(const StringView name) noexcept
	{
		// FNV-1a32(UTF-8 バイト列)。C#(ZenManaged Input)と定義を一致させること。
		uint32_t hash = 2166136261u;
		const char8_t* data = name.GetData();
		for (size_t index = 0; index < name.Len(); ++index)
		{
			hash ^= static_cast<uint8_t>(data[index]);
			hash *= 16777619u;
		}
		return hash;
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
		case ModifierKind::DeadZoneRadial:
		{
			// ベクトル長で判定し、下限〜上限を 0〜1 へ再スケールする(方向は保存)。
			// 軸別 DeadZone だと斜め入力で「片軸だけ生き残る」歪みが出るため、スティックはこちら。
			const float lower = std::max(modifier.parameter0, 0.0f);
			const float upper = modifier.parameter1 > lower ? modifier.parameter1 : 1.0f;
			const float length = std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
			if (length <= lower)
			{
				value = {};
				break;
			}
			const float rescaled = std::min((length - lower) / (upper - lower), 1.0f);
			const float factor = rescaled / length;
			value.x *= factor;
			value.y *= factor;
			value.z *= factor;
			break;
		}
		case ModifierKind::SwizzleYX:
			std::swap(value.x, value.y);
			break;
		}
		return value;
	}

	bool InputSystem::IsActuated(const InputActionValue value, const float threshold) noexcept
	{
		return AbsMax(value) > threshold;
	}

	InputTriggerEvent InputSystem::EvaluateTrigger(
		RuntimeAction& action,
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
			case TriggerKind::Hold:
				// 押下=Started → 保持中=Ongoing → durationSeconds 到達で Triggered(1 回)→ 以後 Ongoing。
				// 到達前に離すと Canceled、発火後に離すと Completed。
				if (activeNow)
				{
					if (!action.wasActive)
					{
						return InputTriggerEvent::Started;
					}
					if (!action.pressResolved && action.heldSeconds >= trigger.durationSeconds)
					{
						action.pressResolved = true;
						return InputTriggerEvent::Triggered;
					}
					return InputTriggerEvent::Ongoing;
				}
				if (action.wasActive)
				{
					return action.pressResolved ? InputTriggerEvent::Completed : InputTriggerEvent::Canceled;
				}
				break;
			case TriggerKind::Tap:
				// 押下=Started → durationSeconds 以内に離すと Triggered。超過した時点で Canceled
				// (以後このプレスでは何も出さない=長押しへの化け防止)。
				if (activeNow)
				{
					if (!action.wasActive)
					{
						return InputTriggerEvent::Started;
					}
					if (action.pressResolved)
					{
						break; // このプレスは Canceled 済み
					}
					if (action.heldSeconds > trigger.durationSeconds)
					{
						action.pressResolved = true;
						return InputTriggerEvent::Canceled;
					}
					return InputTriggerEvent::Ongoing;
				}
				if (action.wasActive && !action.pressResolved
					&& action.heldSeconds <= trigger.durationSeconds)
				{
					return InputTriggerEvent::Triggered;
				}
				break;
			}
		}

		return InputTriggerEvent::None;
	}
}
