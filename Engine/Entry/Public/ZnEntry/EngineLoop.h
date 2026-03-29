#pragma once
#include <memory>

namespace zen
{
	class IInstance;
	class IDevice;
	class ISwapChain;
	class ICommandList;
	class ICommandQueue;
	class PlatformBaseWindow;

	class EngineLoop final
	{
	public:
		~EngineLoop();

		/// RHI の初期化とスワップチェーンの作成を行います。
		void PreInit(PlatformBaseWindow* window);
		void Tick();

	private:
		std::unique_ptr<IInstance> _instance;
		std::unique_ptr<IDevice> _device;
		std::unique_ptr<ISwapChain> _swapChain;
		std::unique_ptr<ICommandList> _commandList;
		ICommandQueue* _graphicsQueue{ nullptr };
		uint32_t _viewportWidth{ 0 };
		uint32_t _viewportHeight{ 0 };
	};
}