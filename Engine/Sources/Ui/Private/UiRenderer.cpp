#include <ZnUi/UiRenderer.h>
#include <ZnAppCore/Window.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	UiRenderer::~UiRenderer()
	{
	}

	void UiRenderer::CreateViewport(UiWindow& window)
	{
		// UiWindowからSwapChainを作成する。
		PlatformBaseWindow* platformWindow{ window.GetPlatformWindow() };
		
		// @TODO Must: GetWidth/GetHeightを設定する。
		rhi::SwapChainDesc swapChainDesc
		{
			//.width = platformWindow->GetWidth(),
			//.height = platformWindow->GetHeight(),
			.format = rhi::TextureFormat::B8G8R8A8_Unorm,
			.windowHandle = platformWindow->GetWindowHandle(),
		};

	
		_windowToViewport.emplace(&window, _device->CreateSwapChain(swapChainDesc));
	}

	void UiRenderer::DrawWindows()
	{
		// PresentWindow();
	}

	void UiRenderer::PresentWindow(rhi::CommandContext& commandContext)
	{
		// ResourceBarrierを発行して、バックバッファを描画可能な状態にする。
		// commandList.PipelineBarrier(MemoryAccess::Undefined, MemoryAccess::Present);
		// Presentする。
	}
}

