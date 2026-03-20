#pragma once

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

	class ISwapChain
	{
	public:

	};

	class IDevice
	{
	public:
		virtual ~IDevice() = default;
	};
}