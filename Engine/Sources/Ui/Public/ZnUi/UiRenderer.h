#pragma once
#include <unordered_map>
#include <ZnCore/Memory/RefCountPtr.h>

namespace zen
{
	namespace rhi
	{
		class Device;
		class SwapChain;
		class CommandContext;
	}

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
		void DrawWindows();

	private:
		void PresentWindow(rhi::CommandContext& commandContext);
		std::unordered_map<UiWindow*, TRefCountPtr<rhi::SwapChain>> _windowToViewport;
		rhi::Device* _device{ nullptr };
	};
}