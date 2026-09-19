#pragma once
#include <cstdint>
#include <functional>

namespace zen
{
	/**
	* アセット型 identity の強型(.znasset 封筒の assetTypeId)。**生 uint32 の流通を禁止**し、
	* 他の 32bit ID(FieldId / StringId / 世代番号等)との混線を型で防ぐ。
	*
	* 値は**正典型名の FNV-1a 32bit**(`HashAssetTypeName`)。数値を人間が選ぶ場所は存在せず、
	* 単一真実は型名の文字列(C++ は `ZN_ASSET_TYPE`、C# は `[AssetType]`)。
	* wire は u32 4B のまま(レイアウト同一・`value` への明示アクセスのみ)。
	*/
	struct AssetTypeId final
	{
		uint32_t value{ 0 };

		AssetTypeId() = default;
		explicit constexpr AssetTypeId(uint32_t raw) noexcept : value{ raw } {}

		[[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0u; }
		[[nodiscard]] constexpr bool operator==(const AssetTypeId&) const noexcept = default;
	};
	static_assert(sizeof(AssetTypeId) == 4); // wire(u32 4B)とレイアウト同一

	/**
	* 正典型名 → wire アセット型 ID。
	*
	* C# 側 `AssetTypeKey.Hash` と**同じ式でなければならない**。C# は UTF-16 の char 単位で
	* XOR するため、**正典型名は ASCII のみ**に限る(非 ASCII だと両言語で値がずれる)。
	*/
	[[nodiscard]] constexpr AssetTypeId HashAssetTypeName(const char8_t* name) noexcept
	{
		uint32_t hash{ 2166136261u };
		for (const char8_t* p{ name }; *p != u8'\0'; ++p)
		{
			hash = (hash ^ static_cast<uint8_t>(*p)) * 16777619u;
		}
		return AssetTypeId{ hash };
	}
}

/** unordered_map/set のキーにそのまま使えるようにする(`std::hash` 特殊化)。 */
template<>
struct std::hash<zen::AssetTypeId>
{
	[[nodiscard]] size_t operator()(const zen::AssetTypeId& id) const noexcept
	{
		return static_cast<size_t>(id.value);
	}
};
