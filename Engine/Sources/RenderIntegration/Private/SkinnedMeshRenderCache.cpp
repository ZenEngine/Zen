#include "SkinnedMeshRenderCache.h"
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	SkinnedMeshRenderCache::~SkinnedMeshRenderCache()
	{
		DrainRetired();
		for (auto& [guid, resource] : _entries)
		{
			resource->Destroy(_device);
		}
	}

	const SkinnedMeshRenderResource* SkinnedMeshRenderCache::Resolve(const ResSkinnedMesh& mesh)
	{
		if (const auto it{ _entries.find(mesh.SourceGuid()) }; it != _entries.end())
		{
			return it->second.get();
		}
		const SkinnedRenderMeshData* data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr;
		}
		auto resource{ std::make_unique<SkinnedMeshRenderResource>(
			SkinnedMeshRenderResource::Create(_device, _uploads, *data, u8"SkinnedMesh")) };
		if (!resource->IsValid())
		{
			resource->Destroy(_device);
			return nullptr;
		}
		return _entries.emplace(mesh.SourceGuid(), std::move(resource)).first->second.get();
	}

	bool SkinnedMeshRenderCache::Invalidate(const Guid& guid)
	{
		const auto it{ _entries.find(guid) };
		if (it == _entries.end())
		{
			return false;
		}
		_retired.push_back(std::move(it->second));
		_entries.erase(it);
		return true;
	}

	void SkinnedMeshRenderCache::DrainRetired()
	{
		for (auto& resource : _retired)
		{
			resource->Destroy(_device);
		}
		_retired.clear();
	}
}
