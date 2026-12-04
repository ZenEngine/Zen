#include <ZnRhi/RhiFwd.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <vector>

namespace zen
{
	DirectionalLightFeature::DirectionalLightFeature(rhi::Device& device)
		: _gpu{ device }
	{
	}

	DirectionalLightHandle DirectionalLightFeature::AcquireLight(const GpuDirectionalLight& record, bool castShadows,
		const DirectionalLightShadowSettings& shadow)
	{
		const DirectionalLightHandle handle{ _lights.emplace(DirectionalLightEntry{ record, castShadows, shadow }) };
		Flush();
		return handle;
	}

	void DirectionalLightFeature::UpdateLight(DirectionalLightHandle handle, const GpuDirectionalLight& record, bool castShadows,
		const DirectionalLightShadowSettings& shadow)
	{
		if (DirectionalLightEntry* entry{ _lights.get(handle) })
		{
			entry->record = record;
			entry->castShadows = castShadows;
			entry->shadow = shadow;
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
		for (const DirectionalLightEntry& entry : _lights)
		{
			outLight = entry.record;
			return true;
		}
		return false;
	}

	bool DirectionalLightFeature::FirstLightCastsShadows() const
	{
		for (const DirectionalLightEntry& entry : _lights)
		{
			return entry.castShadows;
		}
		return false;
	}

	DirectionalLightShadowSettings DirectionalLightFeature::FirstLightShadowSettings() const
	{
		for (const DirectionalLightEntry& entry : _lights)
		{
			return entry.shadow;
		}
		return DirectionalLightShadowSettings{};
	}

	void DirectionalLightFeature::Flush()
	{
		// 件数が小さい前提で全詰め直し(将来レコードが育ったら dirty range 化)。
		std::vector<GpuDirectionalLight> records{};
		records.reserve(_lights.size());
		for (const DirectionalLightEntry& entry : _lights)
		{
			records.push_back(entry.record);
		}
		_gpu.Upload(records.data(), static_cast<uint32_t>(records.size()));
	}
}
