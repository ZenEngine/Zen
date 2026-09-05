#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	RenderTerrainSystem::RenderTerrainSystem(rhi::Device& device, GpuUploadManager& uploads, MaterialSystem& materials)
		: _device{ device }
		, _uploads{ uploads }
		, _materials{ materials }
	{
	}

	RenderTerrainSystem::~RenderTerrainSystem()
	{
		DrainRetired();
		for (auto& [key, terrain] : _terrains)
		{
			terrain->Destroy(_device);
		}
		_terrains.clear();
	}

	const TerrainRenderResource* RenderTerrainSystem::Resolve(const RenderAssetKey& key, const TerrainRenderView& view)
	{
		if (const auto it{ _terrains.find(key) }; it != _terrains.end())
		{
			return it->second.get();
		}
		std::unique_ptr<TerrainRenderResource> resource{ TerrainRenderResource::Create(_device, _uploads, _materials, view) };
		if (!resource || !resource->IsValid())
		{
			return nullptr;
		}
		const TerrainRenderResource* result{ resource.get() };
		_terrains.emplace(key, std::move(resource));
		return result;
	}

	const TerrainRenderResource* RenderTerrainSystem::Find(const RenderAssetKey& key) const noexcept
	{
		const auto it{ _terrains.find(key) };
		return it != _terrains.end() ? it->second.get() : nullptr;
	}

	bool RenderTerrainSystem::Invalidate(const Guid& id)
	{
		bool any{ false };
		for (auto it{ _terrains.begin() }; it != _terrains.end();)
		{
			if (it->first.id == id)
			{
				_retired.push_back(std::move(it->second));
				it = _terrains.erase(it);
				any = true;
			}
			else
			{
				++it;
			}
		}
		return any;
	}

	void RenderTerrainSystem::DrainRetired()
	{
		for (std::unique_ptr<TerrainRenderResource>& retired : _retired)
		{
			retired->Destroy(_device);
		}
		_retired.clear();
	}
}
