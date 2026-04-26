#pragma once
#include <cstdint>

namespace zen
{
	class EngineLoop final
	{
	public:
		void PreInit();
		void Tick();

	private:
		uint64_t _frameCount{ 0 };
	};
}