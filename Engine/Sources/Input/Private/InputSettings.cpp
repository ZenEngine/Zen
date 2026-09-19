#include <ZnInput/InputSettings.h>
#include <ZnCore/Containers/Span.h>

#include <cstddef>
#include <cstdint>

namespace zen::input
{
	namespace
	{
		template <typename TEnum>
		struct EnumName final
		{
			const char8_t* name;
			TEnum value;
		};

		// Key 列挙子名(AppCore PlatformBase/InputTypes.h の並びと同名。列挙子を足したらここにも足す)。
		constexpr EnumName<Key> kKeyNames[]{
			{ u8"Tab", Key::Tab },
			{ u8"LeftArrow", Key::LeftArrow }, { u8"RightArrow", Key::RightArrow },
			{ u8"UpArrow", Key::UpArrow }, { u8"DownArrow", Key::DownArrow },
			{ u8"PageUp", Key::PageUp }, { u8"PageDown", Key::PageDown }, { u8"Home", Key::Home }, { u8"End", Key::End },
			{ u8"Insert", Key::Insert }, { u8"Delete", Key::Delete }, { u8"Backspace", Key::Backspace },
			{ u8"Space", Key::Space }, { u8"Enter", Key::Enter }, { u8"Escape", Key::Escape },
			{ u8"LeftCtrl", Key::LeftCtrl }, { u8"LeftShift", Key::LeftShift }, { u8"LeftAlt", Key::LeftAlt }, { u8"LeftSuper", Key::LeftSuper },
			{ u8"RightCtrl", Key::RightCtrl }, { u8"RightShift", Key::RightShift }, { u8"RightAlt", Key::RightAlt }, { u8"RightSuper", Key::RightSuper },
			{ u8"Menu", Key::Menu },
			{ u8"Num0", Key::Num0 }, { u8"Num1", Key::Num1 }, { u8"Num2", Key::Num2 }, { u8"Num3", Key::Num3 }, { u8"Num4", Key::Num4 },
			{ u8"Num5", Key::Num5 }, { u8"Num6", Key::Num6 }, { u8"Num7", Key::Num7 }, { u8"Num8", Key::Num8 }, { u8"Num9", Key::Num9 },
			{ u8"A", Key::A }, { u8"B", Key::B }, { u8"C", Key::C }, { u8"D", Key::D }, { u8"E", Key::E }, { u8"F", Key::F },
			{ u8"G", Key::G }, { u8"H", Key::H }, { u8"I", Key::I }, { u8"J", Key::J }, { u8"K", Key::K }, { u8"L", Key::L },
			{ u8"M", Key::M }, { u8"N", Key::N }, { u8"O", Key::O }, { u8"P", Key::P }, { u8"Q", Key::Q }, { u8"R", Key::R },
			{ u8"S", Key::S }, { u8"T", Key::T }, { u8"U", Key::U }, { u8"V", Key::V }, { u8"W", Key::W }, { u8"X", Key::X },
			{ u8"Y", Key::Y }, { u8"Z", Key::Z },
			{ u8"F1", Key::F1 }, { u8"F2", Key::F2 }, { u8"F3", Key::F3 }, { u8"F4", Key::F4 }, { u8"F5", Key::F5 }, { u8"F6", Key::F6 },
			{ u8"F7", Key::F7 }, { u8"F8", Key::F8 }, { u8"F9", Key::F9 }, { u8"F10", Key::F10 }, { u8"F11", Key::F11 }, { u8"F12", Key::F12 },
			{ u8"Apostrophe", Key::Apostrophe }, { u8"Comma", Key::Comma }, { u8"Minus", Key::Minus }, { u8"Period", Key::Period },
			{ u8"Slash", Key::Slash }, { u8"Semicolon", Key::Semicolon }, { u8"Equal", Key::Equal },
			{ u8"LeftBracket", Key::LeftBracket }, { u8"Backslash", Key::Backslash }, { u8"RightBracket", Key::RightBracket },
			{ u8"GraveAccent", Key::GraveAccent },
			{ u8"CapsLock", Key::CapsLock }, { u8"ScrollLock", Key::ScrollLock }, { u8"NumLock", Key::NumLock },
			{ u8"PrintScreen", Key::PrintScreen }, { u8"Pause", Key::Pause },
			{ u8"Keypad0", Key::Keypad0 }, { u8"Keypad1", Key::Keypad1 }, { u8"Keypad2", Key::Keypad2 }, { u8"Keypad3", Key::Keypad3 },
			{ u8"Keypad4", Key::Keypad4 }, { u8"Keypad5", Key::Keypad5 }, { u8"Keypad6", Key::Keypad6 }, { u8"Keypad7", Key::Keypad7 },
			{ u8"Keypad8", Key::Keypad8 }, { u8"Keypad9", Key::Keypad9 },
			{ u8"KeypadDecimal", Key::KeypadDecimal }, { u8"KeypadDivide", Key::KeypadDivide }, { u8"KeypadMultiply", Key::KeypadMultiply },
			{ u8"KeypadSubtract", Key::KeypadSubtract }, { u8"KeypadAdd", Key::KeypadAdd }, { u8"KeypadEnter", Key::KeypadEnter },
		};

		constexpr EnumName<MouseButton> kMouseButtonNames[]{
			{ u8"Left", MouseButton::Left }, { u8"Right", MouseButton::Right }, { u8"Middle", MouseButton::Middle },
			{ u8"Extra1", MouseButton::Extra1 }, { u8"Extra2", MouseButton::Extra2 },
		};

		constexpr EnumName<MouseAxis> kMouseAxisNames[]{
			{ u8"X", MouseAxis::X }, { u8"Y", MouseAxis::Y }, { u8"WheelX", MouseAxis::WheelX }, { u8"WheelY", MouseAxis::WheelY },
		};

		constexpr EnumName<GamepadButton> kGamepadButtonNames[]{
			{ u8"FaceDown", GamepadButton::FaceDown }, { u8"FaceRight", GamepadButton::FaceRight },
			{ u8"FaceLeft", GamepadButton::FaceLeft }, { u8"FaceUp", GamepadButton::FaceUp },
			{ u8"LeftShoulder", GamepadButton::LeftShoulder }, { u8"RightShoulder", GamepadButton::RightShoulder },
			{ u8"Back", GamepadButton::Back }, { u8"Start", GamepadButton::Start },
			{ u8"LeftStick", GamepadButton::LeftStick }, { u8"RightStick", GamepadButton::RightStick },
			{ u8"DPadUp", GamepadButton::DPadUp }, { u8"DPadDown", GamepadButton::DPadDown },
			{ u8"DPadLeft", GamepadButton::DPadLeft }, { u8"DPadRight", GamepadButton::DPadRight },
		};

		constexpr EnumName<GamepadAxis> kGamepadAxisNames[]{
			{ u8"LeftX", GamepadAxis::LeftX }, { u8"LeftY", GamepadAxis::LeftY },
			{ u8"RightX", GamepadAxis::RightX }, { u8"RightY", GamepadAxis::RightY },
			{ u8"LeftTrigger", GamepadAxis::LeftTrigger }, { u8"RightTrigger", GamepadAxis::RightTrigger },
		};

		template <typename TEnum, size_t N>
		[[nodiscard]] bool LookupEnum(const EnumName<TEnum> (&table)[N], const StringView name, TEnum& outValue) noexcept
		{
			for (const EnumName<TEnum>& entry : table)
			{
				if (name.EqualsIgnoreCase(StringView{ entry.name }))
				{
					outValue = entry.value;
					return true;
				}
			}
			return false;
		}

		// "<name>[@<deviceIndex>]" を分解する。deviceIndex 省略=0。
		[[nodiscard]] bool SplitDeviceIndex(StringView text, StringView& outName, uint8_t& outDeviceIndex) noexcept
		{
			outDeviceIndex = 0;
			const size_t at{ text.Find(u8'@') };
			if (at == StringView::npos)
			{
				outName = text;
				return true;
			}
			outName = text.SubStr(0, at);
			const StringView indexText{ text.SubStr(at + 1) };
			if (indexText.IsEmpty() || indexText.Len() > 2)
			{
				return false;
			}
			uint32_t index{ 0 };
			for (size_t i{ 0 }; i < indexText.Len(); ++i)
			{
				const char8_t ch{ indexText[i] };
				if (ch < u8'0' || ch > u8'9')
				{
					return false;
				}
				index = index * 10u + static_cast<uint32_t>(ch - u8'0');
			}
			outDeviceIndex = static_cast<uint8_t>(index);
			return true;
		}

	}

	bool ParseControlId(const StringView text, ControlId& outControl)
	{
		const size_t dot{ text.Find(u8'.') };
		if (dot == StringView::npos || dot == 0 || dot + 1 >= text.Len())
		{
			return false;
		}
		const StringView device{ text.SubStr(0, dot) };
		StringView name{};
		uint8_t deviceIndex{ 0 };
		if (!SplitDeviceIndex(text.SubStr(dot + 1), name, deviceIndex))
		{
			return false;
		}

		if (device.EqualsIgnoreCase(u8"Key"))
		{
			Key key{};
			if (!LookupEnum(kKeyNames, name, key)) { return false; }
			outControl = ControlId::FromKey(key);
			return true;
		}
		if (device.EqualsIgnoreCase(u8"Mouse"))
		{
			MouseButton button{};
			if (!LookupEnum(kMouseButtonNames, name, button)) { return false; }
			outControl = ControlId::FromMouseButton(button);
			return true;
		}
		if (device.EqualsIgnoreCase(u8"MouseAxis"))
		{
			MouseAxis axis{};
			if (!LookupEnum(kMouseAxisNames, name, axis)) { return false; }
			outControl = ControlId::FromMouseAxis(axis);
			return true;
		}
		if (device.EqualsIgnoreCase(u8"Gamepad"))
		{
			GamepadButton button{};
			if (!LookupEnum(kGamepadButtonNames, name, button)) { return false; }
			outControl = ControlId::FromGamepadButton(button, deviceIndex);
			return true;
		}
		if (device.EqualsIgnoreCase(u8"GamepadAxis"))
		{
			GamepadAxis axis{};
			if (!LookupEnum(kGamepadAxisNames, name, axis)) { return false; }
			outControl = ControlId::FromGamepadAxis(axis, deviceIndex);
			return true;
		}
		return false;
	}
}
