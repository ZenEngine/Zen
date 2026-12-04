#include <ZnUi/UiRenderer.h>
#include <optional>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnUi/ImGuiRenderer.h>
#include "ConsoleWindow.h"
#include "RenderGraphDebugWindow.h"
#include "UiBatchRenderer.h"
#include "GameUiFramePacket.h"
#include "UiFontAtlasUploader.h"
#include <ZnCore/Windows/WindowsInstant.h>
#include <ZnEngine/Viewport.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRenderCore/PassConstants.h>
// Fullscreen.slang の CompositePassConstants(b2)の生成ミラー。
#include <Passes/Fullscreen.PsComposite.g.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/ViewportRenderer.h>
#include <ZnRenderer/DisplayCompositor.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/DateTime.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnUi/UiApplication.h>
#include <imgui.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <vector>
// PNG 書き出し(TakeScreenShot)。実装は本 .cpp で 1 回だけ展開する。
// stb 内部の sprintf が C4996(警告=エラー)に当たるため、サードパーティに限り抑制する。
#define STB_IMAGE_WRITE_IMPLEMENTATION
#pragma warning(push)
#pragma warning(disable : 4996)
#include <stb_image_write.h>
#pragma warning(pop)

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

	// passFilter = stats.GPU.Filter(パス名に含まれる部分文字列。空 = 全パス。1080p では 20 行しか見えないので絞る用)。
	void DrawStatsOverlay(const zen::RenderGraphProfiler& profiler, uint32_t renderWidth, uint32_t renderHeight, bool showPassTimings,
		const char* passFilter)
	{
		const ImGuiIO& io{ ImGui::GetIO() };
		const float frameMs{ io.DeltaTime * 1000.0f };
		const float fps{ io.Framerate };

		// GPU 時間 = フレームの最初のタイムスタンプ → 最後のタイムスタンプ(壁時計スパン)。
		// パス合計と違い async compute で重なった時間を二重計上しない「実際に掛かった時間」。
		const double gpuMs{ profiler.GetLatestGpuFrameMs() };

		const ImGuiViewport* viewport{ ImGui::GetMainViewport() };
		ImDrawList* drawList{ ImGui::GetForegroundDrawList() };
		const ImU32 shadowColor{ IM_COL32(0, 0, 0, 220) };
		const auto costColor = [](double ms)
		{
			return ms < 16.7 ? IM_COL32(120, 255, 120, 255)
				: (ms < 33.4 ? IM_COL32(255, 230, 90, 255) : IM_COL32(255, 100, 100, 255));
		};
		const ImU32 frameColor{ costColor(frameMs) };
		const ImU32 gpuColor{ costColor(gpuMs) };

		char fpsLine[128]{};
		char resolutionLine[96]{};
		char cpuLine[96]{};
		char gpuLine[96]{};
		std::snprintf(fpsLine, sizeof(fpsLine), "%.1f FPS", fps);
		std::snprintf(resolutionLine, sizeof(resolutionLine), "%ux%u", renderWidth, renderHeight);
		std::snprintf(cpuLine, sizeof(cpuLine), "CPU %.2f ms", frameMs);
		std::snprintf(gpuLine, sizeof(gpuLine), "GPU %.2f ms", gpuMs);

		const float blockWidth{ showPassTimings ? 300.0f : 180.0f };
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
		drawText(top + lineHeight * 3.0f, gpuLine, gpuColor);

		// stats.GPU: パス別の内訳(実行順)。同名パス(カスケード等)は行が分かれる。
		if (showPassTimings)
		{
			float y{ top + lineHeight * 4.5f };
			for (const zen::RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
			{
				const char* passName{ reinterpret_cast<const char*>(timing.passName.GetData()) };
				if (passFilter != nullptr && passFilter[0] != '\0' && std::strstr(passName, passFilter) == nullptr)
				{
					continue;
				}
				char passLine[160]{};
				std::snprintf(passLine, sizeof(passLine), "%-24s %6.3f ms", passName, timing.milliseconds);
				drawText(y, passLine, costColor(timing.milliseconds * 8.0)); // 2ms 超で黄、4ms 超で赤
				y += lineHeight;
			}
		}
	}
	// 窓の背景色(sRGB)。viewport が覆わない所に見える。
	const zen::LinearColor kWindowClearColorSrgb{ 0.39f, 0.58f, 0.93f, 1.0f };

	// @TODO Remove: コンソール検証用のデモCVar/コマンド。
	// Uiモジュールの.cppに静的定義 → whole-archiveにより登録が保持されるかの検証も兼ねる。
	zen::CVarBool g_cvarShowDemo{ u8"ui.showImGuiDemo", false, u8"ImGuiデモウィンドウを表示" };
	zen::CVarBool g_cvarStatsFps{ u8"stats.FPS", true, u8"FPS/解像度/CPU/GPU(壁時計)を表示" };
	zen::CVarBool g_cvarStatsGpu{ u8"stats.GPU", false, u8"パス別の GPU 時間内訳を表示(合計は stats.FPS 側)" };
	zen::CVarString g_cvarStatsGpuFilter{ u8"stats.GPU.Filter", u8"", u8"stats.GPU の表示をパス名にこの文字列を含むものだけに絞る(空 = 全パス)" };
	// 既定 OFF。ウィンドウが複数ある(エディタ+アセットプレビュー等)と、窓ごとの Present が同一スレッドで
	// 順に vblank 待ちに入り、開いた瞬間にアプリ全体のフレームレートが落ちる。ペーシングは vsync ではなく
	// フレームリミッタ(r.MaxFPS)が単一の決定として担う。vsync は窓によらず一様に適用する。
	zen::CVarBool g_cvarVSync{ u8"r.VSync", false, u8"Present時にVSyncを待つ。falseならDXGI_PRESENT_ALLOW_TEARINGを許可(ペーシングは r.MaxFPS)" };

	// ---- HDR 出力(Docs/Design/HdrOutput.md §2)。既定は SDR = 従来と同じ経路。 ----
	zen::CVarInt g_cvarHdrOutput{ u8"r.HDR.Output", 0,
		u8"HDR 出力: 0=SDR 1=scRGB(FP16) 2=HDR10(PQ)。ディスプレイの HDR が OS で有効なときだけ効く(r.HDR.AllowOnSdrDisplay)" };
	zen::CVarBool g_cvarHdrAllowOnSdrDisplay{ u8"r.HDR.AllowOnSdrDisplay", false,
		u8"OS の HDR が無効なディスプレイでも HDR の経路で出す(検証用。表示は DWM が SDR へ切り詰める)" };
	zen::CVarFloat g_cvarHdrPeakNits{ u8"r.HDR.PeakNits", 0.0f,
		u8"HDR のピーク輝度(nits)。0 = ディスプレイの申告値(取れなければ 1000)" };
	zen::CVarFloat g_cvarHdrPaperWhiteNits{ u8"r.HDR.PaperWhiteNits", 0.0f,
		u8"HDR 表示で SDR の白(UI・オーバーレイ)を置く明るさ(nits)。0 = OS の SDR コンテンツの明るさ(取れなければ 200)" };
	// SDR のバックバッファの bit 数(Docs/Design/HdrOutput.md §11)。10 = R10G10B10A2(符号化はシェーダ。シーンの FinalColor も
	// 10 bit で作る)。既定は 8 bit のまま(10 bit を既定にするかは実機で見てから決める)。
	zen::CVarInt g_cvarSdrOutputBits{ u8"r.Output.SdrBits", 8,
		u8"SDR 出力の bit 数: 8 = B8G8R8A8(既定)/ 10 = R10G10B10A2。窓のバックバッファとシーンの最終出力の形式。HDR 表示では使わない" };

	enum class ConsoleDisplayMode
	{
		Closed,
		CompactBottom,
		DrawerTop,
	};

#if !ZEN_BUILD_RETAIL
	// スクリーンショット(開発機能。Retail には無い): 合成結果(UI 込み)を Saved/ScreenShots へ PNG 保存する。
	// 引数: [ファイル名](省略時はタイムスタンプ名)。F9 の既定ショートカット(UiApplication)とエディタのボタンもこれを叩く。
	zen::ConsoleCommand g_cmdTakeScreenshot{ u8"TakeScreenShot", u8"合成結果を ProjectSaved/ScreenShots へ PNG 保存。引数: [ファイル名]",
		[](zen::Span<const zen::StringView> args)
		{
			if (zen::UiApplication* app{ zen::UiApplication::GetInstance() })
			{
				if (zen::UiRenderer* renderer{ app->GetRenderer() })
				{
					renderer->RequestScreenshot(args.size() > 0 ? args[0] : zen::StringView{});
				}
			}
		} };
#endif

	// スクリーンショット完了通知フック(合成ルートで設定)。ゲームスレッドからのみ触る前提でロックなし。
	zen::UiRenderer::ScreenshotNotifier g_screenshotNotifier{ nullptr };
	void* g_screenshotNotifierUser{ nullptr };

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

	// RenderGraph の実機 introspection パネル(パス一覧 + culled 可視化 + リソース + ヒープレイアウト)。
	// 表示中だけ Compile 後にスナップショットを取る(非表示時はコストゼロ)。
	bool g_renderGraphDebugOpen{ false };
	zen::ConsoleCommand g_cmdRenderGraphDebug{ u8"rendergraph.debug",
		u8"RenderGraph デバッグパネルの表示/非表示(パス/culled/リソース/ヒープレイアウト)",
		[](zen::Span<const zen::StringView>) { g_renderGraphDebugOpen = !g_renderGraphDebugOpen; } };
}

namespace zen
{
	UiRenderer::UiRenderer(rhi::Device* device)
		: _device{ device }
		, _profiler{ std::make_unique<RenderGraphProfiler>(*device) }
		, _console{ std::make_unique<ConsoleWindow>() }
	{
	}

	UiRenderer::~UiRenderer()
	{
		// バックエンド(PSO/テクスチャ表)を先に落としてからコンテキストを壊す。
		// ImGuiRenderer の後始末はカレントコンテキスト下で行う必要がある(フォント atlas 参照)。
		// GameUi は ImGuiRenderer& を保持しているので**先に**落とす(メンバの破棄順はこの本体より後)。
		_gameUi.reset();
		for (auto& [window, entry] : _windowImGui)
		{
			{
				const ImGuiContextScope scope{ entry.context };
				entry.renderer.reset();
			}
			ImGui::DestroyContext(entry.context);
		}
		_windowImGui.clear();
		if (_device != nullptr && _compositePipeline.IsValid())
		{
			_device->DestroyPipeline(_compositePipeline);
		}
		if (_device != nullptr && _compositePipeline10Bit.IsValid())
		{
			_device->DestroyPipeline(_compositePipeline10Bit);
		}
		// 未回収の capture readback を解放(rhi の遅延破棄に乗る)。
		if (_device != nullptr)
		{
			for (const PendingViewportCapture& capture : _pendingCaptures)
			{
				_device->DestroyBuffer(capture.readback);
			}
		}
	}

	void UiRenderer::EnsureCompositePipeline()
	{
		if (_compositePipeline.IsValid() || _renderSystem == nullptr)
		{
			return;
		}
		// オフスクリーン color を backbuffer へ 1:1 コピーする合成 PSO(Fullscreen VS + PsComposite)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = _renderSystem->GetShaderLibrary().GetBytecode("Passes.Fullscreen", "VsFullscreen");
		desc.pixelShader = _renderSystem->GetShaderLibrary().GetBytecode("Passes.Fullscreen", "PsComposite");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.debugName = u8"CompositePipeline";
		_compositePipeline = _device->CreateGraphicsPipeline(desc);
		desc.colorFormats[0] = rhi::TextureFormat::R10G10B10A2_Unorm; // SDR の 10 bit のバックバッファ
		desc.debugName = u8"CompositePipeline10Bit";
		_compositePipeline10Bit = _device->CreateGraphicsPipeline(desc);
	}

	void UiRenderer::OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight)
	{
		// スワップチェーンの作り直し = 描画側の所有物の寿命操作(描画の連鎖が、この窓へ描き終えてから)。
		const RenderSceneBarrierScope barrier{};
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
		// 窓の一覧とスワップチェーンの表は描画の連鎖が読む = 追加は寿命操作(描画の連鎖が終わってから)。
		const RenderSceneBarrierScope barrier{};
		// 冪等: 再表示(Hide→Show)で二重生成しない(swapchain は窓の寿命で 1 個)。
		if (_windowToViewport.contains(&window))
		{
			return;
		}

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
			.waitable = window.IsSwapChainWaitable(), // ペーシングゲートはメイン窓 1 本(プレビューは false)
		};

		_windowToViewport.emplace(&window, _device->CreateSwapChain(swapChainDesc));

		// ---- 窓ごとの ImGui コンテキスト+バックエンド。 ----
		// 最初の窓がエディタオーバーレイ(console/stats/GameUi)を載せる窓になる。それ以外の窓は
		// SetWindowImGuiDraw のフックだけを描く(プレビュー窓の統計オーバーレイ等)。
		if (_windowImGui.find(&window) == _windowImGui.end())
		{
			const bool first{ _windowImGui.empty() };
			if (first)
			{
				ImGuiRenderer::SetupAllocator(); // プロセス全体。最初の CreateContext より前に 1 回
			}
			WindowImGui entry{};
			entry.context = ImGui::CreateContext();
			{
				const ImGuiContextScope scope{ entry.context };
				entry.renderer = std::make_unique<ImGuiRenderer>(
					*_device, entry.context, platformWindow->GetDpiScale());
			}
			if (first)
			{
				_overlayWindow = &window;
				// メイン窓のコンテキストはカレントに**据え置く**。ImGuiInputBackend と
				// UiBatchRenderer はフレームの外/記録スレッドでカレントを引くため、既定の宛先が要る。
				// 2 つ目以降の窓で操作可能な ImGui が必要になったら、入力側にイベントの窓 →
				// コンテキスト解決を入れること(それまでは読み取り専用オーバーレイのみ)。
				ImGui::SetCurrentContext(entry.context);
			}
			_windowImGui.emplace(&window, std::move(entry));
		}
	}

	void UiRenderer::SetWindowImGuiDraw(UiWindow& window, const ImGuiWindowDraw draw, void* const user)
	{
		const auto it{ _windowImGui.find(&window) };
		ZEN_CHECK_MSG(it != _windowImGui.end(),
			u8"SetWindowImGuiDraw: CreateViewport 前の窓には設定できない");
		it->second.draw = draw;
		it->second.drawUser = user;
	}

	void UiRenderer::SetWindowGameUiSource(UiWindow& window, const ui::UiDrawList* const drawList, const float contentScale,
		const Vector2f origin)
	{
		if (drawList == nullptr)
		{
			_windowGameUiSources.erase(&window);
			return;
		}
		_windowGameUiSources[&window] = WindowGameUiSource{ drawList, contentScale, origin };
	}

	namespace
	{
		/** 配列をフレームパケットのメモリへ写す(寿命 = 退役まで)。 */
		template<class T>
		[[nodiscard]] Span<const T> CopyToPackets(FramePacketSet& packets, const Span<const T> source)
		{
			if (source.empty())
			{
				return {};
			}
			const Span<T> copy{ packets.AllocateArray<T>(source.size()) };
			std::memcpy(copy.data(), source.data(), source.size_bytes());
			return Span<const T>{ copy.data(), copy.size() };
		}

		void AddGameUiFramePacket(FramePacketSet& packets, const void* const window, const ui::UiDrawList& drawList,
			const float contentScale, const Vector2f origin)
		{
			if (drawList.IsEmpty())
			{
				return; // 描く物が無い窓には置かない(無い = その窓にゲーム UI は無い)
			}
			FramePacketWriter<GameUiFramePacket> gameUi{ packets.Create<GameUiFramePacket>(FrameWindowKey::Of(window)) };
			gameUi->vertices = CopyToPackets(packets, drawList.Vertices());
			gameUi->indices = CopyToPackets(packets, drawList.Indices());
			gameUi->commands = CopyToPackets(packets, drawList.Commands());
			gameUi->shapes = CopyToPackets(packets, drawList.Shapes());
			gameUi->contentScale = contentScale;
			gameUi->origin = origin;
		}
	}

	void UiRenderer::BuildGameUiFramePackets(FramePacketSet& packets)
	{
		// フォントアトラス: まだ渡していないページと、書き換わったページの画素をページ全体で写す(グリフが足された時だけ起きる)。
		if (_gameUiFontAtlas != nullptr)
		{
			const Span<ui::UiFontAtlasPage> pages{ _gameUiFontAtlas->GetAtlasPages() };
			uint32_t updateCount{ 0 };
			for (std::size_t i{ 0 }; i < pages.size(); ++i)
			{
				updateCount += (i >= _gameUiFontAtlasPagesPublished || pages[i].dirty) ? 1u : 0u;
			}
			if (updateCount > 0)
			{
				const Span<UiFontAtlasPageUpdate> updates{ packets.AllocateArray<UiFontAtlasPageUpdate>(updateCount) };
				uint32_t next{ 0 };
				for (std::size_t i{ 0 }; i < pages.size(); ++i)
				{
					ui::UiFontAtlasPage& page{ pages[i] };
					if (i < _gameUiFontAtlasPagesPublished && !page.dirty)
					{
						continue;
					}
					ZEN_ASSERT(page.textureId == UiFontAtlasUploader::kFirstTextureId + static_cast<uint32_t>(i));
					UiFontAtlasPageUpdate& update{ *new (&updates[next++]) UiFontAtlasPageUpdate{} };
					update.pageIndex = static_cast<uint32_t>(i);
					update.width = page.width;
					update.height = page.height;
					update.pixels = CopyToPackets(packets, Span<const uint8_t>{ page.pixels.GetData(), static_cast<size_t>(page.width) * page.height * 4 });
					page.ClearDirty();
				}
				_gameUiFontAtlasPagesPublished = (std::max)(_gameUiFontAtlasPagesPublished, static_cast<uint32_t>(pages.size()));
				packets.Create<UiFontAtlasFramePacket>()->pages = Span<const UiFontAtlasPageUpdate>{ updates.data(), updates.size() };
			}
		}

		// オーバーレイ窓 = UiSystem のメインの DrawList。それ以外の窓 = 窓サーフェスの DrawList。
		if (_overlayWindow != nullptr && _gameUiDrawList != nullptr)
		{
			AddGameUiFramePacket(packets, _overlayWindow, *_gameUiDrawList, _gameUiContentScale, Vector2f{});
		}
		for (const auto& [window, source] : _windowGameUiSources)
		{
			if (window != _overlayWindow && source.drawList != nullptr)
			{
				AddGameUiFramePacket(packets, window, *source.drawList, source.contentScale, source.origin);
			}
		}
	}

	void UiRenderer::BeginFrame(const Span<UiWindow* const> windowsToDraw)
	{
		// 窓を持たない viewport の撮影を相乗りさせる窓: オーバーレイ窓が描かれるならそれ(今までと同じ)。オーバーレイ窓が
		// 隠れているフレーム(埋め込み先のエディタが別のタブを前に出している)は、最初に描く窓。どの窓も描かないなら撮れない。
		_windowlessCaptureHost = nullptr;
		for (UiWindow* const window : windowsToDraw)
		{
			if (_windowToViewport.find(window) == _windowToViewport.end())
			{
				continue; // 描画先を持たない窓(DrawWindow が何もしない)
			}
			if (window == _overlayWindow)
			{
				_windowlessCaptureHost = window;
				break;
			}
			if (_windowlessCaptureHost == nullptr)
			{
				_windowlessCaptureHost = window;
			}
		}
		// MaxFramesInFlight前のフレームのGPU時間を回収する。
		_profiler->BeginFrame();
		HarvestCompletedCaptures(); // 前フレームまでに GPU 完了した capture を回収する(ゲーム側へはフレーム駆動側が CollectCaptureResults で引き取って配る)
		_capturedThisFrame.clear();
		// ゲーム UI のフォントアトラスの変更を GPU へ反映する(このフレームの入力に載っていれば)。窓を描く前・単一スレッド。
		// 窓が描けないフレーム(最小化など)でも反映する = 更新を取りこぼさない(ゲーム側は渡した時点で「渡し済み」にしている)。
		if (_framePackets != nullptr)
		{
			if (const UiFontAtlasFramePacket* const atlas{ _framePackets->Find<UiFontAtlasFramePacket>() })
			{
				if (_gameUiFontAtlasUploader == nullptr)
				{
					_gameUiFontAtlasUploader = std::make_unique<UiFontAtlasUploader>(*_device);
				}
				_gameUiFontAtlasUploader->Apply(atlas->pages);
				_framePackets->MarkApplied(*atlas); // 変更は「ちょうど 1 回適用」の印を付ける
			}
		}
	}

	void UiRenderer::DrawWindow(UiWindow* window)
	{
		if (auto iter = _windowToViewport.find(window); iter != _windowToViewport.end())
		{
			DrawWindow_RenderThread(iter->second.get(), *window);

			// カーソル形状は UI の構築の後段(BuildWindowUi = ゲーム側)が決める。ここ(描画)は ImGui の状態を読まない。
		}
	}

	void UiRenderer::EndFrame()
	{
		// RenderGraph の一時リソースのプールのフレーム末は RenderSystem::EndRenderFrame(下)が行う(プールの持ち主)。
		// このフレームの描画中に GPU 完了したものも拾う(ゲーム側の受け取りは次 tick の PreRender = 待ちを 1 フレーム縮める)。
		HarvestCompletedCaptures();
		// 全窓の Execute が済んだ = 描画側のフレーム末。prevTransform 追従と retire 済み GPU 実体の破棄は
		// 「描画がこのフレームを処理し終えた後」の仕事なので、ゲーム側の PostRender ではなくここが駆動する。
		if (_renderSystem != nullptr)
		{
			_renderSystem->EndRenderFrame();
		}
	}

	void UiRenderer::GatherViewportDrawItems(std::vector<ViewportDrawItem>& out) const
	{
		for (const auto& [window, items] : _windowDrawItems)
		{
			out.insert(out.end(), items.begin(), items.end());
		}
	}

	void UiRenderer::SetViewportDrawItems(UiWindow& window, Span<const ViewportDrawItem> items)
	{
		// リスト順=合成順(先頭が下)。発行側の paint 走査順がそのまま重なり順なので並べ替えない。
		_windowDrawItems[&window].assign(items.begin(), items.end());
	}

	void UiRenderer::SetScreenshotNotifier(const ScreenshotNotifier notifier, void* const user)
	{
		g_screenshotNotifier = notifier;
		g_screenshotNotifierUser = user;
	}

	void UiRenderer::RequestScreenshot(StringView fileName, const UiWindow* window)
	{
		_screenshotRequested = true;
		_screenshotRequestName = String{ fileName };
		_screenshotWindow = window;
	}

	bool UiRenderer::IsCaptureInFlight(const ViewportId id) const noexcept
	{
		for (const PendingViewportCapture& capture : _pendingCaptures)
		{
			if (capture.id == id)
			{
				return true; // 読み戻し中
			}
		}
		for (const CompletedViewportCapture& capture : _harvestedCaptures)
		{
			if (capture.id == id)
			{
				return true; // 回収済みで、まだフレーム駆動側に引き取られていない
			}
		}
		return false;
	}

	void UiRenderer::CollectCaptureResults(FrameResults& results)
	{
		for (CompletedViewportCapture& capture : _harvestedCaptures)
		{			results.captures.push_back(FrameResults::Capture{ capture.id, std::move(capture.result) });
		}
		_harvestedCaptures.clear();
	}

	void UiRenderer::HarvestCompletedCaptures()
	{
		for (size_t i = 0; i < _pendingCaptures.size();)
		{
			PendingViewportCapture& capture{ _pendingCaptures[i] };
			if (!capture.submitted || !_device->IsSyncPointReached(capture.sync))
			{
				++i;
				continue;
			}
			CompletedViewportCapture completed{};
			completed.id = capture.id;
			completed.result.width = capture.width;
			completed.result.height = capture.height;
			completed.result.rowPitchInBytes = capture.rowPitch;
			const auto* mapped{ static_cast<const std::byte*>(_device->GetMappedAddress(capture.readback)) };
			const size_t bytes{ static_cast<size_t>(capture.rowPitch) * capture.height };
			completed.result.pixels.assign(mapped, mapped + bytes);
			if (capture.format == rhi::TextureFormat::R10G10B10A2_Unorm)
			{
				// 受け手(サムネイル・viewport.screenshot)の約束は BGRA8 のまま。10 bit は決まった整数の式で 8 bit へ落とす。
				for (uint32_t y{ 0 }; y < capture.height; ++y)
				{
					uint8_t* const row{ reinterpret_cast<uint8_t*>(completed.result.pixels.data()) + static_cast<size_t>(y) * capture.rowPitch };
					ConvertRgb10A2ToBgra8(row, row, capture.width);
				}
			}
			_device->DestroyBuffer(capture.readback);
			_harvestedCaptures.push_back(std::move(completed));
			_pendingCaptures.erase(_pendingCaptures.begin() + static_cast<ptrdiff_t>(i));
		}
	}

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogScreenshot, Info, All);

	// backbuffer(Present 状態・合成 + UI 済み)を同期コピーで CPU へ読み戻し、即 PNG へ書き出す。
	// グラフ外で完結させる(RhiTestFixture::ReadbackRgba8 と同じ実績パターン)。Present の直前に呼ぶこと。
	void UiRenderer::CaptureScreenshot(rhi::TextureHandle backBuffer)
	{
		const rhi::TextureDesc& desc{ _device->GetTextureDesc(backBuffer) };
		const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(backBuffer, 0) };
		const uint32_t width{ desc.width };
		const uint32_t height{ desc.height };

		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = layout.totalBytes;
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"ScreenshotReadback";
		const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };

		// Present → CopySrc へ遷移してコピー、CopySrc → Present へ戻す(swapchain の Present 前提を維持)。
		rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
		const rhi::TextureBarrier toCopy{ backBuffer, rhi::PipelineAccess::Present, rhi::PipelineAccess::CopySrc };
		context->TextureLayoutBarrier(toCopy);
		context->CopyTextureToBuffer(readback, 0, backBuffer, 0, 0);
		const rhi::TextureBarrier toPresent{ backBuffer, rhi::PipelineAccess::CopySrc, rhi::PipelineAccess::Present };
		context->TextureLayoutBarrier(toPresent);
		rhi::CommandContext* contexts[]{ context };
		const rhi::SyncPoint syncPoint{ _device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts) };
		_device->WaitCpu(syncPoint); // GPU 完了を待つ = 以降 mapped は有効

		WriteScreenshotPng(static_cast<const uint8_t*>(_device->GetMappedAddress(readback)), layout.rowPitchInBytes, width, height, desc.format);
		_device->DestroyBuffer(readback);
	}

	RenderGraphResourcePool& UiRenderer::TransientResourcePool() const
	{
		ZEN_ASSERT_MSG(_renderSystem != nullptr, u8"UiRenderer: SetRenderSystem の前に描画した(RenderGraph の一時リソースのプールは RenderSystem が持つ)");
		return _renderSystem->GetTransientResourcePool();
	}

	void UiRenderer::WriteScreenshotPng(const uint8_t* mapped, const uint32_t rowPitch, const uint32_t width, const uint32_t height,
		const rhi::TextureFormat format)
	{
		// 出力先: Saved/ScreenShots/<name>.png(name 省略時はタイムスタンプ。連写で上書きしないようミリ秒まで)。
		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		const Path directory{ PathOps::Combine(Paths::ProjectSavedDirectory(), u8"ScreenShots") };
		files.MakeDirectoryTree(directory);
		char nameBuffer[128]{};
		if (_screenshotRequestName.Len() > 0)
		{
			std::snprintf(nameBuffer, sizeof(nameBuffer), "%.*s",
				static_cast<int32_t>(_screenshotRequestName.Len()),
				reinterpret_cast<const char*>(_screenshotRequestName.GetData()));
		}
		else
		{
			const DateTime now{ DateTime::Now() };
			std::snprintf(nameBuffer, sizeof(nameBuffer), "Screenshot_%04d%02u%02u_%02u%02u%02u_%03u",
				now.year, now.month, now.day, now.hour, now.minute, now.second, now.millisecond);
		}
		char fileName[144]{};
		std::snprintf(fileName, sizeof(fileName),
			std::strstr(nameBuffer, ".png") != nullptr ? "%s" : "%s.png", nameBuffer);
		const Path outPath{ PathOps::Combine(directory, reinterpret_cast<const char8_t*>(fileName)) };

		// BGRA(バックバッファ / SDR 化した画像) → RGBA、行ピッチ(256B アライン)を詰める。10 bit のバックバッファは
		// 行ごとに BGRA8 へ落としてから(ConvertRgb10A2ToBgra8 = 同じ入力なら同じ出力)。
		bool wroteFile{ false };
		if (mapped != nullptr)
		{
			std::vector<uint8_t> rgba(static_cast<size_t>(width) * height * 4u);
			std::vector<uint8_t> converted(format == rhi::TextureFormat::R10G10B10A2_Unorm ? static_cast<size_t>(width) * 4u : 0u);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				const uint8_t* srcRow{ mapped + static_cast<size_t>(y) * rowPitch };
				if (!converted.empty())
				{
					ConvertRgb10A2ToBgra8(srcRow, converted.data(), width);
					srcRow = converted.data();
				}
				uint8_t* dstRow{ rgba.data() + static_cast<size_t>(y) * width * 4u };
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					dstRow[x * 4 + 0] = srcRow[x * 4 + 2];
					dstRow[x * 4 + 1] = srcRow[x * 4 + 1];
					dstRow[x * 4 + 2] = srcRow[x * 4 + 0];
					dstRow[x * 4 + 3] = 255;
				}
			}
			wroteFile = stbi_write_png(reinterpret_cast<const char*>(outPath.c_str()),
				static_cast<int32_t>(width), static_cast<int32_t>(height), 4, rgba.data(), static_cast<int32_t>(width * 4u)) != 0;
			if (wroteFile)
			{
				ZEN_LOG(LogScreenshot, Info, u8"スクリーンショットを保存しました({W}x{H}): {Path}",
					width, height, StringView{ outPath.c_str() });
			}
			else
			{
				ZEN_LOG(LogScreenshot, Error, u8"スクリーンショットを書き出せません: {Path}", StringView{ outPath.c_str() });
			}
		}
		else
		{
			ZEN_LOG(LogScreenshot, Error, u8"スクリーンショット: readback バッファに CPU アドレスがありません");
		}

		// 上位(エディタへのトーストなど)へ知らせる分を積む。知らせるのはゲーム側(DeliverScreenshotNotifications):
		// ここは描画の連鎖の中で、sim と描画を重ねるモードでは別のスレッドなので、ゲーム側の受け手を直接呼ばない。
		_screenshotCompletions.push_back(ScreenshotCompletion{ String{ StringView{ outPath.c_str() } }, width, height, wroteFile });
	}

	void UiRenderer::DeliverScreenshotNotifications()
	{
		if (_screenshotCompletions.empty())
		{
			return;
		}
		std::vector<ScreenshotCompletion> completions{};
		completions.swap(_screenshotCompletions);
		if (g_screenshotNotifier != nullptr)
		{
			for (const ScreenshotCompletion& completion : completions)
			{
				g_screenshotNotifier(g_screenshotNotifierUser, completion.path.ToView(), completion.width, completion.height, completion.wroteFile);
			}
		}
	}

	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogDisplayOutput, Info, All);

	DisplayOutput UiRenderer::ResolveWindowDisplayOutput(rhi::SwapChain& swapChain)
	{
		if (swapChain.RefreshDisplayInfo())
		{
			_rejectedColorSpaces.erase(&swapChain); // ディスプレイが変わった = 受け付けられるかもしれない
		}
		const rhi::DisplayInfo& info{ swapChain.GetDisplayInfo() };

		// SDR のバックバッファの形式(r.Output.SdrBits)。HDR の間は記録だけで、SDR に戻ったときに使われる(SwapChain::SetSdrFormat)。
		// 合成のシェーダ(RenderSystem)が無い構成は 8 bit のまま(シーンの FinalColor を作るパイプラインが無い)。
		const rhi::TextureFormat sdrFormat{ _renderSystem != nullptr && g_cvarSdrOutputBits.Get() == 10
			? rhi::TextureFormat::R10G10B10A2_Unorm : rhi::TextureFormat::B8G8R8A8_Unorm };
		if (swapChain.GetSdrFormat() != sdrFormat)
		{
			if (swapChain.SetSdrFormat(sdrFormat))
			{
				ZEN_LOG(LogDisplayOutput, Info, u8"SDR のバックバッファの形式を切り替えました: {Bits} bit",
					sdrFormat == rhi::TextureFormat::R10G10B10A2_Unorm ? 10 : 8);
			}
			else
			{
				ZEN_LOG(LogDisplayOutput, Error, u8"SDR のバックバッファの形式を切り替えられませんでした({Bits} bit)",
					sdrFormat == rhi::TextureFormat::R10G10B10A2_Unorm ? 10 : 8);
			}
		}

		// 要求(CVar)→ 色空間。HDR はディスプレイの HDR が OS で有効なときだけ(検証用に無効でも出せる)。
		// 合成のシェーダ(RenderSystem)が無い構成は SDR のまま。
		rhi::SwapChainColorSpace desired{ rhi::SwapChainColorSpace::Srgb };
		const int32_t requested{ g_cvarHdrOutput.Get() };
		const bool displayAllowsHdr{ info.hdrEnabled || g_cvarHdrAllowOnSdrDisplay.Get() };
		if (_renderSystem != nullptr && displayAllowsHdr)
		{
			desired = requested == 1 ? rhi::SwapChainColorSpace::ScRgb
				: requested == 2 ? rhi::SwapChainColorSpace::Hdr10
				: rhi::SwapChainColorSpace::Srgb;
		}
		// 拒否の記録は「同じ要求」だけを抑える。要求が変わったら消す(SDR に戻して再び HDR を求めたら試し直す)。
		if (const auto rejected{ _rejectedColorSpaces.find(&swapChain) }; rejected != _rejectedColorSpaces.end() && rejected->second != desired)
		{
			_rejectedColorSpaces.erase(rejected);
		}
		if (desired != swapChain.GetColorSpace() && !_rejectedColorSpaces.contains(&swapChain))
		{
			if (swapChain.SetColorSpace(desired))
			{
				ZEN_LOG(LogDisplayOutput, Info, u8"表示の色空間を切り替えました: {Mode}(ディスプレイ HDR={Hdr}・ピーク {Peak} nits・SDR 白 {White} nits)",
					desired == rhi::SwapChainColorSpace::ScRgb ? StringView{ u8"scRGB" }
					: desired == rhi::SwapChainColorSpace::Hdr10 ? StringView{ u8"HDR10" } : StringView{ u8"SDR" },
					info.hdrEnabled, info.maxLuminanceNits, info.sdrWhiteNits);
			}
			else if (swapChain.IsDrawable())
			{
				// 受け付けない色空間: スワップチェーンは SDR に戻っている。要求かディスプレイが変わるまで再試行しない
				// (毎フレームのバッファ作り直しとログを避ける)。
				_rejectedColorSpaces[&swapChain] = desired;
				ZEN_LOG(LogDisplayOutput, Warning, u8"スワップチェーンが HDR の色空間を受け付けません。SDR で表示します");
			}
			else
			{
				// バッファの作り直し自体が失敗した(バックバッファが無い)。呼び出し側がこのフレームを描かない。
				// 次の Resize(窓のサイズ変更)か次フレームの切り替えで作り直しを試みる。
				ZEN_LOG(LogDisplayOutput, Error, u8"表示の色空間の切り替えでバックバッファを作り直せませんでした");
			}
		}

		DisplayOutput output{};
		// SDR の bit 数は実際のバックバッファの形式から(切り替えに失敗したら 8 bit のまま描く = PSO と形式が食い違わない)。
		output.sdrBits = swapChain.GetDesc().format == rhi::TextureFormat::R10G10B10A2_Unorm ? uint8_t{ 10 } : uint8_t{ 8 };
		switch (swapChain.GetColorSpace())
		{
		case rhi::SwapChainColorSpace::ScRgb: output.mode = DisplayOutputMode::HdrScRgb; break;
		case rhi::SwapChainColorSpace::Hdr10: output.mode = DisplayOutputMode::Hdr10; break;
		case rhi::SwapChainColorSpace::Srgb:
		default:                              output.mode = DisplayOutputMode::Sdr; break;
		}
		const float peakOverride{ g_cvarHdrPeakNits.Get() };
		const float paperWhiteOverride{ g_cvarHdrPaperWhiteNits.Get() };
		output.peakNits = peakOverride > 0.0f ? peakOverride
			: info.maxLuminanceNits > 0.0f ? info.maxLuminanceNits : 1000.0f;
		output.paperWhiteNits = paperWhiteOverride > 0.0f ? paperWhiteOverride
			: info.sdrWhiteNits > 0.0f ? info.sdrWhiteNits : 200.0f;
		return output;
	}

	void UiRenderer::BuildImGuiContents(WindowImGui& windowImGui, const bool overlay, const uint32_t width, const uint32_t height)
	{
		// ImGui の UI 構築(コンソールの実行を含む)= ゲーム側の処理。呼び手が、この窓のコンテキストをカレントにして NewFrame を済ませている。
		if (overlay)
		{
			if (g_cvarStatsFps.Get())
			{
				DrawStatsOverlay(*_profiler, width, height, g_cvarStatsGpu.Get(),
					reinterpret_cast<const char*>(g_cvarStatsGpuFilter.Get().c_str()));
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
			// RenderGraph デバッグパネル(前フレームの Compile スナップショットを表示。今フレームのグラフは
			// この時点でまだ構築されていない)。ウィンドウは遅延生成(非表示時はメモリも持たない)。
			if (g_renderGraphDebugOpen)
			{
				if (_renderGraphDebug == nullptr)
				{
					_renderGraphDebug = std::make_unique<RenderGraphDebugWindow>();
				}
				_renderGraphDebug->Draw(&g_renderGraphDebugOpen);
			}
			if (_imguiOverlayDraw != nullptr)
			{
				_imguiOverlayDraw();
			}
		}

		// この窓固有の描画フック(プレビュー窓の統計オーバーレイ等)。overlay 窓にも設定できる。
		// ここが将来の ImGui プラグインの拡張点になる(UiRenderer は何を描くかを知らない)。
		if (windowImGui.draw != nullptr)
		{
			// コンテキストを渡す(受け側の DLL が自分の GImGui へ束ねるため。上記ヘッダの注記参照)。
			windowImGui.draw(windowImGui.context, windowImGui.drawUser);
		}
	}

	void UiRenderer::BuildWindowUi(UiWindow* const window)
	{
		const auto viewportIt{ _windowToViewport.find(window) };
		const auto imguiIt{ _windowImGui.find(window) };
		if (viewportIt == _windowToViewport.end() || imguiIt == _windowImGui.end())
		{
			return; // 描けない窓 / ImGui を持たない窓
		}
		rhi::SwapChain* const swapChain{ viewportIt->second.get() };
		if (!swapChain->IsDrawable())
		{
			return; // 最小化など(描画側も、この窓は描かない)
		}
		WindowImGui& windowImGui{ imguiIt->second };
		const rhi::TextureDesc& backBufferDesc{ _device->GetTextureDesc(swapChain->GetCurrentBackBuffer()) };
		const bool overlay{ window == _overlayWindow };
		const ImGuiContextScope scope{ windowImGui.context };
		{
			ZEN_PROFILE_ZONE_NAMED("ImGui::NewFrame");
			windowImGui.renderer->NewFrame(backBufferDesc.width, backBufferDesc.height);
		}
		BuildImGuiContents(windowImGui, overlay, backBufferDesc.width, backBufferDesc.height);
		// フレームの確定 + 動的フォントテクスチャの生成 / 更新(描画の連鎖を蹴る前 = 描画は走っていない)。
		windowImGui.renderer->PrepareRender();
		windowImGui.prebuilt = true;
		// カーソル形状(DrawWindow の後段と同じ。構築が済んだ後に有効)。
		if (overlay)
		{
			if (PlatformBaseWindow* platformWindow{ window->GetPlatformWindow() })
			{
				CursorShape shape{ ToCursorShape(ImGui::GetMouseCursor()) };
				if (shape == CursorShape::Arrow && !ImGui::GetIO().WantCaptureMouse && _gameUiCursorProvider != nullptr)
				{
					shape = _gameUiCursorProvider();
				}
				platformWindow->SetCursorShape(shape);
			}
		}
	}

	void UiRenderer::
		DrawWindow_RenderThread(rhi::SwapChain* swapChain, UiWindow& window)
	{
		ZEN_PROFILE_ZONE_NAMED("UiRenderer::DrawWindow"); // CPUゾーン(プロファイル有効時のみ)

		// エディタオーバーレイ(ImGui/console/GameUi/screenshot)はオーバーレイ窓のみに載せる。
		// 追加ウィンドウ(プレビュー等)は viewport 合成だけの同一経路(窓ごとの特例パスを作らない)。
		// この窓の ImGui(なければ ImGui 描画そのものを行わない)。overlay = エディタ用の
		// 常設 UI(console/stats/GameUi)を載せる窓かどうかで、ImGui の有無とは別軸。
		const auto imguiIt{ _windowImGui.find(&window) };
		WindowImGui* const windowImGui{ imguiIt != _windowImGui.end() ? &imguiIt->second : nullptr };
		const bool overlay{ &window == _overlayWindow && windowImGui != nullptr };

		// 最小化等で 0 寸法の窓はバックバッファが無い(SwapChain::Resize(0,0) = 描画不可)。描画も提示もスキップする。
		if (!swapChain->IsDrawable())
		{
			return;
		}

		// フレーム生成の先頭で待機可能スワップチェーンのゲートを待つ。
		// これによりCPUの待ちが「Present内の不定なタイミング」からここへ集約され、ペーシングが均される。
		// (非 waitable の追加ウィンドウでは no-op=ペーシングゲートはプロセスで 1 本)
		{
			ZEN_PROFILE_ZONE_NAMED("WaitFrameLatency");
			const PlatformInstant waitStart{ PlatformInstant::Now() };
			swapChain->WaitForFrameLatency();
			const double waitSeconds{ waitStart.ElapsedAsSeconds() };
			_blockedSeconds += waitSeconds;
			ZEN_PROFILE_PLOT("FrameLatencyWaitMs", waitSeconds * 1000.0);
		}

		// 表示先(SDR / HDR)。色空間の切り替えはバックバッファを作り直すので、バッファを取る前に決める。
		const DisplayOutput display{ ResolveWindowDisplayOutput(*swapChain) };
		if (!swapChain->IsDrawable())
		{
			return; // 切り替え中の作り直しに失敗した(バックバッファが無い)= このフレームは描かない
		}
		const bool hdrDisplay{ display.IsHdr() };
		if (hdrDisplay && _displayCompositor == nullptr)
		{
			_displayCompositor = std::make_unique<DisplayCompositor>(
				_renderSystem->GetDevice(), _renderSystem->GetShaderLibrary(), _renderSystem->GetPsoCache());
		}

		const rhi::TextureHandle backBufferTexture{ swapChain->GetCurrentBackBuffer() };
		const rhi::TextureDesc& backBufferDesc{ _device->GetTextureDesc(backBufferTexture) };

		// ImGui の API は全てグローバルのカレントコンテキストを見る。UI 構築コードも含めて
		// 「NewFrame → 構築 → PrepareRender」を囲う(バックエンドの中には隠せない)。
		// **グラフの Compile/Execute より前に閉じる**こと: 記録ラムダで走る UiBatchRenderer が
		// カレントからフォントアトラスを引くので、スコープを跨がせるとプレビュー窓の
		// アトラスを読んでしまう(ImGuiRenderer::Render 自身はカレントに依存しない)。
		// ゲーム側が先に構築を済ませている窓(BuildWindowUi。sim と描画を重ねるモード)は、ここでは構築しない:
		// draw data は確定済みで、記録は ImGuiRenderer::Render がそれを読むだけ(カレントコンテキストに依存しない)。
		const bool uiPrebuilt{ windowImGui != nullptr && windowImGui->prebuilt };
		std::optional<ImGuiContextScope> imguiScope{};
		if (windowImGui != nullptr && !uiPrebuilt)
		{
			imguiScope.emplace(windowImGui->context);
			{
				ZEN_PROFILE_ZONE_NAMED("ImGui::NewFrame");
				windowImGui->renderer->NewFrame(backBufferDesc.width, backBufferDesc.height);
			}
			BuildImGuiContents(*windowImGui, overlay, backBufferDesc.width, backBufferDesc.height);
		}

		// ここから Execute までが「描画がシーンを読む区間」(RenderViewport の収集〜並列記録)。ゲーム側
		// (結線層)からの描画シーン書き込みは契約違反 = assert(RenderSceneWriteGate)。ImGui の UI 構築
		// (コンソール実行を含む)は上で済んでいる = ゲーム側の処理として扱う。
		std::optional<RenderSceneFreezeScope> sceneFreeze{};
		sceneFreeze.emplace();

		RenderGraph renderGraph{ *_device, TransientResourcePool(), _profiler.get(), _taskSystem };

		// バックバッファをインポートする。前フレームの内容は不要なのでUndefined(破棄)、
		// グラフ終了時にPresent可能な状態へ遷移させる。
		const RGTextureHandle backBuffer{ renderGraph.ImportTexture(
			u8"BackBuffer",
			backBufferTexture,
			backBufferDesc,
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Present) };

		// backbuffer を常にクリアする(viewport 群が全面を覆う保証はない。色は kWindowClearColorSrgb)。
		// HDR 表示: 窓の合成先(表示リニア)を同じ色(紙白の明るさ)でクリアし、viewport はそこへ合成する。
		// GameUi / ImGui は UI の層へ描き、最後に符号化してバックバッファへ書く(HdrOutput.md §6)。
		RGTextureHandle composedColor{ backBuffer };
		RGTextureHandle hdrCompose{};
		RGTextureHandle uiLayer{};
		if (hdrDisplay)
		{
			hdrCompose = DisplayCompositor::AddComposeTarget(renderGraph, backBufferDesc.width, backBufferDesc.height,
				kWindowClearColorSrgb, display.paperWhiteNits);
		}
		else
		{
			struct ClearOnlyData
			{
				RGTextureHandle output{};
			};
			const ClearOnlyData& cleared{ renderGraph.AddRasterPass<ClearOnlyData>(
				u8"ClearBackbuffer",
				[&](RasterPassBuilder& builder, ClearOnlyData& passData)
				{
					passData.output = builder.UseColorTarget(renderGraph.CreateRTV(backBuffer), rhi::RenderTargetAction::Clear_Store,
						kWindowClearColorSrgb);
				},
				[](const RenderGraphRegistry& /*registry*/, const ClearOnlyData& /*passData*/, rhi::CommandContext& /*commandContext*/)
				{
				}) };
			composedColor = cleared.output;
		}

		// viewport capture(サムネイル / viewport.screenshot): 描画済みの色を readback バッファへコピーする pass を積む。
		// copy パスが読み手になるため、パイプラインのパス群は culling されない。
		// **同一フレームで同じ viewport を 2 回描かない**: 窓の draw item として描く viewport は、その sceneColor から
		// コピーする(再描画するとパイプライン資源が競合してハングする)。窓を持たない viewport だけ後段で再描画する。
		size_t firstCaptureThisGraph{ SIZE_MAX };
		auto addCapture = [&](const ViewportId captureId, const uint32_t captureWidth, const uint32_t captureHeight,
							  const RGTextureHandle captureColor)
		{
			// 出力はパイプラインの最終カラー(B8G8R8A8_Unorm、または SDR の 10 bit の窓の R10G10B10A2_Unorm。どちらも 4B/px)。
			// 10 bit は回収時に BGRA8 へ落とす(HarvestCompletedCaptures)。
			const rhi::TextureFormat captureFormat{ renderGraph.GetTextureDesc(captureColor).format };
			ZEN_CHECK_MSG(captureFormat == rhi::TextureFormat::B8G8R8A8_Unorm || captureFormat == rhi::TextureFormat::R10G10B10A2_Unorm,
				u8"viewport capture: 読み戻す最終カラーが 4B/px の LDR でない");
			// 行ピッチは CopyTextureToBuffer(GetCopyableFootprints)の 256B 整列。
			const uint32_t captureRowPitch{ (captureWidth * 4u + 255u) & ~255u };
			const rhi::BufferHandle captureReadback{ _device->CreateBuffer({
				.sizeInBytes = static_cast<uint64_t>(captureRowPitch) * captureHeight,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"ViewportCaptureReadback" }) };
			const RGBufferHandle captureBuffer{ renderGraph.ImportBuffer(u8"ViewportCaptureReadback",
				captureReadback,
				rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(captureRowPitch) * captureHeight,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CapturePassData
			{
				RGTextureSRV color{};
			};
			renderGraph.AddComputePass<CapturePassData>(u8"ViewportCapture",
				[&](ComputePassBuilder& builder, CapturePassData& data)
				{
					// 同じ版を SRV で読む Composite と遷移がまとまる(CopySrc + ShaderRead)。合併した
					// 読み取りは GENERIC_READ レイアウトへ落ちるので、版を切らずにそのまま読める
					// (以前は SHADER_RESOURCE が選ばれてアクセスビットと矛盾し、デバイスが外れていた)。
					data.color = builder.Read(renderGraph.CreateSRV(captureColor), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(captureBuffer, rhi::PipelineAccess::CopyDst);
				},
				[captureReadback, captureColor](
					const RenderGraphRegistry& registry, const CapturePassData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(captureReadback, 0, registry.GetTexture(captureColor), 0, 0);
				});
			if (firstCaptureThisGraph == SIZE_MAX)
			{
				firstCaptureThisGraph = _pendingCaptures.size();
			}
			_pendingCaptures.push_back(PendingViewportCapture{
				.id = captureId, .readback = captureReadback,
				.width = captureWidth, .height = captureHeight, .rowPitch = captureRowPitch, .format = captureFormat });
		};

		// draw item(リスト順=下から手前)ごとに: view の入力を引く → オフスクリーン描画 → item 矩形へ合成。
		// 矩形の真実は発行側(合成ルート/UI layout)にあり、ここは受け取った矩形へ貼るだけ(UI は scene を所有しない)。
		// viewport の寸法の追従(と履歴の無効化)はフレームパケットの組み立てが済ませている(描画はゲーム側へ書かない)。
		if (_framePackets != nullptr && _renderSystem != nullptr)
		{
			EnsureCompositePipeline();
			static const std::vector<ViewportDrawItem> kNoItems{};
			const auto itemsIter{ _windowDrawItems.find(&window) };
			const std::vector<ViewportDrawItem>& windowItems{
				itemsIter != _windowDrawItems.end() ? itemsIter->second : kNoItems };
			for (const ViewportDrawItem& item : windowItems)
			{
				// 描画対象はフレームパケットの view の入力(id で引く。無い = このフレームは描かない)。
				const ViewFramePacket* const viewInput{ _framePackets->Find<ViewFramePacket>(item.id) };
				if (viewInput == nullptr || item.width == 0 || item.height == 0
					|| viewInput->outputWidth == 0 || viewInput->outputHeight == 0)
				{
					continue;
				}
				// オフスクリーンの寸法は view の入力のもの(組み立てが item 矩形へ追従させた値。同じ viewport を寸法の違う
				// 複数の item へ貼る経路は無い前提 = 違えばソース全面を矩形へ 1:1 で貼れないので描かない)。
				if (viewInput->outputWidth != item.width || viewInput->outputHeight != item.height)
				{
					continue;
				}
				const uint32_t viewWidth{ viewInput->outputWidth };
				const uint32_t viewHeight{ viewInput->outputHeight };
				// 表示先は窓の性質(HDR 表示なら viewport もピーク・紙白つきで HDR を出す)。
				// SDR 表示は bit 数だけを渡す(ピーク・紙白は HDR でだけ意味を持つ)。
				DisplayOutput sdrDisplay{};
				sdrDisplay.sdrBits = display.sdrBits;
				const ViewportRenderOutput rendered{ RenderViewport(renderGraph, *_renderSystem, *_framePackets, *viewInput,
					hdrDisplay ? display : sdrDisplay) };
				const RGTextureHandle sceneColor{ rendered.color };
				// この viewport への capture 要求は描画済みの sceneColor から取る(再描画しない)。capture pass は
				// ReadWrite で新しい版を切るので、後続の Composite(SRV 読み)とは別遷移になる。
				// HDR 表示の viewport は SDR の 8bit へ落としてから取る(撮影は SDR 固定 = HdrOutput.md §7)。
				if (_framePackets->Find<CaptureRequestFramePacket>(item.id) != nullptr
					&& std::find(_capturedThisFrame.begin(), _capturedThisFrame.end(), item.id) == _capturedThisFrame.end()
					&& !IsCaptureInFlight(item.id)) // 読み戻し中の view への重ねての要求は捨てる
				{
					const RGTextureHandle captureSource{ rendered.hdrColor.IsValid()
						? _displayCompositor->AddSdrResolve(renderGraph, rendered.hdrColor, sceneColor,
							viewWidth, viewHeight, display.paperWhiteNits)
						: sceneColor };
					addCapture(item.id, viewWidth, viewHeight, captureSource);
					_capturedThisFrame.push_back(item.id);
				}

				if (hdrDisplay)
				{
					hdrCompose = _displayCompositor->AddViewportComposite(renderGraph, hdrCompose, rendered.hdrColor, sceneColor,
						item.x, item.y, item.width, item.height, display.paperWhiteNits);
					continue;
				}

				struct CompositePassData
				{
					RGTextureSRV source{};
					RGTextureHandle output{};
				};
				const CompositePassData& composite{ renderGraph.AddRasterPass<CompositePassData>(
					u8"Composite",
					[&](RasterPassBuilder& builder, CompositePassData& passData)
					{
						passData.source = builder.Read(renderGraph.CreateSRV(sceneColor));
						passData.output = builder.UseColorTarget(renderGraph.CreateRTV(composedColor), rhi::RenderTargetAction::Load_Store);
					},
					[this, item, pipeline = backBufferDesc.format == rhi::TextureFormat::R10G10B10A2_Unorm ? _compositePipeline10Bit : _compositePipeline](
						const RenderGraphRegistry& registry, const CompositePassData& passData, rhi::CommandContext& commandContext)
					{
						// パス定数(b2)。Fullscreen.slang の CompositePassConstants の生成ミラー。
						generated::targets::windows_dx12::gCompositeConstantsCB constants{};
						constants.sourceTextureIndex = registry.GetSrvIndex(passData.source);
						constants.destOriginX = item.x; // SV_Position(backbuffer px)→ source ローカルへの変換原点
						constants.destOriginY = item.y;
						commandContext.SetPipeline(pipeline);
						UploadPassConstants(*_device, commandContext, constants);
						// fullscreen triangle を item 矩形の viewport/scissor に絞って描く=ソース全面→矩形へ 1:1。
						commandContext.SetViewport(rhi::Viewport{
							static_cast<float>(item.x), static_cast<float>(item.y),
							static_cast<float>(item.width), static_cast<float>(item.height) });
						commandContext.SetScissorRect(rhi::ScissorRect{
							item.x, item.y,
							item.x + static_cast<int32_t>(item.width), item.y + static_cast<int32_t>(item.height) });
						commandContext.Draw(3, 1, 0, 0);
					}) };
				composedColor = composite.output;
			}
		}

		// 窓を持たない viewport の capture(サムネイル生成): armed viewport をここで 1 回描画して readback する
		// (相乗り先の窓は BeginFrame が選ぶ: オーバーレイ窓、隠れていれば最初に描く窓)。窓に描かれた viewport は上のループで消化済み。
		if (&window == _windowlessCaptureHost && _framePackets != nullptr && _renderSystem != nullptr)
		{
			for (const ViewFramePacket& captureInput : _framePackets->All<ViewFramePacket>())
			{
				if (_framePackets->Find<CaptureRequestFramePacket>(captureInput.viewport) == nullptr
					|| std::find(_capturedThisFrame.begin(), _capturedThisFrame.end(), captureInput.viewport) != _capturedThisFrame.end())
				{
					continue;
				}
				_capturedThisFrame.push_back(captureInput.viewport); // 描けなくてもこのフレームの要求は終わり(要求ごと破棄)
				if (captureInput.outputWidth == 0 || captureInput.outputHeight == 0)
				{
					continue; // 未初期化
				}
				if (IsCaptureInFlight(captureInput.viewport))
				{
					continue; // 読み戻し中の view への重ねての要求は捨てる
				}
				const RGTextureHandle captureColor{ RenderViewport(renderGraph, *_renderSystem, *_framePackets, captureInput) };
				addCapture(captureInput.viewport, captureInput.outputWidth, captureInput.outputHeight, captureColor);
			}
		}

		// ImGui のフレーム確定+動的フォントテクスチャの生成/更新(単一スレッド=構築時)。
		// GameUi/ImGui 両パスの記録ラムダは描画のみになる(並列記録ワーカーからの
		// CreateTexture/Submit はデバイスのスレッディング契約違反=間欠クラッシュの原因だった)。
		if (windowImGui != nullptr && !uiPrebuilt)
		{
			windowImGui->renderer->PrepareRender();
		}
		if (windowImGui != nullptr)
		{
			windowImGui->prebuilt = false; // 先に構築した分は、このフレームで使った
		}
		// ここでカレントを戻す。以降(グラフ構築の残り・Compile・Execute)はカレントに依存しない
		// 実装であること。ImGuiRenderer::Render は PrepareRender が掴んだ draw data だけを見る。
		imguiScope.reset();

		// この窓のゲーム UI(フレームパケットへ写した配列。ゲーム側の UiDrawList は読まない)。
		const GameUiFramePacket* const windowGameUi{ _framePackets != nullptr
			? _framePackets->Find<GameUiFramePacket>(FrameWindowKey::Of(&window)) : nullptr };

		// ゲームUI(ZnUiCore の DrawList)を合成結果へ重ねる(ImGui より先=エディタUIが常に最前面)。
		if (windowGameUi != nullptr && !windowGameUi->commands.empty() && _overlayWindow != nullptr
			&& _windowImGui.find(_overlayWindow) != _windowImGui.end())
		{
			if (_gameUi == nullptr)
			{
				// GameUi のフォントアトラスはメイン窓のバックエンドに相乗りする(記録スレッドから
				// カレントコンテキストのアトラスを引く実装のため、宛先はメイン窓に固定)。
				_gameUi = std::make_unique<UiBatchRenderer>(*_device, *_windowImGui.at(_overlayWindow).renderer);
			}
			_gameUi->SetFontAtlas(_gameUiFontAtlasUploader.get());
			struct GameUiPassData
			{
				RGTextureHandle output{};
			};
			UiBatchRenderer* const gameUi{ _gameUi.get() };
			// 記録ラムダへは配列の束を値で渡す(指す先はフレームパケット = 退役まで生きる)。
			const UiDrawSpans gameUiDrawList{ windowGameUi->vertices, windowGameUi->indices, windowGameUi->commands, windowGameUi->shapes };
			const uint32_t gameUiWidth{ backBufferDesc.width };
			const uint32_t gameUiHeight{ backBufferDesc.height };
			const float gameUiScale{ windowGameUi->contentScale };
			const Vector2f gameUiOrigin{ windowGameUi->origin };
			if (hdrDisplay && !uiLayer.IsValid())
			{
				uiLayer = DisplayCompositor::AddUiLayer(renderGraph, backBufferDesc.width, backBufferDesc.height);
			}
			RGTextureHandle& gameUiTarget{ hdrDisplay ? uiLayer : composedColor };
			const GameUiPassData& gameUiPass{ renderGraph.AddRasterPass<GameUiPassData>(
				u8"GameUi",
				[&](RasterPassBuilder& builder, GameUiPassData& passData)
				{
					passData.output = builder.UseColorTarget(renderGraph.CreateRTV(gameUiTarget), rhi::RenderTargetAction::Load_Store);
				},
				[gameUi, gameUiDrawList, gameUiWidth, gameUiHeight, gameUiScale, gameUiOrigin,
					targetFormat = renderGraph.GetTextureDesc(gameUiTarget).format](
					const RenderGraphRegistry& /*registry*/, const GameUiPassData& /*passData*/, rhi::CommandContext& commandContext)
				{
					gameUi->Render(commandContext, gameUiDrawList, gameUiWidth, gameUiHeight, gameUiScale, gameUiOrigin, targetFormat);
				}) };
			gameUiTarget = gameUiPass.output;
		}

		// ImGui を最後にバックバッファへ重ねる(ImGui を持つ全ての窓)。
		if (windowImGui != nullptr)
		{
			struct ImGuiPassData
			{
				RGTextureHandle output{};
			};
			ImGuiRenderer* imguiRenderer{ windowImGui->renderer.get() };
			if (hdrDisplay && !uiLayer.IsValid())
			{
				uiLayer = DisplayCompositor::AddUiLayer(renderGraph, backBufferDesc.width, backBufferDesc.height);
			}
			RGTextureHandle& imguiTarget{ hdrDisplay ? uiLayer : composedColor };
			const ImGuiPassData& imguiPass{ renderGraph.AddRasterPass<ImGuiPassData>(
				u8"ImGui",
				[&](RasterPassBuilder& builder, ImGuiPassData& passData)
				{
					passData.output = builder.UseColorTarget(renderGraph.CreateRTV(imguiTarget), rhi::RenderTargetAction::Load_Store);
				},
				[imguiRenderer, targetFormat = renderGraph.GetTextureDesc(imguiTarget).format](
					const RenderGraphRegistry& /*registry*/, const ImGuiPassData& /*passData*/, rhi::CommandContext& commandContext)
				{
					imguiRenderer->Render(commandContext, targetFormat);
				}) };
			imguiTarget = imguiPass.output;
		}

		// スクリーンショットの対象窓か(指定窓 = プレビュー窓など、指定が無ければオーバーレイ窓 = メイン)。
		const bool screenshotThisWindow{ _screenshotRequested && (_screenshotWindow != nullptr ? &window == _screenshotWindow : overlay) };

		// HDR 表示: 窓の合成先 + UI の層をバックバッファへ符号化する(scRGB / PQ)。
		// スクリーンショットは SDR の 8bit へ落とした画像をグラフ内で readback へ写す(バックバッファは FP16 / 10bit)。
		rhi::BufferHandle hdrScreenshotReadback{};
		uint32_t hdrScreenshotRowPitch{ 0 };
		if (hdrDisplay)
		{
			if (screenshotThisWindow)
			{
				const RGTextureHandle sdrImage{ _displayCompositor->AddSdrResolve(renderGraph, hdrCompose, uiLayer,
					backBufferDesc.width, backBufferDesc.height, display.paperWhiteNits) };
				hdrScreenshotRowPitch = (backBufferDesc.width * 4u + 255u) & ~255u;
				const rhi::BufferDesc readbackDesc{ .sizeInBytes = static_cast<uint64_t>(hdrScreenshotRowPitch) * backBufferDesc.height,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ScreenshotReadback" };
				hdrScreenshotReadback = _device->CreateBuffer(readbackDesc);
				const RGBufferHandle readbackHandle{ renderGraph.ImportBuffer(u8"ScreenshotReadback", hdrScreenshotReadback,
					readbackDesc, rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct ScreenshotCopyData
				{
					RGTextureSRV image{};
				};
				renderGraph.AddComputePass<ScreenshotCopyData>(u8"ScreenshotCopy",
					[&](ComputePassBuilder& builder, ScreenshotCopyData& data)
					{
						data.image = builder.Read(renderGraph.CreateSRV(sdrImage), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback = hdrScreenshotReadback, sdrImage](
						const RenderGraphRegistry& registry, const ScreenshotCopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(sdrImage), 0, 0);
					});
			}
			composedColor = _displayCompositor->AddEncode(renderGraph, hdrCompose, uiLayer, backBuffer,
				display.mode, display.paperWhiteNits);
		}

		// グラフ**構築中**に積まれたバッチ転送(Ocean/Terrain のノード量子化ヘッダ・Ocean の毎フレーム
		// params・トポロジ再生成の VB/IB 等)を Execute より先に submit する(同一 Graphics キューの
		// FIFO 順序で今フレームの描画が読める)。EngineLoop の Flush は構築より前なので、ここで拾わないと
		// 1 フレーム遅着し、初回は未初期化ヘッダ(頂点が潰れる)・スロット再利用は旧量子化範囲で復号する。
		if (_renderSystem != nullptr)
		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::UploadsFlush, "UiRenderer::UploadsFlush");
			_renderSystem->GetUploads().Flush();
		}

		renderGraph.Compile();

		// デバッグパネル表示中はコンパイル結果をスナップショット(次フレームの ImGui 構築が読む)。
		// 対象はオーバーレイ窓のグラフ(追加ウィンドウのグラフで上書きしない)。
		if (overlay && g_renderGraphDebugOpen && _renderGraphDebug != nullptr)
		{
			renderGraph.BuildDebugSnapshot(_renderGraphDebug->Snapshot());
		}

		// グラフ構造のダンプ(コンソール `rendergraph.dump` 要求時のみ。Tools/RenderGraphViewerで可視化)。
		if (g_dumpRenderGraph)
		{
			g_dumpRenderGraph = false;
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			// スクリーンショットと同じく {Project}/Saved 配下へ(--project でエディタと一致)。
			const Path savedDirectory{ Paths::ProjectSavedDirectory() };
			files.MakeDirectoryTree(savedDirectory);
			const Path dumpPath{ PathOps::Combine(savedDirectory, u8"RenderGraphDump.json") };
			renderGraph.ExportJson(dumpPath.c_str());
		}

		const rhi::SyncPoint graphSync{ renderGraph.Execute() };
		sceneFreeze.reset(); // 記録と Submit が済んだ = CPU 側はもうシーンを読まない

		// このグラフに乗せた capture へ Execute の SyncPoint を配る(TryTake の fence 完了判定)。
		if (firstCaptureThisGraph != SIZE_MAX)
		{
			for (size_t i = firstCaptureThisGraph; i < _pendingCaptures.size(); ++i)
			{
				_pendingCaptures[i].sync = graphSync;
				_pendingCaptures[i].submitted = true;
			}
		}

		// スクリーンショット要求: グラフ実行後(backbuffer は epilogue で Present 状態)、Present の直前に
		// 同期コピーで読み戻して PNG 保存する。TakeScreenShot コマンド / --screenshot-frame から要求される。
		// 対象は指定窓(プレビュー窓など)、指定が無ければオーバーレイ窓(=メイン)。
		// HDR 表示の窓はグラフ内で SDR 化して readback へ写してある(完了を待って書き出すだけ)。
		if (screenshotThisWindow)
		{
			_screenshotRequested = false;
			_screenshotWindow = nullptr;
			if (hdrScreenshotReadback.IsValid())
			{
				_device->WaitCpu(graphSync);
				WriteScreenshotPng(static_cast<const uint8_t*>(_device->GetMappedAddress(hdrScreenshotReadback)),
					hdrScreenshotRowPitch, backBufferDesc.width, backBufferDesc.height);
				_device->DestroyBuffer(hdrScreenshotReadback);
			}
			else
			{
				CaptureScreenshot(backBufferTexture);
			}
		}

		{
			ZEN_PROFILE_ZONE_NAMED("Present");
			const uint32_t syncInterval{ g_cvarVSync.Get() ? 1u : 0u };
			ZEN_PROFILE_PLOT("PresentSyncInterval", static_cast<int64_t>(syncInterval));
			const PlatformInstant presentStart{ PlatformInstant::Now() };
			swapChain->Present(syncInterval);
			const double presentSeconds{ presentStart.ElapsedAsSeconds() };
			_blockedSeconds += presentSeconds;
			ZEN_PROFILE_PLOT("PresentMs", presentSeconds * 1000.0);
		}
	}
}
