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

	struct SwapChainDesc final
	{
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