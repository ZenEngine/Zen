#include <ZnRhi/RhiFwd.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <cstdint>

namespace zen
{
	SpotLightFeature::SpotLightFeature(rhi::Device& device)
		: _gpu{ device }
	{
	}

	SpotLightHandle SpotLightFeature::AcquireLight(const GpuSpotLight& record, bool castShadows)
	{
		const SpotLightHandle handle{ _lights.emplace(SpotLightEntry{ record, castShadows }) };
		Flush();
		return handle;
	}

	void SpotLightFeature::UpdateLight(SpotLightHandle handle, const GpuSpotLight& record, bool castShadows)
	{
		if (SpotLightEntry* entry{ _lights.get(handle) })
		{
			entry->record = record;
			entry->castShadows = castShadows;
			Flush();
		}
	}

	void SpotLightFeature::ReleaseLight(SpotLightHandle handle)
	{
		if (_lights.get(handle) != nullptr)
		{
			_lights.erase(handle);
			Flush();
		}
	}

	void SpotLightFeature::Flush()
	{
		// casters-first に詰める(影を落とすライトを先頭へ)。TryGetLight とシェーダのライト index が
		// 一致するため、シャドウ側は先頭 _shadowCasterCount 灯だけ影マップを作ればよい。
		_packed.clear();
		_packed.reserve(_lights.size());
		for (const SpotLightEntry& entry : _lights)
		{
			if (entry.castShadows)
			{
				_packed.push_back(entry.record);
			}
		}
		_shadowCasterCount = static_cast<uint32_t>(_packed.size());
		for (const SpotLightEntry& entry : _lights)
		{
			if (!entry.castShadows)
			{
				_packed.push_back(entry.record);
			}
		}
		_gpu.Upload(_packed.data(), static_cast<uint32_t>(_packed.size()));
	}
}
