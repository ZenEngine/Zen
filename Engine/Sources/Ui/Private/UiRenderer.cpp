#include "UiRenderer.h"

namespace zen
{
	void UiRenderer::CreateViewport(UiWindow& window)
	{
		// UiWindowからSwapChainを作成する。
	}

	void UiRenderer::DrawWindows()
	{
		// PresentWindow();
	}

	void UiRenderer::PresentWindow(CommandList& commandList)
	{
		// ResourceBarrierを発行して、バックバッファを描画可能な状態にする。
		// commandList.PipelineBarrier(MemoryAccess::Undefined, MemoryAccess::Present);
		// Presentする。
	}
}

