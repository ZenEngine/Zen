#pragma once
#include <cstdint>

namespace zen
{
	enum class RhiValidationLevel
	{ 
		Full,
		Disabled 
	};

	struct DeviceDesc final
	{
	};

	struct BufferDesc final
	{
	};

	struct TextureDesc final
	{

	};

	struct SwapChainDesc final
	{
		void* windowHandle{ nullptr };
		uint32_t numBackBuffers{ 3 };
	};

	class ISwapChain
	{
	public:

	};
	
	class ICommandList
	{
	public:
		virtual ~ICommandList() = default;
		virtual void BeginRenderPass() = 0;
		virtual void EndRenderPass() = 0;
		virtual void Close() = 0;
	};

	class ICommandQueue
	{
	public:
		virtual ~ICommandQueue() = default;
	};

	class IDevice
	{
	public:
		virtual ~IDevice() = default;
	};

	class IInstance
	{
	public:
		virtual ~IInstance() = default;
	};
}