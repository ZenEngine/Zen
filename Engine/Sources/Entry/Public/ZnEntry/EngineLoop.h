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

		/** UI・レンダラをデバイスより先に破棄する。ループ終了後に呼ぶこと。 */
		void Shutdown();

		[[nodiscard]] bool IsExitRequested() const;

	private:
		uint64_t _frameCount{ 0 };
		std::unique_ptr<rhi::Device> _device{};
	};
}
