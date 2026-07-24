#pragma once
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	/**
	* renderer 側ランタイム実体のキー(アセット identity + リソース世代)。hot-reload の
	* 新世代は新キー=別実体として自然に分離する(RenderTextureSystem / RenderMeshSystem 共通)。
	*/
	struct RenderAssetKey final
	{
		Guid id{};
		uint32_t generation{ 0 };
		[[nodiscard]] bool operator==(const RenderAssetKey&) const noexcept = default;
	};

	struct RenderAssetKeyHash final
	{
		[[nodiscard]] size_t operator()(const RenderAssetKey& key) const noexcept
		{
			return static_cast<size_t>(key.id.low ^ (key.id.high * 0x9E3779B97F4A7C15ull) ^ key.generation);
		}
	};
}
