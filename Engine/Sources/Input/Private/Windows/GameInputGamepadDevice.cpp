#include <ZnInput/Gamepad.h>

#if ZEN_PLATFORM_WINDOWS

#include <winapifamily.h>
#if !WINAPI_FAMILY_PARTITION(WINAPI_PARTITION_APP | WINAPI_PARTITION_SYSTEM | WINAPI_PARTITION_GAMES)
#	undef WINAPI_FAMILY
#	define WINAPI_FAMILY WINAPI_FAMILY_GAMES
#endif

#include <ZnCore/Windows/WindowsWrapper.h>
#include <ZnCore/Logging/Log.h>

#include <GameInput.h>

#include <algorithm>
#include <mutex>
#include <vector>

namespace zen::input
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogGamepad, Info, All);

	namespace
	{
		namespace gi = GameInput::v3;

		template<typename T>
		void SafeRelease(T*& object) noexcept
		{
			if (object != nullptr)
			{
				object->Release();
				object = nullptr;
			}
		}

		[[nodiscard]] bool HasButton(const gi::GameInputGamepadButtons buttons, const gi::GameInputGamepadButtons button) noexcept
		{
			return (buttons & button) != gi::GameInputGamepadNone;
		}

		class GameInputGamepadDevice final : public IGamepadDevice
		{
		public:
			GameInputGamepadDevice()
			{
				if (const HRESULT hr{ gi::GameInputCreate(&_gameInput) }; FAILED(hr))
				{
					// 典型原因: GameInput 再頒布ランタイム(GameInputRedist)未インストール。
					// inbox の System32\GameInput.dll は v0 実装のみで、SDK が要求する v3 を満たせない
					//(配布時は GameInputRedist.msi の同梱が必要)。黙って無効化せず必ず警告を残す。
					ZEN_LOG(LogGamepad, Warning,
						u8"GameInputCreate に失敗しました(hr={Hr})。ゲームパッドは無効です。"
						u8"GameInput 再頒布ランタイム(GameInputRedist)がインストールされているか確認してください。",
						static_cast<uint32_t>(hr));
					_gameInput = nullptr;
					return;
				}

				if (FAILED(_gameInput->RegisterDeviceCallback(
					nullptr,
					gi::GameInputKindGamepad,
					gi::GameInputDeviceAnyStatus,
					gi::GameInputBlockingEnumeration,
					this,
					&GameInputGamepadDevice::OnDeviceChanged,
					&_deviceCallbackToken)))
				{
					_deviceCallbackToken = 0;
				}
			}

			~GameInputGamepadDevice() override
			{
				if (_gameInput != nullptr && _deviceCallbackToken != 0)
				{
					_gameInput->UnregisterCallback(_deviceCallbackToken);
					_deviceCallbackToken = 0;
				}
				ClearDevices();
				SafeRelease(_gameInput);
			}

			bool Poll(const uint8_t deviceIndex, GamepadState& outState) override
			{
				outState = {};
				if (_gameInput == nullptr)
				{
					return false;
				}

				gi::IGameInputDevice* device = nullptr;
				{
					std::lock_guard lock{ _mutex };
					if (deviceIndex >= _devices.size())
					{
						return false;
					}
					device = _devices[deviceIndex];
					device->AddRef();
				}

				gi::IGameInputReading* reading = nullptr;
				const HRESULT result = _gameInput->GetCurrentReading(gi::GameInputKindGamepad, device, &reading);
				SafeRelease(device);
				if (FAILED(result) || reading == nullptr)
				{
					return false;
				}

				gi::GameInputGamepadState gamepadState{};
				const bool hasState = reading->GetGamepadState(&gamepadState);
				SafeRelease(reading);
				if (!hasState)
				{
					return false;
				}

				outState.connected = true;
				outState.buttons[static_cast<size_t>(GamepadButton::FaceDown)] = HasButton(gamepadState.buttons, gi::GameInputGamepadA);
				outState.buttons[static_cast<size_t>(GamepadButton::FaceRight)] = HasButton(gamepadState.buttons, gi::GameInputGamepadB);
				outState.buttons[static_cast<size_t>(GamepadButton::FaceLeft)] = HasButton(gamepadState.buttons, gi::GameInputGamepadX);
				outState.buttons[static_cast<size_t>(GamepadButton::FaceUp)] = HasButton(gamepadState.buttons, gi::GameInputGamepadY);
				outState.buttons[static_cast<size_t>(GamepadButton::LeftShoulder)] = HasButton(gamepadState.buttons, gi::GameInputGamepadLeftShoulder);
				outState.buttons[static_cast<size_t>(GamepadButton::RightShoulder)] = HasButton(gamepadState.buttons, gi::GameInputGamepadRightShoulder);
				outState.buttons[static_cast<size_t>(GamepadButton::Back)] = HasButton(gamepadState.buttons, gi::GameInputGamepadView);
				outState.buttons[static_cast<size_t>(GamepadButton::Start)] = HasButton(gamepadState.buttons, gi::GameInputGamepadMenu);
				outState.buttons[static_cast<size_t>(GamepadButton::LeftStick)] = HasButton(gamepadState.buttons, gi::GameInputGamepadLeftThumbstick);
				outState.buttons[static_cast<size_t>(GamepadButton::RightStick)] = HasButton(gamepadState.buttons, gi::GameInputGamepadRightThumbstick);
				outState.buttons[static_cast<size_t>(GamepadButton::DPadUp)] = HasButton(gamepadState.buttons, gi::GameInputGamepadDPadUp);
				outState.buttons[static_cast<size_t>(GamepadButton::DPadDown)] = HasButton(gamepadState.buttons, gi::GameInputGamepadDPadDown);
				outState.buttons[static_cast<size_t>(GamepadButton::DPadLeft)] = HasButton(gamepadState.buttons, gi::GameInputGamepadDPadLeft);
				outState.buttons[static_cast<size_t>(GamepadButton::DPadRight)] = HasButton(gamepadState.buttons, gi::GameInputGamepadDPadRight);

				outState.axes[static_cast<size_t>(GamepadAxis::LeftX)] = gamepadState.leftThumbstickX;
				outState.axes[static_cast<size_t>(GamepadAxis::LeftY)] = gamepadState.leftThumbstickY;
				outState.axes[static_cast<size_t>(GamepadAxis::RightX)] = gamepadState.rightThumbstickX;
				outState.axes[static_cast<size_t>(GamepadAxis::RightY)] = gamepadState.rightThumbstickY;
				outState.axes[static_cast<size_t>(GamepadAxis::LeftTrigger)] = gamepadState.leftTrigger;
				outState.axes[static_cast<size_t>(GamepadAxis::RightTrigger)] = gamepadState.rightTrigger;
				return true;
			}

		private:
			static void CALLBACK OnDeviceChanged(
				[[maybe_unused]] gi::GameInputCallbackToken callbackToken,
				void* context,
				gi::IGameInputDevice* device,
				[[maybe_unused]] uint64_t timestamp,
				const gi::GameInputDeviceStatus currentStatus,
				[[maybe_unused]] gi::GameInputDeviceStatus previousStatus)
			{
				GameInputGamepadDevice* self = static_cast<GameInputGamepadDevice*>(context);
				if (self == nullptr || device == nullptr)
				{
					return;
				}

				if ((currentStatus & gi::GameInputDeviceConnected) != gi::GameInputDeviceNoStatus)
				{
					self->AddDevice(device);
				}
				else
				{
					self->RemoveDevice(device);
				}
			}

			void AddDevice(gi::IGameInputDevice* device)
			{
				std::lock_guard lock{ _mutex };
				const auto it = std::find(_devices.begin(), _devices.end(), device);
				if (it != _devices.end())
				{
					return;
				}

				device->AddRef();
				_devices.push_back(device);
			}

			void RemoveDevice(gi::IGameInputDevice* device)
			{
				std::lock_guard lock{ _mutex };
				const auto it = std::find(_devices.begin(), _devices.end(), device);
				if (it == _devices.end())
				{
					return;
				}

				gi::IGameInputDevice* removedDevice = *it;
				_devices.erase(it);
				SafeRelease(removedDevice);
			}

			void ClearDevices()
			{
				std::lock_guard lock{ _mutex };
				for (gi::IGameInputDevice* device : _devices)
				{
					SafeRelease(device);
				}
				_devices.clear();
			}

			gi::IGameInput* _gameInput{ nullptr };
			gi::GameInputCallbackToken _deviceCallbackToken{ 0 };
			std::mutex _mutex{};
			std::vector<gi::IGameInputDevice*> _devices{};
		};
	}

	std::unique_ptr<IGamepadDevice> CreateDefaultGamepadDevice()
	{
		return std::make_unique<GameInputGamepadDevice>();
	}
}

#endif
