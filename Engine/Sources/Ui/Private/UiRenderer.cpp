#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	UiRenderer::UiRenderer(rhi::Device* device)
		: _device{ device }
		, _resourcePool{ std::make_unique<RenderGraphResourcePool>(*device) }
	{
	}

	UiRenderer::~UiRenderer()
	{
	}

	void UiRenderer::CreateViewport(UiWindow& window)
	{
		// UiWindowからSwapChainを作成する。
		PlatformBaseWindow* platformWindow{ window.GetPlatformWindow() };

		uint32_t width{ 0 };
		uint32_t height{ 0 };
		platformWindow->GetClientSize(width, height);

		const rhi::SwapChainDesc swapChainDesc
		{
			.width = width,
			.height = height,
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
		_resourcePool->EndFrame();
	}

	void UiRenderer::DrawWindow_RenderThread(rhi::SwapChain* swapChain)
	{
		const rhi::TextureHandle backBufferTexture{ swapChain->GetCurrentBackBuffer() };

		RenderGraph renderGraph{ *_device, *_resourcePool };

		// バックバッファをインポートする。前フレームの内容は不要なのでUndefined(破棄)、
		// グラフ終了時にPresent可能な状態へ遷移させる。
		const RGTextureHandle backBuffer{ renderGraph.ImportTexture(
			"BackBuffer",
			backBufferTexture,
			_device->GetTextureDesc(backBufferTexture),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Present) };

		struct DrawUiPassData
		{
			RGTextureHandle output{};
		};

		renderGraph.AddRasterPass<DrawUiPassData>(
			"DrawUI",
			[&](RenderGraphBuilder& builder, DrawUiPassData& passData)
			{
				passData.output = builder.UseColorTarget(backBuffer, rhi::RenderTargetAction::Clear_Store, LinearColor{ 0.39f, 0.58f, 0.93f, 1.0f });
			},
			[](const RenderGraphRegistry& /*registry*/, const DrawUiPassData& /*passData*/, rhi::CommandContext& /*commandContext*/)
			{
				// @TODO: UIウィジェットの描画。
			});

		renderGraph.Compile();

		rhi::CommandContext* commandContext{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
		renderGraph.Execute(*commandContext);

		rhi::CommandContext* contexts[]{ commandContext };
		_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts);

		swapChain->Present(1);
	}
}
