#include "UiRenderer.h"
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	void UiRenderer::CreateViewport(UiWindow& window)
	{
		// UiWindowからSwapChainを作成する。
		//rhi::SwapChainDesc swapChainDesc
		//{
		//	.width = window.GetWidth(),
		//	.height = window.GetHeight(),
		//	.format = rhi::TextureFormat::B8G8R8A8,
		//	.windowHandle = window.Get
		//};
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

