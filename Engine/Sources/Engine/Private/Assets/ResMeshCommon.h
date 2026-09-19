#pragma once
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>

#include <vector>

namespace zen
{
	/**
	* cook が焼いた slot 順の既定マテリアル(Guid 列)を ResourceId 列へ詰め替える
	* (ResStaticMesh / ResSkinnedMesh 共通。未割当 slot は無効 id のまま並びを保つ)。
	*/
	[[nodiscard]] inline std::vector<ResourceId> ToDefaultMaterialIds(const Span<const Guid> guids)
	{
		std::vector<ResourceId> ids{};
		ids.reserve(guids.size());
		for (const Guid& guid : guids)
		{
			ids.push_back(ResourceId{ guid });
		}
		return ids;
	}
}
