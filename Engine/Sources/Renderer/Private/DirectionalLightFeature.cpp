#include <ZnRenderer/DirectionalLightFeature.h>
#include <vector>

namespace zen
{
	DirectionalLightFeature::DirectionalLightFeature(rhi::Device& device)
		: _gpu{ device }
	{
	}

	DirectionalLightHandle DirectionalLightFeature::AcquireLight(const GpuDirectionalLight& record)
	{
		const DirectionalLightHandle handle{ _lights.emplace(record) };
		Flush();
		return handle;
	}

	void DirectionalLightFeature::UpdateLight(DirectionalLightHandle handle, const GpuDirectionalLight& record)
	{
		if (GpuDirectionalLight* light{ _lights.get(handle) })
		{
			*light = record;
			Flush();
		}
	}

	void DirectionalLightFeature::ReleaseLight(DirectionalLightHandle handle)
	{
		if (_lights.get(handle) != nullptr)
		{
			_lights.erase(handle);
			Flush();
		}
	}

	bool DirectionalLightFeature::TryGetFirstLight(GpuDirectionalLight& outLight) const
	{
		for (const GpuDirectionalLight& light : _lights)
		{
			outLight = light;
			return true;
		}
		return false;
	}

	void DirectionalLightFeature::Flush()
	{
		// 件数が小さい前提で全詰め直し(将来レコードが育ったら dirty range 化)。
		std::vector<GpuDirectionalLight> records{};
		records.reserve(_lights.size());
		for (const GpuDirectionalLight& light : _lights)
		{
			records.push_back(light);
		}
		_gpu.Upload(records.data(), static_cast<uint32_t>(records.size()));
	}
}
