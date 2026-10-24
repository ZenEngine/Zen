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

		/// <summary>Hold=発火までの保持時間 / Tap=有効な離し猶予。他の kind では未使用。</summary>
		float durationSeconds{ 0.3f };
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

	/// <summary>
	/// アクション状態の外部向けスナップショット 1 件(C# スクリプト等へフレームごとに一括で渡す)。
	/// 名前は FNV-1a32 ハッシュで運ぶ(読む側は自分の名前をハッシュして引く=文字列を境界で渡さない)。
	/// </summary>
	struct InputActionSnapshot final
	{
		uint32_t nameHash{ 0 };
		InputActionValue value{};
		InputTriggerEvent event{ InputTriggerEvent::None };
		bool active{ false };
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

		/// <summary>全アクションの現フレーム状態を書き出す(戻り値=実際に書いた個数)。</summary>
		[[nodiscard]] int32_t SnapshotActions(InputActionSnapshot* out, int32_t capacity) const;

		/// <summary>アクション名のハッシュ(FNV-1a32・UTF-8 バイト列)。読む側(C# 等)と同一の定義。</summary>
		[[nodiscard]] static uint32_t HashActionName(StringView name) noexcept;

		/// <summary>
		/// アクション状態の注入(Docs/Design/GameVerificationLoop.md §4.1)。バインド評価の**後**に上書きするので、注入がある
		/// tick はデバイス由来の値を捨てる。delayTicks = 何回目の Tick から効くか(0 = 次の Tick)、holdTicks = 継続する Tick 数。
		/// イベントは値の変化から決める: 最初の Tick = Started(pressedEvent なら Triggered)/ 継続 = Ongoing / 終了 = Completed。
		/// 同じアクションの重なる注入は後勝ち。戻り値 = アクションが登録されているか。
		/// </summary>
		bool Inject(StringView actionName, InputActionValue value, uint32_t delayTicks, uint32_t holdTicks, bool pressedEvent = false);
		/// <summary>注入を全部捨てる(Play 停止・reset)。</summary>
		void ClearInjections();
		[[nodiscard]] size_t InjectionCount() const noexcept { return _injections.size(); }

	private:
		struct ControlState final
		{
			ControlId control{};
			InputActionValue value{};
		};

		struct RuntimeAction final
		{
			InputActionDesc desc{};
			uint32_t nameHash{ 0 }; // HashActionName(desc.name)。スナップショットの識別子
			InputActionState state{};
			bool wasActive{ false };
			bool consumedThisFrame{ false };

			// 時間系トリガー(Hold/Tap)の状態。プレス 1 回分の経過時間と「もう解決済みか」
			// (Hold=Triggered 発火済 / Tap=Canceled 済)。複数バインドはアクション単位で共有する。
			float heldSeconds{ 0.0f };
			bool pressResolved{ false };
		};

		struct Injection final
		{
			uint32_t nameHash{ 0 };
			InputActionValue value{};
			uint32_t delayTicks{ 0 };
			uint32_t holdTicks{ 0 };
			bool pressedEvent{ false };
			bool started{ false };   // 最初の Tick を出したか
			bool completed{ false }; // 期限切れの Completed を出したか(出した Tick の最後に消す)
		};
		void ApplyInjections();

		[[nodiscard]] RuntimeAction* FindAction(StringView actionName);
		[[nodiscard]] const RuntimeAction* FindAction(StringView actionName) const;
		[[nodiscard]] ControlState* FindControl(ControlId control);
		[[nodiscard]] const ControlState* FindControl(ControlId control) const;

		[[nodiscard]] InputActionValue ReadControl(ControlId control) const;
		[[nodiscard]] static InputActionValue ApplyScale(InputActionValue value, InputActionValue scale) noexcept;
		[[nodiscard]] static InputActionValue ApplyModifier(InputActionValue value, const InputModifierDesc& modifier) noexcept;
		[[nodiscard]] static bool IsActuated(InputActionValue value, float threshold) noexcept;
		[[nodiscard]] static InputTriggerEvent EvaluateTrigger(
			RuntimeAction& action,
			InputActionValue value,
			zen::Span<const InputTriggerDesc> triggers) noexcept;

		std::vector<RuntimeAction> _actions{};
		std::vector<Injection> _injections{}; // アクション状態の注入(GameVerificationLoop.md §4)
		std::vector<MappingContextEntry> _contexts{};
		std::vector<ControlState> _controls{};
		std::vector<RawInputEvent> _queuedEvents{};
	};
}
