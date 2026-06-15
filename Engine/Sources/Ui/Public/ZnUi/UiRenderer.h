#pragma once
#include <ZnUi/UiApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <unordered_map>
#include <memory>

namespace zen
{
	class UiWindow;
	class RenderGraphResourcePool;
	class RenderGraphProfiler;
	class ImGuiRenderer;
	class ConsoleWindow;

	class ZNUI_API UiRenderer final : public IWindowEventListener
	{
	public:
		explicit UiRenderer(rhi::Device* device);
		~UiRenderer() override;

		void CreateViewport(UiWindow& window);
		void DrawWindows(UiWindow* window);

		//--- 入力は受け取らない(IWindowEventListenerのうちレンダラの関心はリサイズのみ)。
		//    キーバインドやImGui IOへの転送は InputRouter / ImGuiInputBackend が担当する。

		/** ウィンドウのリサイズにスワップチェーンを追従させる。 */
		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;

	private:
		void DrawWindow_RenderThread(rhi::SwapChain* swapChain);
		std::unordered_map<UiWindow*, std::unique_ptr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
		std::unique_ptr<RenderGraphResourcePool> _resourcePool{};
		std::unique_ptr<RenderGraphProfiler> _profiler{};
		std::unique_ptr<ImGuiRenderer> _imgui{};
		std::unique_ptr<ConsoleWindow> _console{};
	};
}
