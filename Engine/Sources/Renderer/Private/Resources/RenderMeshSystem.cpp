#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRhi/Rhi.h>
#include <utility>

namespace zen
{
	RenderMeshSystem::RenderMeshSystem(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
	{
	}

	RenderMeshSystem::~RenderMeshSystem()
	{
		// 生存分も含めて解放(RenderSystem 破棄時=device より先)。
		DrainRetired();
		for (auto& [mesh, entry] : _blas)
		{
			if (entry.handle.IsValid()) { _device.DestroyAccelStruct(entry.handle); }
		}
		_blas.clear();
		for (auto& [key, mesh] : _meshes)
		{
			if (mesh) { mesh->Destroy(_device); }
		}
		_meshes.clear();
		for (auto& [key, mesh] : _skinned)
		{
			if (mesh) { mesh->Destroy(_device); }
		}
		_skinned.clear();
	}

	const StaticMeshRenderResource* RenderMeshSystem::Resolve(
		const RenderAssetKey& key, const RenderMeshView& data)
	{
		if (const auto it{ _meshes.find(key) }; it != _meshes.end())
		{
			return it->second.get();
		}
		if (data.vertices.empty())
		{
			return nullptr; // CPU データ無し(復号失敗/未ロード)= 未解決
		}
		auto resource{ std::make_unique<StaticMeshRenderResource>(
			StaticMeshRenderResource::Create(_device, _uploads, data, u8"StaticMesh")) };
		if (!resource->IsValid())
		{
			return nullptr; // GPU 生成失敗(キャッシュしない=次回再試行)
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderMeshSystem::Resolve(create)"); // GPU generation + upload enqueue
		return _meshes.emplace(key, std::move(resource)).first->second.get();
	}

	const SkinnedMeshRenderResource* RenderMeshSystem::ResolveSkinned(
		const RenderAssetKey& key, const SkinnedRenderMeshView& data,
		const Span<const LoadedSkinnedMeshLod> lods)
	{
		if (const auto it{ _skinned.find(key) }; it != _skinned.end())
		{
			return it->second.get();
		}
		auto resource{ std::make_unique<SkinnedMeshRenderResource>(
			SkinnedMeshRenderResource::Create(_device, _uploads, data, u8"SkinnedMesh")) };
		if (!resource->IsValid())
		{
			resource->Destroy(_device);
			return nullptr;
		}
		// 離散 LOD(LOD1..)。cooked 順のまま積む(しきい値は cook 済み。SkinnedMeshLod.md)。
		for (const LoadedSkinnedMeshLod& lod : lods)
		{
			resource->AddLod(_device, _uploads, lod.view, lod.screenSize);
		}
		RenderSceneWriteGate::NoteSharedServiceUse(u8"RenderMeshSystem::ResolveSkinned(create)"); // GPU generation + upload enqueue
		return _skinned.emplace(key, std::move(resource)).first->second.get();
	}

	bool RenderMeshSystem::Invalidate(const Guid& id)
	{
		bool any{ false };
		for (auto it{ _meshes.begin() }; it != _meshes.end();)
		{
			if (it->first.id == id)
			{
				// メッシュ実体と一体の BLAS は即時破棄する(旧実体はもう収集されない。
				// in-flight フレームの参照は RHI の遅延破棄がフェンスで守る)。
				if (const auto blasIt{ _blas.find(it->second.get()) }; blasIt != _blas.end())
				{
					if (blasIt->second.handle.IsValid()) { _device.DestroyAccelStruct(blasIt->second.handle); }
					_blas.erase(blasIt);
				}
				// GPU バッファは retire 列へ(呼び側 binder が同一呼び出し内で再バインドし、
				// 実破棄はフレーム末 DrainRetired=描画は再バインド後にしか起きない)。
				_retiredMeshes.push_back(std::move(it->second));
				it = _meshes.erase(it);
				any = true;
			}
			else
			{
				++it;
			}
		}
		for (auto it{ _skinned.begin() }; it != _skinned.end();)
		{
			if (it->first.id == id)
			{
				_retiredSkinned.push_back(std::move(it->second));
				it = _skinned.erase(it);
				any = true;
			}
			else
			{
				++it;
			}
		}
		return any;
	}

	void RenderMeshSystem::DrainRetired()
	{
		for (auto& retired : _retiredMeshes)
		{
			if (retired) { retired->Destroy(_device); }
		}
		_retiredMeshes.clear();
		for (auto& retired : _retiredSkinned)
		{
			if (retired) { retired->Destroy(_device); }
		}
		_retiredSkinned.clear();
	}

	uint64_t RenderMeshSystem::BeginBlasUpdate()
	{
		++_blasTick;
		for (auto it{ _blas.begin() }; it != _blas.end();)
		{
			BlasEntry& entry{ it->second };
			if (entry.lastUsedTick + kBlasRetireTicks <= _blasTick)
			{
				if (entry.handle.IsValid()) { _device.DestroyAccelStruct(entry.handle); }
				it = _blas.erase(it);
				continue;
			}
			// ビルドを記録したフレームが終わった(= その提出が済んだ)BLAS は scratch を返す。GPU 完了までは RHI が遅延する。
			// 静的メッシュの BLAS は作り直さない(頂点バッファが変われば BLAS ごと作り直す)ので scratch は二度と使わない。
			if (entry.built && !entry.scratchReleased && entry.handle.IsValid() && entry.builtFrame < _device.FrameCount())
			{
				_device.ReleaseAccelStructScratch(entry.handle);
				entry.scratchReleased = true;
			}
			++it;
		}
		return _blasTick;
	}

	RenderMeshSystem::BlasEntry& RenderMeshSystem::AccessBlas(const StaticMeshRenderResource& mesh)
	{
		BlasEntry& entry{ _blas[&mesh] };
		if (entry.lastUsedTick == 0)
		{
			entry.lastUsedTick = _blasTick; // 新規スロットは現 tick 起点(即 sweep されない)
		}
		return entry;
	}
}
