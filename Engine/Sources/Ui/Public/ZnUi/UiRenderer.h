#pragma once
#include <ZnRhi/RhiFwd.h>
#include <unordered_map>
#include <memory>

namespace zen
{
	class UiWindow;

	class UiRenderer
	{
	public:
		explicit UiRenderer(rhi::Device* device)
			: _device{ device }
		{
		}

		~UiRenderer();

		void CreateViewport(UiWindow& window);
		void DrawWindows(UiWindow* window);

	private:
		void DrawWindow_RenderThread(rhi::SwapChain* swapChain);
		std::unordered_map<UiWindow*, std::unique_ptr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
	};
}
