#include <ZnUi/UiRenderer.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <filesystem>

namespace zen
{
	UiRenderer::UiRenderer(rhi::Device* device)
		: _device{ device }
		, _resourcePool{ std::make_unique<RenderGraphResourcePool>(*device) }
		, _profiler{ std::make_unique<RenderGraphProfiler>(*device) }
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
		// MaxFramesInFlight前のフレームのGPU時間を回収する。
		_profiler->BeginFrame();

		if (auto iter = _windowToViewport.find(window); iter != _windowToViewport.end())
		{
			DrawWindow_RenderThread(iter->second.get());
		}
		_resourcePool->EndFrame();
	}

	void UiRenderer::DrawWindow_RenderThread(rhi::SwapChain* swapChain)
	{
		const rhi::TextureHandle backBufferTexture{ swapChain->GetCurrentBackBuffer() };
		const rhi::TextureDesc& backBufferDesc{ _device->GetTextureDesc(backBufferTexture) };

		RenderGraph renderGraph{ *_device, *_resourcePool, _profiler.get() };

		// バックバッファをインポートする。前フレームの内容は不要なのでUndefined(破棄)、
		// グラフ終了時にPresent可能な状態へ遷移させる。
		const RGTextureHandle backBuffer{ renderGraph.ImportTexture(
			"BackBuffer",
			backBufferTexture,
			backBufferDesc,
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Present) };

		struct DrawUiPassData
		{
			RGTextureHandle output{};
		};

		const DrawUiPassData& drawUi{ renderGraph.AddRasterPass<DrawUiPassData>(
			"DrawUI",
			[&](RenderGraphBuilder& builder, DrawUiPassData& passData)
			{
				passData.output = builder.UseColorTarget(backBuffer, rhi::RenderTargetAction::Clear_Store, LinearColor{ 0.39f, 0.58f, 0.93f, 1.0f });
			},
			[](const RenderGraphRegistry& /*registry*/, const DrawUiPassData& /*passData*/, rhi::CommandContext& /*commandContext*/)
			{
				// @TODO: UIウィジェットの描画。
			}) };

		// @TODO Remove: 非同期コンピュート + トランジェント(エイリアシング)の動作検証用の往復コピー。
		// バックバッファ → トランジェント(コンピュートキュー) → バックバッファ(グラフィックスキュー)。
		// 視覚的な結果は変わらない。
		rhi::TextureDesc transientDesc{ backBufferDesc };
		transientDesc.usage = rhi::TextureUsage::CopySource | rhi::TextureUsage::CopyDestination;
		const RGTextureHandle transient{ renderGraph.CreateTexture("UiCopyRoundTrip", transientDesc) };

		struct CopyPassData
		{
			RGTextureHandle src{};
			RGTextureHandle dst{};
		};

		const auto copyExecute = [](const RenderGraphRegistry& registry, const CopyPassData& passData, rhi::CommandContext& commandContext)
		{
			commandContext.CopyTexture(registry.GetTexture(passData.dst), registry.GetTexture(passData.src));
		};

		const CopyPassData& copyOut{ renderGraph.AddAsyncCopyPass<CopyPassData>(
			"CopyBackBufferToTransient",
			[&](RenderGraphBuilder& builder, CopyPassData& passData)
			{
				passData.src = builder.Read(drawUi.output, rhi::PipelineAccess::CopySrc);
				passData.dst = builder.Write(transient, rhi::PipelineAccess::CopyDst);
			},
			copyExecute) };

		renderGraph.AddCopyPass<CopyPassData>(
			"CopyTransientToBackBuffer",
			[&](RenderGraphBuilder& builder, CopyPassData& passData)
			{
				passData.src = builder.Read(copyOut.dst, rhi::PipelineAccess::CopySrc);
				passData.dst = builder.Write(copyOut.src, rhi::PipelineAccess::CopyDst);
			},
			copyExecute);

		renderGraph.Compile();

		// グラフ構造をダンプする(Tools/RenderGraphViewerでHTML可視化できる)。
		// GPU時間(gpuTimings)が回収できるよう、数フレーム流してからダンプする。
		static uint32_t s_frameIndex{ 0 };
		if (++s_frameIndex == 10)
		{
			std::error_code errorCode{};
			std::filesystem::create_directories("Saved", errorCode);
			renderGraph.ExportJson("Saved/RenderGraphDump.json");
		}

		renderGraph.Execute();

		swapChain->Present(1);
	}
}
