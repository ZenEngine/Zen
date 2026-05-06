#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <cstdint>

namespace zen
{
	namespace rhi
	{
		class Device;
	}

	class EngineLoop final
	{
	public:
		void PreInit();
		void Tick();

	private:
		uint64_t _frameCount{ 0 };
		TRefCountPtr<rhi::Device> _device{};
	};
}