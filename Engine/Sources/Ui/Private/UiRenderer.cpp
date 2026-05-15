#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphTexture.h>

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

	void UiRenderer::DrawWindows(UiWindow* window)
	{
		if (auto iter = _windowToViewport.find(window); iter != _windowToViewport.end())
		{
			DrawWindow_RenderThread(iter->second.Get());
		}
	}

	void UiRenderer::PresentWindow(rhi::CommandContext& commandContext, rhi::SwapChain* swapChain)
	{
		// ResourceBarrierを発行して、バックバッファを描画可能な状態にする。
		// Presentする。
		swapChain->Present(1);
	}

	void UiRenderer::DrawWindow_RenderThread(rhi::SwapChain* swapChain)
	{
		TRefCountPtr<rhi::Texture> backBuffer{ swapChain->GetCurrentBackBuffer() };
		RenderGraph renderGraph{};
		renderGraph.Import("OutputTexture", backBuffer);
		renderGraph.Compile();
		//renderGraph.Execute();
		//PresentWindow();
	}
}

