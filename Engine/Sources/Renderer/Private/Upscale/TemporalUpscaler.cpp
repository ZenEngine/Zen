#include <ZnRenderer/Upscale/TemporalUpscaler.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTemporalUpscaler, Info, All);

	namespace
	{
		// 登録はプロセスに 1 つ(起動時 / プラグインの load・unload = 描画が走っていない位相でだけ変わる)。
		TemporalUpscalerFactory g_factory{ nullptr };
		uint64_t g_generation{ 1 };
	}

	bool RegisterTemporalUpscaler(const TemporalUpscalerFactory factory)
	{
		if (factory == nullptr)
		{
			return false;
		}
		if (g_factory != nullptr && g_factory != factory)
		{
			ZEN_LOG(LogTemporalUpscaler, Error,
				u8"[TemporalUpscaler] 外部アップスケーラは既に登録されています(同時に積めるのは 1 つ)。後から来た登録は無視します");
			return false;
		}
		if (g_factory != factory)
		{
			g_factory = factory;
			++g_generation;
		}
		return true;
	}

	void UnregisterTemporalUpscaler(const TemporalUpscalerFactory factory)
	{
		if (g_factory != nullptr && g_factory == factory)
		{
			g_factory = nullptr;
			++g_generation;
		}
	}

	void NotifyTemporalUpscalerChanged() noexcept
	{
		++g_generation;
	}

	uint64_t TemporalUpscalerGeneration() noexcept
	{
		return g_generation;
	}

	std::unique_ptr<ITemporalUpscaler> CreateTemporalUpscaler(const RenderPipelineBuildContext& context)
	{
		return g_factory != nullptr ? g_factory(context) : nullptr;
	}
}
