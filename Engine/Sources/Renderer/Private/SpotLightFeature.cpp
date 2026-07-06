#include <ZnRenderer/SpotLightFeature.h>
#include <vector>

namespace zen
{
	SpotLightFeature::SpotLightFeature(rhi::Device& device)
		: _gpu{ device }
	{
	}

	SpotLightHandle SpotLightFeature::AcquireLight(const GpuSpotLight& record)
	{
		const SpotLightHandle handle{ _lights.emplace(record) };
		Flush();
		return handle;
	}

	void SpotLightFeature::UpdateLight(SpotLightHandle handle, const GpuSpotLight& record)
	{
		if (GpuSpotLight* light{ _lights.get(handle) })
		{
			*light = record;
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
		std::vector<GpuSpotLight> records{};
		records.reserve(_lights.size());
		for (const GpuSpotLight& light : _lights)
		{
			records.push_back(light);
		}
		_gpu.Upload(records.data(), static_cast<uint32_t>(records.size()));
	}
}
