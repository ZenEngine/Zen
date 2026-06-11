#pragma once
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <cstdint>

namespace zen
{
	class EngineLoop final
	{
	public:
		EngineLoop() = default;
		~EngineLoop();

		void PreInit();
		void Tick();

	private:
		uint64_t _frameCount{ 0 };
		std::unique_ptr<rhi::Device> _device{};
	};
}
