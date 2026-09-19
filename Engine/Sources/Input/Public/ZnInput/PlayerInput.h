#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/InputMappingSet.h>
#include <ZnInput/InputSettings.h>
#include <ZnInput/InputSystem.h>
#include <ZnCore/Containers/Span.h>

#include <cstdint>

namespace zen::input
{
	class KeyboardMouseBridge;

	/** プレイヤーへのデバイス割り当て。gamepadMask の bit i = 物理パッド i をこのプレイヤーへ。 */
	struct PlayerInputDesc final
	{
		bool keyboardMouse{ true };
		uint8_t gamepadMask{ 0x01 };
	};

	/** 1 プレイヤーが同時に持てる物理パッド数(バインドの `@<index>` はプレイヤー内のローカル番号)。 */
	inline constexpr uint8_t kMaxGamepadsPerPlayer{ 4 };

	/**
	* ローカルプレイヤー 1 人分の入力(評価器 InputSystem + マッピング集合 + デバイス割り当て)。
	* アクション評価もコンテキストの積み降ろしもプレイヤー単位=分割画面や複数ペインで、プレイヤーごとに
	* 別のコンテキストを積み、別のパッドから読める。所有者は合成ルート(EngineLoop)で、index はその配列位置
	* (メインビューポート=0)。
	*
	* 割り当てたパッドはプレイヤー内で 0 から詰め直す(物理 2 番だけを持つプレイヤーはローカル 0 で読む)ので、
	* バインド定義は「自分の 1 台目/2 台目」で書ける。
	*/
	class ZNINPUT_API PlayerInput final
	{
	public:
		PlayerInput(int32_t index, const PlayerInputDesc& desc);
		PlayerInput(const PlayerInput&) = delete;
		PlayerInput& operator=(const PlayerInput&) = delete;

		[[nodiscard]] int32_t Index() const noexcept { return _index; }
		[[nodiscard]] const PlayerInputDesc& Desc() const noexcept { return _desc; }
		void SetDesc(const PlayerInputDesc& desc) noexcept { _desc = desc; }

		[[nodiscard]] InputSystem& System() noexcept { return _system; }
		[[nodiscard]] const InputSystem& System() const noexcept { return _system; }
		/** このプレイヤーのコンテキスト集合(供給先は System() に結線済み)。 */
		[[nodiscard]] InputMappingSet& Mappings() noexcept { return _mappings; }

		/**
		* フレーム更新: 割り当てデバイスの状態を流し込んで評価する(フレームに 1 回)。
		* keyboardMouse は共有の供給元(null 可)、pads は物理パッド 0..N の状態(未接続は connected=false)。
		*/
		void Tick(float deltaSeconds, const KeyboardMouseBridge* keyboardMouse, Span<const GamepadState> pads);

	private:
		int32_t _index{ 0 };
		PlayerInputDesc _desc{};
		InputSystem _system{};       // _mappings より先に宣言(破棄は逆順=mappings が先に外す)
		InputMappingSet _mappings{};
	};
}
