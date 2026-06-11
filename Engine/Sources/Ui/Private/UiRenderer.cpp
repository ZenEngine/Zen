#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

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
		const rhi::SwapChainDesc swapChainDesc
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
			DrawWindow_RenderThread(iter->second.get());
		}
	}

	void UiRenderer::DrawWindow_RenderThread(rhi::SwapChain* swapChain)
	{
		const rhi::TextureHandle backBuffer{ swapChain->GetCurrentBackBuffer() };

		RenderGraph renderGraph{};

		struct ClearPassData
		{

		};

		RenderGraphTextureHandle outputTexture = renderGraph.ImportBackBuffer("OutputTexture", backBuffer, _device->GetTextureDesc(backBuffer));

		renderGraph.AddRasterPass<ClearPassData>(
			"DrawUI",
			[&](RenderGraphBuilder& builder, ClearPassData& passData)
			{
				builder.UseRenderTarget(outputTexture);
				builder.AllowPassCulling(false);
			},
			[=](const RenderGraphRegistry& registry, const ClearPassData& passData, rhi::CommandContext& commandContext)
			{
				// Noop
			}
		);
		renderGraph.Compile();

		// RenderGraphの実行とPresent。
		// @TODO: RenderGraphの再実装後、バリア発行はRenderGraph側に移す。
		rhi::CommandContext* commandContext{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };

		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = backBuffer,
				.before = rhi::PipelineAccess::Undefined,
				.after = rhi::PipelineAccess::Rtv
			});

		rhi::RenderingInfo renderingInfo{};
		renderingInfo.numColorAttachments = 1;
		renderingInfo.colorAttachments[0] =
		{
			.texture = backBuffer,
			.action = rhi::RenderTargetAction::Clear_Store,
			.clearColor = LinearColor{ 0.0f, 0.0f, 0.0f, 1.0f }
		};
		commandContext->BeginRendering(renderingInfo);
		renderGraph.Execute(*commandContext);
		commandContext->EndRendering();

		commandContext->TextureLayoutBarrier(rhi::TextureBarrier
			{
				.texture = backBuffer,
				.before = rhi::PipelineAccess::Rtv,
				.after = rhi::PipelineAccess::Present
			});

		rhi::CommandContext* contexts[]{ commandContext };
		_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts);

		swapChain->Present(1);
	}
}
