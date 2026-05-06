#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <memory>
#include <cstdint>

namespace zen
{
	namespace rhi
	{
		class Device;
		class Instance;
	}

	class EngineLoop final
	{
	public:
		EngineLoop() = default;
		~EngineLoop();

		void PreInit();
		void Tick();

	private:
		uint64_t _frameCount{ 0 };
		std::unique_ptr<rhi::Instance> _instance{};
		TRefCountPtr<rhi::Device> _device{};
	};
}