#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/InputTypes.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <ZnCore/Containers/Span.h>
#include <vector>

namespace zen::input
{
	struct InputActionDesc final
	{
		String name{};
		InputActionValueType valueType{ InputActionValueType::Bool };
	};

	struct InputModifierDesc final
	{
		ModifierKind kind{ ModifierKind::None };
		float parameter0{ 0.0f };
		float parameter1{ 0.0f };
	};

	struct InputTriggerDesc final
	{
		TriggerKind kind{ TriggerKind::Down };
		float actuationThreshold{ 0.5f };
	};

	struct InputBindingDesc final
	{
		String actionName{};
		ControlId control{};
		InputActionValue valueScale{ InputActionValue::Axis1D(1.0f) };
		std::vector<InputModifierDesc> modifiers{};
		std::vector<InputTriggerDesc> triggers{};
		bool consumeInput{ true };
	};

	class ZNINPUT_API InputMappingContext final
	{
	public:
		explicit InputMappingContext(StringView name = {});

		void AddBinding(const InputBindingDesc& binding);

		[[nodiscard]] StringView GetName() const noexcept { return _name; }
		[[nodiscard]] zen::Span<const InputBindingDesc> GetBindings() const noexcept { return _bindings; }

	private:
		String _name{};
		std::vector<InputBindingDesc> _bindings{};
	};

	struct InputActionState final
	{
		String actionName{};
		InputActionValue value{};
		InputTriggerEvent event{ InputTriggerEvent::None };
		bool active{ false };
	};

	struct RawInputEvent final
	{
		ControlId control{};
		InputActionValue value{};
	};

	struct MappingContextEntry final
	{
		const InputMappingContext* context{ nullptr };
		int32_t priority{ 0 };
	};

	class ZNINPUT_API InputSystem final
	{
	public:
		void RegisterAction(const InputActionDesc& action);

		void AddMappingContext(const InputMappingContext& context, int32_t priority);
		void RemoveMappingContext(const InputMappingContext& context);
		void ClearMappingContexts();

		void QueueRawInput(const RawInputEvent& event);
		void SetControlValue(ControlId control, InputActionValue value);
		void SetGamepadState(uint8_t deviceIndex, const GamepadState& state);
		void PollGamepadDevice(IGamepadDevice& device, uint8_t maxDeviceCount = 4);

		void Tick(float deltaSeconds);

		[[nodiscard]] const InputActionState* FindActionState(StringView actionName) const;
		[[nodiscard]] InputActionValue GetActionValue(StringView actionName) const;
		[[nodiscard]] InputTriggerEvent GetActionEvent(StringView actionName) const;

	private:
		struct ControlState final
		{
			ControlId control{};
			InputActionValue value{};
		};

		struct RuntimeAction final
		{
			InputActionDesc desc{};
			InputActionState state{};
			bool wasActive{ false };
			bool consumedThisFrame{ false };
		};

		[[nodiscard]] RuntimeAction* FindAction(StringView actionName);
		[[nodiscard]] const RuntimeAction* FindAction(StringView actionName) const;
		[[nodiscard]] ControlState* FindControl(ControlId control);
		[[nodiscard]] const ControlState* FindControl(ControlId control) const;

		[[nodiscard]] InputActionValue ReadControl(ControlId control) const;
		[[nodiscard]] static InputActionValue ApplyScale(InputActionValue value, InputActionValue scale) noexcept;
		[[nodiscard]] static InputActionValue ApplyModifier(InputActionValue value, const InputModifierDesc& modifier) noexcept;
		[[nodiscard]] static bool IsActuated(InputActionValue value, float threshold) noexcept;
		[[nodiscard]] static InputTriggerEvent EvaluateTrigger(
			const RuntimeAction& action,
			InputActionValue value,
			zen::Span<const InputTriggerDesc> triggers) noexcept;

		std::vector<RuntimeAction> _actions{};
		std::vector<MappingContextEntry> _contexts{};
		std::vector<ControlState> _controls{};
		std::vector<RawInputEvent> _queuedEvents{};
	};
}
