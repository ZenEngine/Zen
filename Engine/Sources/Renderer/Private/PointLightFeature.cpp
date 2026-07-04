#include <ZnRenderer/PointLightFeature.h>
#include <vector>

namespace zen
{
	PointLightFeature::PointLightFeature(rhi::Device& device)
		: _gpu{ device }
	{
	}

	PointLightHandle PointLightFeature::AcquireLight(const GpuPointLight& record)
	{
		const PointLightHandle handle{ _lights.emplace(record) };
		Flush();
		return handle;
	}

	void PointLightFeature::UpdateLight(PointLightHandle handle, const GpuPointLight& record)
	{
		if (GpuPointLight* light{ _lights.get(handle) })
		{
			*light = record;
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
		// 件数が小さい前提で全詰め直し(将来レコードが育ったら dirty range 化)。
		std::vector<GpuPointLight> records{};
		records.reserve(_lights.size());
		for (const GpuPointLight& light : _lights)
		{
			records.push_back(light);
		}
		_gpu.Upload(records.data(), static_cast<uint32_t>(records.size()));
	}
}
