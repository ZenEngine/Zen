#pragma once
#include <ZnCore/Misc/Guid.h>
#include <functional>

namespace zen
{
	/**
	* アセット identity の強型(AssetSystemV2 RuntimeAPI §1)。**生 Guid の流通を禁止**し、
	* 他の Guid 用途(entity id 等)との混線を型で防ぐ。wire/envelope は Guid 16B のまま
	* (レイアウト同一・explicit 変換のみ)。path や名前は持たない(それは索引の関心)。
	*/
	struct AssetId final
	{
		Guid value{};

		AssetId() = default;
		explicit AssetId(const Guid& guid) noexcept : value{ guid } {}

		[[nodiscard]] bool IsValid() const noexcept { return value.IsValid(); }
		[[nodiscard]] bool operator==(const AssetId&) const noexcept = default;
	};
	static_assert(sizeof(AssetId) == 16); // wire(Guid 16B)とレイアウト同一
}

template<>
struct std::hash<zen::AssetId>
{
	[[nodiscard]] size_t operator()(const zen::AssetId& id) const noexcept
	{
		return std::hash<zen::Guid>{}(id.value);
	}
};
