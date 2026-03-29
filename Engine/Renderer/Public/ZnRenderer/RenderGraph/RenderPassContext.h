#pragma once
#include <ZnRhi/Rhi.h>

namespace zen
{
	/**
	* レンダーパス実行時に渡されるコンテキスト。
	* execute ラムダ内で GPU コマンドを記録するために使用します。
	*/
	struct RenderPassContext
	{
		ICommandList* commandList{ nullptr };
	};
}
