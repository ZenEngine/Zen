#include <ZnUi/UiRenderer.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnUi/ImGuiRenderer.h>
#include "ConsoleWindow.h"
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnCore/Console/Console.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <imgui.h>

namespace
{
	// zen::Key → ImGuiKey の対応。
	[[nodiscard]] ImGuiKey ToImGuiKey(zen::Key key)
	{
		using zen::Key;
		// 連続するレンジは算術で対応付ける。
		if (key >= Key::A && key <= Key::Z)
		{
			return static_cast<ImGuiKey>(ImGuiKey_A + (static_cast<int>(key) - static_cast<int>(Key::A)));
		}
		if (key >= Key::Num0 && key <= Key::Num9)
		{
			return static_cast<ImGuiKey>(ImGuiKey_0 + (static_cast<int>(key) - static_cast<int>(Key::Num0)));
		}
		if (key >= Key::F1 && key <= Key::F12)
		{
			return static_cast<ImGuiKey>(ImGuiKey_F1 + (static_cast<int>(key) - static_cast<int>(Key::F1)));
		}
		if (key >= Key::Keypad0 && key <= Key::Keypad9)
		{
			return static_cast<ImGuiKey>(ImGuiKey_Keypad0 + (static_cast<int>(key) - static_cast<int>(Key::Keypad0)));
		}

		switch (key)
		{
		case Key::Tab:           return ImGuiKey_Tab;
		case Key::LeftArrow:     return ImGuiKey_LeftArrow;
		case Key::RightArrow:    return ImGuiKey_RightArrow;
		case Key::UpArrow:       return ImGuiKey_UpArrow;
		case Key::DownArrow:     return ImGuiKey_DownArrow;
		case Key::PageUp:        return ImGuiKey_PageUp;
		case Key::PageDown:      return ImGuiKey_PageDown;
		case Key::Home:          return ImGuiKey_Home;
		case Key::End:           return ImGuiKey_End;
		case Key::Insert:        return ImGuiKey_Insert;
		case Key::Delete:        return ImGuiKey_Delete;
		case Key::Backspace:     return ImGuiKey_Backspace;
		case Key::Space:         return ImGuiKey_Space;
		case Key::Enter:         return ImGuiKey_Enter;
		case Key::Escape:        return ImGuiKey_Escape;
		case Key::LeftCtrl:      return ImGuiKey_LeftCtrl;
		case Key::LeftShift:     return ImGuiKey_LeftShift;
		case Key::LeftAlt:       return ImGuiKey_LeftAlt;
		case Key::LeftSuper:     return ImGuiKey_LeftSuper;
		case Key::RightCtrl:     return ImGuiKey_RightCtrl;
		case Key::RightShift:    return ImGuiKey_RightShift;
		case Key::RightAlt:      return ImGuiKey_RightAlt;
		case Key::RightSuper:    return ImGuiKey_RightSuper;
		case Key::Menu:          return ImGuiKey_Menu;
		case Key::Apostrophe:    return ImGuiKey_Apostrophe;
		case Key::Comma:         return ImGuiKey_Comma;
		case Key::Minus:         return ImGuiKey_Minus;
		case Key::Period:        return ImGuiKey_Period;
		case Key::Slash:         return ImGuiKey_Slash;
		case Key::Semicolon:     return ImGuiKey_Semicolon;
		case Key::Equal:         return ImGuiKey_Equal;
		case Key::LeftBracket:   return ImGuiKey_LeftBracket;
		case Key::Backslash:     return ImGuiKey_Backslash;
		case Key::RightBracket:  return ImGuiKey_RightBracket;
		case Key::GraveAccent:   return ImGuiKey_GraveAccent;
		case Key::CapsLock:      return ImGuiKey_CapsLock;
		case Key::ScrollLock:    return ImGuiKey_ScrollLock;
		case Key::NumLock:       return ImGuiKey_NumLock;
		case Key::PrintScreen:   return ImGuiKey_PrintScreen;
		case Key::Pause:         return ImGuiKey_Pause;
		case Key::KeypadDecimal: return ImGuiKey_KeypadDecimal;
		case Key::KeypadDivide:  return ImGuiKey_KeypadDivide;
		case Key::KeypadMultiply:return ImGuiKey_KeypadMultiply;
		case Key::KeypadSubtract:return ImGuiKey_KeypadSubtract;
		case Key::KeypadAdd:     return ImGuiKey_KeypadAdd;
		case Key::KeypadEnter:   return ImGuiKey_KeypadEnter;
		default:                 return ImGuiKey_None;
		}
	}

	// 修飾キーなら対応するImGuiの集約Modを返す(なければImGuiMod_None)。
	[[nodiscard]] ImGuiKey ToImGuiMod(zen::Key key)
	{
		using zen::Key;
		switch (key)
		{
		case Key::LeftCtrl:  case Key::RightCtrl:  return ImGuiMod_Ctrl;
		case Key::LeftShift: case Key::RightShift: return ImGuiMod_Shift;
		case Key::LeftAlt:   case Key::RightAlt:   return ImGuiMod_Alt;
		case Key::LeftSuper: case Key::RightSuper: return ImGuiMod_Super;
		default:                                   return ImGuiMod_None;
		}
	}

	[[nodiscard]] int ToImGuiMouseButton(zen::MouseButton button)
	{
		switch (button)
		{
		case zen::MouseButton::Left:   return 0;
		case zen::MouseButton::Right:  return 1;
		case zen::MouseButton::Middle: return 2;
		case zen::MouseButton::Extra1: return 3;
		case zen::MouseButton::Extra2: return 4;
		default:                       return 0;
		}
	}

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

	// @TODO Remove: コンソール検証用のデモCVar/コマンド。
	// Uiモジュールの.cppに静的定義 → whole-archiveにより登録が保持されるかの検証も兼ねる。
	zen::CVarFloat g_cvarClearR{ u8"ui.clearColor.r", 0.39f, u8"背景クリア色 R", zen::CVarFlags::None };
	zen::CVarFloat g_cvarClearG{ u8"ui.clearColor.g", 0.58f, u8"背景クリア色 G" };
	zen::CVarFloat g_cvarClearB{ u8"ui.clearColor.b", 0.93f, u8"背景クリア色 B" };
	zen::CVarBool g_cvarShowDemo{ u8"ui.showImGuiDemo", false, u8"ImGuiデモウィンドウを表示" };

	bool g_consoleOpen{ true };
	zen::ConsoleCommand g_cmdToggleConsole{ u8"console.toggle", u8"コンソールの表示/非表示",
		[](std::span<const zen::StringView>) { g_consoleOpen = !g_consoleOpen; } };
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

	UiRenderer::~UiRenderer()
	{
		// スワップチェーンより先にリスナーを外す(破棄後の通知防止)。
		for (const auto& [window, swapChain] : _windowToViewport)
		{
			if (PlatformBaseWindow* platformWindow{ window->GetPlatformWindow() })
			{
				platformWindow->SetEventListener(nullptr);
			}
		}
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

	void UiRenderer::OnMouseMove(PlatformBaseWindow& /*window*/, float x, float y)
	{
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetIO().AddMousePosEvent(x, y);
		}
	}

	void UiRenderer::OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton button, bool pressed)
	{
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetIO().AddMouseButtonEvent(ToImGuiMouseButton(button), pressed);
		}
	}

	void UiRenderer::OnMouseWheel(PlatformBaseWindow& /*window*/, float deltaX, float deltaY)
	{
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetIO().AddMouseWheelEvent(deltaX, deltaY);
		}
	}

	void UiRenderer::OnKey(PlatformBaseWindow& /*window*/, Key key, bool pressed)
	{
		if (!ImGui::GetCurrentContext())
		{
			return;
		}
		ImGuiIO& io{ ImGui::GetIO() };
		// 修飾キーは集約Modも更新する(ショートカット判定用)。
		if (const ImGuiKey mod{ ToImGuiMod(key) }; mod != ImGuiMod_None)
		{
			io.AddKeyEvent(mod, pressed);
		}
		if (const ImGuiKey imguiKey{ ToImGuiKey(key) }; imguiKey != ImGuiKey_None)
		{
			io.AddKeyEvent(imguiKey, pressed);
		}
	}

	void UiRenderer::OnChar(PlatformBaseWindow& /*window*/, uint32_t codepoint)
	{
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetIO().AddInputCharacter(codepoint);
		}
	}

	void UiRenderer::OnFocusChanged(PlatformBaseWindow& /*window*/, bool focused)
	{
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetIO().AddFocusEvent(focused);
		}
	}

	void UiRenderer::OnDpiChanged(PlatformBaseWindow& /*window*/, float dpiScale)
	{
		// 動的フォント(1.92)はFontScaleDpiの変更で再ラスタライズされるため、モニタ間移動でも
		// 文字は鮮明なまま追従する。スタイルのサイズ系(余白等)のライブ再スケールは未対応。
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetStyle().FontScaleDpi = dpiScale;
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

		// ウィンドウのリサイズにスワップチェーンを追従させる(OnWindowResized)。
		platformWindow->SetEventListener(this);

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

	void UiRenderer::DrawWindow_RenderThread(rhi::SwapChain* swapChain)
	{
		const rhi::TextureHandle backBufferTexture{ swapChain->GetCurrentBackBuffer() };
		const rhi::TextureDesc& backBufferDesc{ _device->GetTextureDesc(backBufferTexture) };

		// ImGuiのUIを構築する(表示サイズはバックバッファ=物理ピクセル)。
		_imgui->NewFrame(backBufferDesc.width, backBufferDesc.height);
		if (g_cvarShowDemo.Get())
		{
			ImGui::ShowDemoWindow();
		}
		ImGui::SetNextWindowPos(ImVec2{ 16.0f, 16.0f }, ImGuiCond_FirstUseEver);
		ImGui::SetNextWindowSize(ImVec2{ 380.0f, 140.0f }, ImGuiCond_FirstUseEver);
		if (ImGui::Begin("GPU Timings"))
		{
			for (const RenderGraphProfiler::PassTiming& timing : _profiler->GetLatestTimings())
			{
				ImGui::Text("%-28s %8.3f ms (%s)",
					timing.passName.c_str(),
					timing.milliseconds,
					timing.queue == rhi::CommandQueueType::Compute ? "Compute" : "Graphics");
			}
		}
		ImGui::End();

		if (g_consoleOpen)
		{
			_console->Draw(&g_consoleOpen);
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

		struct DrawUiPassData
		{
			RGTextureHandle output{};
		};

		const DrawUiPassData& drawUi{ renderGraph.AddRasterPass<DrawUiPassData>(
			u8"DrawUI",
			[&](RenderGraphBuilder& builder, DrawUiPassData& passData)
			{
				passData.output = builder.UseColorTarget(backBuffer, rhi::RenderTargetAction::Clear_Store,
					LinearColor{ g_cvarClearR.Get(), g_cvarClearG.Get(), g_cvarClearB.Get(), 1.0f });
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
		const RGTextureHandle transient{ renderGraph.CreateTexture(u8"UiCopyRoundTrip", transientDesc) };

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
			u8"CopyBackBufferToTransient",
			[&](RenderGraphBuilder& builder, CopyPassData& passData)
			{
				passData.src = builder.Read(drawUi.output, rhi::PipelineAccess::CopySrc);
				passData.dst = builder.Write(transient, rhi::PipelineAccess::CopyDst);
			},
			copyExecute) };

		const CopyPassData& copyBack{ renderGraph.AddCopyPass<CopyPassData>(
			u8"CopyTransientToBackBuffer",
			[&](RenderGraphBuilder& builder, CopyPassData& passData)
			{
				passData.src = builder.Read(copyOut.dst, rhi::PipelineAccess::CopySrc);
				passData.dst = builder.Write(copyOut.src, rhi::PipelineAccess::CopyDst);
			},
			copyExecute) };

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
				passData.output = builder.UseColorTarget(copyBack.dst, rhi::RenderTargetAction::Load_Store);
			},
			[imguiRenderer](const RenderGraphRegistry& /*registry*/, const ImGuiPassData& /*passData*/, rhi::CommandContext& commandContext)
			{
				imguiRenderer->Render(commandContext);
			});

		renderGraph.Compile();

		// グラフ構造をダンプする(Tools/RenderGraphViewerでHTML可視化できる)。
		// GPU時間(gpuTimings)が回収できるよう、数フレーム流してからダンプする。
		static uint32_t s_frameIndex{ 0 };
		if (++s_frameIndex == 10)
		{
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const Path savedDirectory{ Paths::SavedDirectory() };
			files.MakeDirectoryTree(savedDirectory);
			const Path dumpPath{ PathOps::Combine(savedDirectory, u8"RenderGraphDump.json") };
			renderGraph.ExportJson(dumpPath.c_str());
		}

		renderGraph.Execute();

		swapChain->Present(1);
	}
}
