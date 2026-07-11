#include "MeshRenderCache.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <utility>

namespace zen
{
	MeshRenderCache::MeshRenderCache(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
	{
	}

	MeshRenderCache::~MeshRenderCache()
	{
		DrainRetired();
		for (auto& [guid, entry] : _entries)
		{
			if (entry) { entry->Destroy(_device); }
		}
	}

	const StaticMeshRenderResource* MeshRenderCache::Resolve(const ResStaticMesh& mesh)
	{
		if (const auto it{ _entries.find(mesh.SourceGuid()) }; it != _entries.end())
		{
			return it->second.get();
		}
		const RenderMeshData* data{ mesh.MeshData() };
		if (data == nullptr || data->vertices.empty())
		{
			return nullptr; // CPU データ無し(復号失敗/未ロード)= 未解決
		}
		auto resource{ std::make_unique<StaticMeshRenderResource>(
			StaticMeshRenderResource::Create(_device, _uploads, *data, u8"StaticMesh")) };
		if (!resource->IsValid())
		{
			return nullptr; // GPU 生成失敗(キャッシュしない=次回再試行)
		}
		const StaticMeshRenderResource* raw{ resource.get() };
		_entries.emplace(mesh.SourceGuid(), std::move(resource));
		return raw;
	}

	bool MeshRenderCache::Invalidate(const Guid& guid)
	{
		const auto it{ _entries.find(guid) };
		if (it == _entries.end())
		{
			return false;
		}
		// 即破棄しない: 旧実体を参照する MeshInstance の再バインドが同一呼び出し内で完了し、
		// 実破棄はフレーム末の DrainRetired に遅延する(描画は再バインド後にしか起きない)。
		_retired.push_back(std::move(it->second));
		_entries.erase(it);
		return true;
	}

	void MeshRenderCache::DrainRetired()
	{
		for (auto& retired : _retired)
		{
			if (retired) { retired->Destroy(_device); }
		}
		_retired.clear();
	}
}
