#pragma once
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

	class UiRenderer final : public IWindowEventListener
	{
	public:
		explicit UiRenderer(rhi::Device* device);
		~UiRenderer() override;

		void CreateViewport(UiWindow& window);
		void DrawWindows(UiWindow* window);

		/** ウィンドウのリサイズにスワップチェーンを追従させる。 */
		void OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight) override;

		//--- 入力をImGui IOへ転送する(HAL経由の自前プラットフォームバックエンド)。
		void OnMouseMove(PlatformBaseWindow& window, float x, float y) override;
		void OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed) override;
		void OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY) override;
		void OnKey(PlatformBaseWindow& window, Key key, bool pressed) override;
		void OnChar(PlatformBaseWindow& window, uint32_t codepoint) override;
		void OnFocusChanged(PlatformBaseWindow& window, bool focused) override;
		void OnDpiChanged(PlatformBaseWindow& window, float dpiScale) override;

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
