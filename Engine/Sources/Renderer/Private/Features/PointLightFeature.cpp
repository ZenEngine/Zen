#include <ZnRhi/RhiFwd.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PointLightFeature.h>
#include <cstdint>

namespace zen
{
	PointLightFeature::PointLightFeature(rhi::Device& device)
		: _gpu{ device }
	{
	}

	PointLightHandle PointLightFeature::AcquireLight(const GpuPointLight& record, bool castShadows)
	{
		const PointLightHandle handle{ _lights.emplace(PointLightEntry{ record, castShadows }) };
		Flush();
		return handle;
	}

	void PointLightFeature::UpdateLight(PointLightHandle handle, const GpuPointLight& record, bool castShadows)
	{
		if (PointLightEntry* entry{ _lights.get(handle) })
		{
			entry->record = record;
			entry->castShadows = castShadows;
			Flush();
		}
	}

	void PointLightFeature::ReleaseLight(PointLightHandle handle)
	{
		if (_lights.get(handle) != nullptr)
		{
			_lights.erase(handle);
			Flush();
		}
	}

	void PointLightFeature::Flush()
	{
		// casters-first に詰める(影を落とすライトを先頭へ)。ポイント影は先頭 1 灯のみ対応で、
		// caster が居れば index 0 が caster になる(シェーダの「light 0 = point shadow」前提と一致)。
		_packed.clear();
		_packed.reserve(_lights.size());
		for (const PointLightEntry& entry : _lights)
		{
			if (entry.castShadows)
			{
				_packed.push_back(entry.record);
			}
		}
		_shadowCasterCount = static_cast<uint32_t>(_packed.size());
		for (const PointLightEntry& entry : _lights)
		{
			if (!entry.castShadows)
			{
				_packed.push_back(entry.record);
			}
		}
		_gpu.Upload(_packed.data(), static_cast<uint32_t>(_packed.size()));
	}
}
