#pragma once

#include <ZnInput/InputApi.h>
#include <ZnInput/InputSystem.h>
#include <ZnInput/InputTypes.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <vector>

namespace zen::input
{
	/**
	* マッピングコンテキスト 1 つ分の定義(データ)。名前または id(アセット Guid)で有効/無効を切り替える単位。
	* id はアセット由来なら InputMappingContext アセットの Guid、手組み(テスト等)ならゼロ。
	*/
	struct InputContextDesc final
	{
		String name{};
		Guid id{};
		int32_t priority{ 0 };
		std::vector<InputBindingDesc> bindings{};
	};

	/**
	* 入力定義(アクション+コンテキスト)。真実はアセット(InputAction / InputMappingContext)で、cook が
	* コンテキストごとに自己完結の product(InputMappingContextProduct)へ畳み、ランタイムの
	* ResInputMappingContext がここへ起こす。評価とデバイス層は C++、C# は結果を読む+コンテキストを
	* 名前/アセット参照で切り替えるだけ(Docs/Design/Input.md)。
	*/
	struct InputSettings final
	{
		std::vector<InputActionDesc> actions{};
		std::vector<InputContextDesc> contexts{};
	};

	/**
	* コントロール名をパースする。書式=`<device>.<name>`(product/アセットの binding.control の文法):
	*   Key.<Key 列挙子名>(例 Key.W / Key.Space / Key.LeftShift)
	*   Mouse.<Left|Right|Middle|Extra1|Extra2>
	*   MouseAxis.<X|Y|WheelX|WheelY>(値=そのフレームの移動量/ノッチ量)
	*   Gamepad.<GamepadButton 列挙子名>[@<deviceIndex>](例 Gamepad.FaceDown / Gamepad.Start@1)
	*   GamepadAxis.<GamepadAxis 列挙子名>[@<deviceIndex>](例 GamepadAxis.LeftX)
	* 列挙子名は大文字小文字を区別しない。deviceIndex はプレイヤー内のローカル番号。不明なら false。
	*/
	[[nodiscard]] ZNINPUT_API bool ParseControlId(StringView text, ControlId& outControl);
}
