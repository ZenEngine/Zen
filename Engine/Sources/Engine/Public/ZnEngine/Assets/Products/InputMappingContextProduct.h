#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* 入力マッピングコンテキスト product の wire 宣言(Docs/Design/Input.md。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(InputMappingContextCooker → 生成 InputMappingContextProductWriter)、読み手は
	* ResInputMappingContext(→ input::InputSettings へ起こす)。
	*
	* **自己完結**: 参照先の InputAction アセットは cook が Include 依存として開き、名前と型をここへ複製する
	* (ランタイムは InputAction を別ロードしない)。同一性(Guid)は残す=リバインド/統計のキーに使える。
	* 列挙の数値は C++ の input::InputActionValueType / ModifierKind / TriggerKind の並びと一致させる
	* (C# 側の InputValueType / InputModifierKind / InputTriggerKind は同じ数値で宣言する契約)。
	* control はコントロール名の文字列(input::ParseControlId の文法)。文法の真実は C++ 1 箇所に置き、
	* C# には列挙表を複製しない(不正はロード時に fail-loud)。
	*/

	/** アクション定義(コンテキストが使う分だけ)。 */
	ZNSTRUCT(Product)
	struct InputProductAction final
	{
		/** InputAction アセットの Guid(同一性)。 */
		ZNPROPERTY()
		Guid id{};

		/** C# が Input.GetAction(name) で引く名前(ハッシュは FNV-1a32)。 */
		ZNPROPERTY()
		ProductStringRef name{};

		/** input::InputActionValueType(0 Bool / 1 Axis1D / 2 Axis2D / 3 Axis3D)。 */
		ZNPROPERTY()
		uint8_t valueType{ 0 };
	};

	/** 修飾子(input::ModifierKind: 0 None / 1 NegateX / 2 DeadZone / 3 Scale / 4 DeadZoneRadial / 5 SwizzleYX)。 */
	ZNSTRUCT(Product)
	struct InputProductModifier final
	{
		ZNPROPERTY()
		uint8_t kind{ 0 };

		ZNPROPERTY()
		float parameter0{ 0.0f };

		ZNPROPERTY()
		float parameter1{ 0.0f };
	};

	/** トリガー(input::TriggerKind: 0 Down / 1 Pressed / 2 Released / 3 Hold / 4 Tap)。 */
	ZNSTRUCT(Product)
	struct InputProductTrigger final
	{
		ZNPROPERTY()
		uint8_t kind{ 0 };

		ZNPROPERTY()
		float actuationThreshold{ 0.5f };

		ZNPROPERTY()
		float durationSeconds{ 0.3f };
	};

	/** バインド 1 本。modifiers[modifierStart .. +modifierCount) / triggers[triggerStart .. +triggerCount)。 */
	ZNSTRUCT(Product)
	struct InputProductBinding final
	{
		/** actions[] の index。 */
		ZNPROPERTY()
		uint32_t action{ 0 };

		/** コントロール名("Key.W" / "GamepadAxis.LeftX@1" 等。input::ParseControlId)。 */
		ZNPROPERTY()
		ProductStringRef control{};

		ZNPROPERTY()
		float scaleX{ 1.0f };

		ZNPROPERTY()
		float scaleY{ 1.0f };

		ZNPROPERTY()
		float scaleZ{ 1.0f };

		ZNPROPERTY()
		uint32_t modifierStart{ 0 };

		ZNPROPERTY()
		uint32_t modifierCount{ 0 };

		ZNPROPERTY()
		uint32_t triggerStart{ 0 };

		ZNPROPERTY()
		uint32_t triggerCount{ 0 };

		/** 1 = このコントロールを低優先度のコンテキストへ流さない(既定)。 */
		ZNPROPERTY()
		uint8_t consume{ 1 };
	};

	// CsWriter: 書き手は C#(InputMappingContextCooker → 生成 InputMappingContextProductWriter)。
	ZNSTRUCT(Product, CsWriter)
	struct InputMappingContextProduct final
	{
		/** コンテキスト名(C# Input.SetContextActive(name) の名前指定に使う。アセット名由来)。 */
		ZNPROPERTY()
		ProductStringRef name{};

		ZNPROPERTY()
		int32_t priority{ 0 };

		ZNPROPERTY()
		ProductSpan<InputProductAction> actions{};

		ZNPROPERTY()
		ProductSpan<InputProductBinding> bindings{};

		ZNPROPERTY()
		ProductSpan<InputProductModifier> modifiers{};

		ZNPROPERTY()
		ProductSpan<InputProductTrigger> triggers{};
	};
}
