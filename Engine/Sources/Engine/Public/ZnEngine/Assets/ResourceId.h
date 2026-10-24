#pragma once
#include <ZnCore/Misc/Guid.h>
#include <functional>

namespace zen
{
	/**
	* リソース identity の強型(AssetSystemV2 RuntimeAPI §1)。**生 Guid の流通を禁止**し、
	* 他の Guid 用途(entity id 等)との混線を型で防ぐ。wire/envelope は Guid 16B のまま
	* (レイアウト同一・explicit 変換のみ)。path や名前は持たない(それは索引の関心)。
	*
	* **エディタ側(C#)の同じ値は `AssetId`** — 意図的に名前が違う。エディタはディスク上の
	* アセット(オーサリング/封筒)を扱い、ランタイムはそれをロードした Resource を扱う。
	* 値(Guid 16B)は同一で、境界を越えるときに読み替える。
	*/
	struct ResourceId final
	{
		Guid value{};

		ResourceId() = default;
		explicit ResourceId(const Guid& guid) noexcept : value{ guid } {}

		[[nodiscard]] bool IsValid() const noexcept { return value.IsValid(); }
		[[nodiscard]] bool operator==(const ResourceId&) const noexcept = default;
	};
	static_assert(sizeof(ResourceId) == 16); // wire(Guid 16B)とレイアウト同一
}

template<>
struct std::hash<zen::ResourceId>
{
	[[nodiscard]] size_t operator()(const zen::ResourceId& id) const noexcept
	{
		return std::hash<zen::Guid>{}(id.value);
	}
};
