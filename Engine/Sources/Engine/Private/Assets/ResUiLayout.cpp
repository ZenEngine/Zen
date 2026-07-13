#include <ZnEngine/Assets/ResUiLayout.h>

namespace zen
{
	bool ResUiLayout::Serialize(const ResourceLoadContext& ctx)
	{
		// payload = cooked マークアップ(タグ付きバイナリ)。ここでは純データとして保持するだけで、
		// ウィジェットの実体化は Ui 統合層が行う(Engine は UiCore を知らない)。
		if (ctx.payload.empty())
		{
			return false;
		}
		_cooked.assign(ctx.payload.begin(), ctx.payload.end());
		return true;
	}
}
