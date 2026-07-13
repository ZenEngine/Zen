#include <ZnEngine/Assets/ResPrefab.h>

namespace zen
{
	bool ResPrefab::Serialize(const ResourceLoadContext& ctx)
	{
		// payload = cooked のエンティティ列(タグ付きバイナリ)。ここでは純データとして持つだけで、
		// World への実体化は PrefabInstantiator が行う(資産は実体化のタイミングを決めない)。
		if (ctx.payload.empty())
		{
			return false;
		}
		_cooked.assign(ctx.payload.begin(), ctx.payload.end());
		return true;
	}
}
