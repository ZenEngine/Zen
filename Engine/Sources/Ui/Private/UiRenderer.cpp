#include <ZnUi/UiRenderer.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnUi/ImGuiRenderer.h>
#include "ConsoleWindow.h"
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <imgui.h>
#include <cstdio>

namespace
{
	[[nodiscard]] zen::CursorShape ToCursorShape(ImGuiMouseCursor cursor)
	{
		switch (cursor)
		{
		case ImGuiMouseCursor_Arrow:      return zen::CursorShape::Arrow;
		case ImGuiMouseCursor_TextInput:  return zen::CursorShape::TextInput;
		case ImGuiMouseCursor_ResizeAll:  return zen::CursorShape::ResizeAll;
		case ImGuiMouseCursor_ResizeNS:   return zen::CursorShape::ResizeNS;
		case ImGuiMouseCursor_ResizeEW:   return zen::CursorShape::ResizeEW;
		case ImGuiMouseCursor_ResizeNESW: return zen::CursorShape::ResizeNESW;
		case ImGuiMouseCursor_ResizeNWSE: return zen::CursorShape::ResizeNWSE;
		case ImGuiMouseCursor_Hand:       return zen::CursorShape::Hand;
		case ImGuiMouseCursor_NotAllowed: return zen::CursorShape::NotAllowed;
		default:                          return zen::CursorShape::None; // ImGuiMouseCursor_None
		}
	}

	void DrawStatsOverlay(const zen::RenderGraphProfiler& profiler, uint32_t renderWidth, uint32_t renderHeight, bool showGpu)
	{
		const ImGuiIO& io{ ImGui::GetIO() };
		const float frameMs{ io.DeltaTime * 1000.0f };
		const float fps{ io.Framerate };

		double gpuMs{ 0.0 };
		for (const zen::RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
		{
			gpuMs += timing.milliseconds;
		}

		const ImGuiViewport* viewport{ ImGui::GetMainViewport() };
		ImDrawList* drawList{ ImGui::GetForegroundDrawList() };
		const ImU32 shadowColor{ IM_COL32(0, 0, 0, 220) };
		const ImU32 frameColor{ frameMs < 16.7f ? IM_COL32(120, 255, 120, 255)
			: (frameMs < 33.4f ? IM_COL32(255, 230, 90, 255) : IM_COL32(255, 100, 100, 255)) };
		const ImU32 gpuColor{ gpuMs < 16.7 ? IM_COL32(120, 255, 120, 255)
			: (gpuMs < 33.4 ? IM_COL32(255, 230, 90, 255) : IM_COL32(255, 100, 100, 255)) };

		char fpsLine[128]{};
		char resolutionLine[96]{};
		char cpuLine[96]{};
		char gpuLine[96]{};
		std::snprintf(fpsLine, sizeof(fpsLine), "%.1f FPS", fps);
		std::snprintf(resolutionLine, sizeof(resolutionLine), "%ux%u", renderWidth, renderHeight);
		std::snprintf(cpuLine, sizeof(cpuLine), "CPU %.2f ms", frameMs);
		std::snprintf(gpuLine, sizeof(gpuLine), "GPU %.2f ms", gpuMs);

		const float blockWidth{ 180.0f };
		const float rightMargin{ 24.0f };
		const float top{ viewport->WorkPos.y + viewport->WorkSize.y * 0.25f };
		const float left{ viewport->WorkPos.x + viewport->WorkSize.x - blockWidth - rightMargin };
		const float lineHeight{ ImGui::GetTextLineHeightWithSpacing() };
		const auto drawText =
			[drawList, left, shadowColor](float y, const char* text, ImU32 color)
			{
				const ImVec2 position{ left, y };
				drawList->AddText(ImVec2{ position.x + 1.0f, position.y + 1.0f }, shadowColor, text);
				drawList->AddText(position, color, text);
			};

		drawText(top, fpsLine, frameColor);
		drawText(top + lineHeight, resolutionLine, frameColor);
		drawText(top + lineHeight * 2.0f, cpuLine, frameColor);
		if (showGpu)
		{
			drawText(top + lineHeight * 3.0f, gpuLine, gpuColor);
		}
	}
	// @TODO Remove: コンソール検証用のデモCVar/コマンド。
	// Uiモジュールの.cppに静的定義 → whole-archiveにより登録が保持されるかの検証も兼ねる。
	zen::CVarFloat g_cvarClearR{ u8"ui.clearColor.r", 0.39f, u8"背景クリア色 R", zen::CVarFlags::None };
	zen::CVarFloat g_cvarClearG{ u8"ui.clearColor.g", 0.58f, u8"背景クリア色 G" };
	zen::CVarFloat g_cvarClearB{ u8"ui.clearColor.b", 0.93f, u8"背景クリア色 B" };
	zen::CVarBool g_cvarShowDemo{ u8"ui.showImGuiDemo", false, u8"ImGuiデモウィンドウを表示" };
	zen::CVarBool g_cvarStatsFps{ u8"stats.FPS", true, u8"Show frame rate and render resolution" };
	zen::CVarBool g_cvarStatsGpu{ u8"stats.GPU", false, u8"Show GPU frame cost" };
	zen::CVarBool g_cvarVSync{ u8"r.vsync", true, u8"Present時にVSyncを待つ。falseならDXGI_PRESENT_ALLOW_TEARINGを許可" };

	enum class ConsoleDisplayMode
	{
		Closed,
		CompactBottom,
		DrawerTop,
	};

	ConsoleDisplayMode g_consoleMode{ ConsoleDisplayMode::Closed };
	zen::ConsoleCommand g_cmdToggleConsole{ u8"console.toggle", u8"コンソールの表示/非表示",
		[](zen::Span<const zen::StringView>)
		{
			switch (g_consoleMode)
			{
			case ConsoleDisplayMode::Closed:
				g_consoleMode = ConsoleDisplayMode::CompactBottom;
				break;
			case ConsoleDisplayMode::CompactBottom:
				g_consoleMode = ConsoleDisplayMode::DrawerTop;
				break;
			case ConsoleDisplayMode::DrawerTop:
				g_consoleMode = ConsoleDisplayMode::Closed;
				break;
			}
		} };

	// RenderGraph構造のダンプは常時実行せず、コンソールコマンドで要求した次フレームに1回だけ行う
	// (描画ループ内の同期ファイルI/Oによる起動直後ヒッチを避けるため)。
	bool g_dumpRenderGraph{ false };
	zen::ConsoleCommand g_cmdDumpRenderGraph{ u8"rendergraph.dump",
		u8"次フレームのRenderGraph構造を Saved/RenderGraphDump.json へ出力(Tools/RenderGraphViewerで可視化)",
		[](zen::Span<const zen::StringView>) { g_dumpRenderGraph = true; } };
}

namespace zen
{
	UiRenderer::UiRenderer(rhi::Device* device)
		: _device{ device }
		, _resourcePool{ std::make_unique<RenderGraphResourcePool>(*device) }
		, _profiler{ std::make_unique<RenderGraphProfiler>(*device) }
		, _console{ std::make_unique<ConsoleWindow>() }
	{
	}

	UiRenderer::~UiRenderer() = default;

	void UiRenderer::AddFeature(IRenderFeature* feature)
	{
		if (feature != nullptr)
		{
			_features.push_back(feature);
		}
	}

	void UiRenderer::SetView(const Matrix44f& view, float fovYRadians, float nearPlane)
	{
		_view = view;
		_viewFovYRadians = fovYRadians;
		_viewNearPlane = nearPlane;
	}

	void UiRenderer::OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight)
	{
		for (const auto& [uiWindow, swapChain] : _windowToViewport)
		{
			if (uiWindow->GetPlatformWindow() != &window)
			{
				continue;
			}
			// リサイズドラッグ中はWM_SIZEがまとめて届くため、同サイズはスキップする。
			const rhi::SwapChainDesc& desc{ swapChain->GetDesc() };
			if (desc.width != newWidth || desc.height != newHeight)
			{
				swapChain->Resize(newWidth, newHeight);
			}
			return;
		}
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

		// 最初のウィンドウでImGuiを初期化する。
		// @TODO: 複数ウィンドウ対応(マルチビューポート)。
		if (!_imgui)
		{
			_imgui = std::make_unique<ImGuiRenderer>(*_device, platformWindow->GetDpiScale());
		}
	}

	void UiRenderer::DrawWindows(UiWindow* window)
	{
		// MaxFramesInFlight前のフレームのGPU時間を回収する。
		_profiler->BeginFrame();

		if (auto iter = _windowToViewport.find(window); iter != _windowToViewport.end())
		{
			DrawWindow_RenderThread(iter->second.get());

			// ImGuiが望むカーソル形状をHALウィンドウへ反映する(フレーム構築後に有効)。
			if (PlatformBaseWindow* platformWindow{ window->GetPlatformWindow() })
			{
				platformWindow->SetCursorShape(ToCursorShape(ImGui::GetMouseCursor()));
			}
		}
		_resourcePool->EndFrame();
	}

	void UiRenderer::
		DrawWindow_RenderThread(rhi::SwapChain* swapChain)
	{
		ZEN_PROFILE_ZONE_NAMED("UiRenderer::DrawWindow"); // CPUゾーン(プロファイル有効時のみ)

		// フレーム生成の先頭で待機可能スワップチェーンのゲートを待つ。
		// これによりCPUの待ちが「Present内の不定なタイミング」からここへ集約され、ペーシングが均される。
		{
			ZEN_PROFILE_ZONE_NAMED("WaitFrameLatency");
			const PlatformInstant waitStart{ PlatformInstant::Now() };
			swapChain->WaitForFrameLatency();
			ZEN_PROFILE_PLOT("FrameLatencyWaitMs", waitStart.ElapsedAsSeconds() * 1000.0);
		}

		const rhi::TextureHandle backBufferTexture{ swapChain->GetCurrentBackBuffer() };
		const rhi::TextureDesc& backBufferDesc{ _device->GetTextureDesc(backBufferTexture) };

		// ImGuiのUIを構築する(表示サイズはバックバッファ=物理ピクセル)。
		{
			ZEN_PROFILE_ZONE_NAMED("ImGui::NewFrame");
			_imgui->NewFrame(backBufferDesc.width, backBufferDesc.height);
		}
		if (g_cvarStatsFps.Get())
		{
			DrawStatsOverlay(*_profiler, backBufferDesc.width, backBufferDesc.height, g_cvarStatsGpu.Get());
		}
		if (g_cvarShowDemo.Get())
		{
			ImGui::ShowDemoWindow();
		}
		if (g_consoleMode != ConsoleDisplayMode::Closed)
		{
			bool consoleOpen{ true };
			_console->Draw(&consoleOpen, g_consoleMode == ConsoleDisplayMode::DrawerTop);
			if (!consoleOpen)
			{
				g_consoleMode = ConsoleDisplayMode::Closed;
			}
		}

		RenderGraph renderGraph{ *_device, *_resourcePool, _profiler.get() };

		// バックバッファをインポートする。前フレームの内容は不要なのでUndefined(破棄)、
		// グラフ終了時にPresent可能な状態へ遷移させる。
		const RGTextureHandle backBuffer{ renderGraph.ImportTexture(
			u8"BackBuffer",
			backBufferTexture,
			backBufferDesc,
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Present) };

		// scene 用デプスを宣言(reverse-Z: クリア値 0)。
		rhi::TextureDesc depthDesc{};
		depthDesc.width = backBufferDesc.width;
		depthDesc.height = backBufferDesc.height;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil;
		depthDesc.clearDepth = 0.0f;
		const RGTextureHandle sceneDepth{ renderGraph.CreateTexture(u8"SceneDepth", depthDesc) };

		// クリアパス: カラー(背景色)とデプスを一括クリアする(以降の feature は Load)。
		struct ClearPassData
		{
			RGTextureHandle color{};
			RGTextureHandle depth{};
		};
		const ClearPassData& cleared{ renderGraph.AddRasterPass<ClearPassData>(
			u8"ClearTargets",
			[&](RenderGraphBuilder& builder, ClearPassData& passData)
			{
				passData.color = builder.UseColorTarget(backBuffer, rhi::RenderTargetAction::Clear_Store,
					LinearColor{ g_cvarClearR.Get(), g_cvarClearG.Get(), g_cvarClearB.Get(), 1.0f });
				passData.depth = builder.UseDepthTarget(sceneDepth, rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
			},
			[](const RenderGraphRegistry& /*registry*/, const ClearPassData& /*passData*/, rhi::CommandContext& /*commandContext*/)
			{
				// クリアのみ(描画なし)。
			}) };

		// scene 機能群を寄与させる(UI が scene を所有しない。最新 color を連結)。
		// viewProj はカメラ(view)+ バックバッファ aspect で合成し、各 feature へ渡す。
		const float aspect{ backBufferDesc.height > 0
			? static_cast<float>(backBufferDesc.width) / static_cast<float>(backBufferDesc.height) : 1.0f };
		RGTextureHandle sceneColor{ cleared.color };
		const RenderFeatureView featureView{
			.width = backBufferDesc.width,
			.height = backBufferDesc.height,
			.viewProj = Matrix44f::PerspectiveInfiniteReverseRh(_viewFovYRadians, aspect, _viewNearPlane) * _view,
		};
		for (IRenderFeature* feature : _features)
		{
			sceneColor = feature->AddPasses(renderGraph, featureView, sceneColor, cleared.depth);
		}

		// ImGuiを最後にバックバッファへ重ねる。
		struct ImGuiPassData
		{
			RGTextureHandle output{};
		};
		ImGuiRenderer* imguiRenderer{ _imgui.get() };
		renderGraph.AddRasterPass<ImGuiPassData>(
			u8"ImGui",
			[&](RenderGraphBuilder& builder, ImGuiPassData& passData)
			{
				passData.output = builder.UseColorTarget(sceneColor, rhi::RenderTargetAction::Load_Store);
			},
			[imguiRenderer](const RenderGraphRegistry& /*registry*/, const ImGuiPassData& /*passData*/, rhi::CommandContext& commandContext)
			{
				imguiRenderer->Render(commandContext);
			});

		renderGraph.Compile();

		// グラフ構造のダンプ(コンソール `rendergraph.dump` 要求時のみ。Tools/RenderGraphViewerで可視化)。
		if (g_dumpRenderGraph)
		{
			g_dumpRenderGraph = false;
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const Path savedDirectory{ Paths::SavedDirectory() };
			files.MakeDirectoryTree(savedDirectory);
			const Path dumpPath{ PathOps::Combine(savedDirectory, u8"RenderGraphDump.json") };
			renderGraph.ExportJson(dumpPath.c_str());
		}

		renderGraph.Execute();

		{
			ZEN_PROFILE_ZONE_NAMED("Present");
			const uint32_t syncInterval{ g_cvarVSync.Get() ? 1u : 0u };
			ZEN_PROFILE_PLOT("PresentSyncInterval", static_cast<int64_t>(syncInterval));
			const PlatformInstant presentStart{ PlatformInstant::Now() };
			swapChain->Present(syncInterval);
			ZEN_PROFILE_PLOT("PresentMs", presentStart.ElapsedAsSeconds() * 1000.0);
		}
	}
}
