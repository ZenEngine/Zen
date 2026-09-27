#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRhi/Rhi.h>
#include <utility>
#include <vector>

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
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderTerrainSystem::Resolve(create)"); // GPU generation + upload enqueue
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
				for (ListenerEntry& entry : _retireListeners)
				{
					entry.listener(*it->second);
				}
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

	uint32_t RenderTerrainSystem::AddRetireListener(RetireListener listener)
	{
		const uint32_t token{ _nextListenerToken++ };
		_retireListeners.push_back(ListenerEntry{ .token = token, .listener = std::move(listener) });
		return token;
	}

	void RenderTerrainSystem::RemoveRetireListener(const uint32_t token)
	{
		std::erase_if(_retireListeners, [token](const ListenerEntry& entry) { return entry.token == token; });
	}

	bool RenderTerrainSystem::UploadWorldDataLayer(const TerrainRenderResource& resource, const uint32_t nodeIndex,
		const uint32_t slot, const Span<const uint8_t> data)
	{
		for (auto& [key, owned] : _terrains)
		{
			if (owned.get() == &resource)
			{
				return owned->UploadWorldDataLayer(_device, _uploads, nodeIndex, slot, data);
			}
		}
		return false; // 所有外(retire 済み・別システム)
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
