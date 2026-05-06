#pragma once
#include <cstdint>
#include <memory>

namespace zen::rhi
{
	class Instance;
	class Adapter;
	class Device;
}

namespace zen
{
	class EngineLoop final
	{
	public:
		void PreInit();
		void Tick();

	private:
		uint64_t _frameCount{ 0 };

		std::unique_ptr<rhi::Instance> _rhiInstance{};
		std::unique_ptr<rhi::Adapter> _selectedAdapter{};
		/// デバイスのライフタイムは _selectedAdapter が管理します。
		rhi::Device* _device{ nullptr };
	};
}