#include <ZnRenderIntegration/WorldPartitionRenderSink.h>

#include "Binders/BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Math/Matrix44.h>

namespace zen
{
	/**
	* セル 1 個ぶん: 準備で解決した資産と、公開中の描画ハンドル。TResourcePtr は所有しない参照(資産は ResourceManager の正本が持つ。
	* 参照 0 での解放は無い = セル単位の資産の解放は §14.8 の次段で lease にする)。
	*/
	struct WorldPartitionRenderSink::CellBinding final
	{
		std::vector<TResourcePtr<ResStaticMesh>> meshes{};      // chunk.assets と同じ並び(メッシュでない枡は空)
		std::vector<TResourcePtr<ResMaterial>> materials{};     // 同上(マテリアルでない枡は空)
		std::vector<MeshHandle> handles{};                      // 公開中の個体(AddCell 〜 RemoveCell)
		bool requested{ false };                                // 初回のロード要求を出したか
	};

	WorldPartitionRenderSink::WorldPartitionRenderSink(WorldRenderAttachment& attachment)
		: _attachment{ attachment }
	{
	}

	WorldPartitionRenderSink::~WorldPartitionRenderSink()
	{
		// 契約では World Partition が先に全セルを外す。残っていても描画側へ返してから死ぬ(取り残さない)。
		for (auto& [cell, binding] : _cells)
		{
			if (!binding->handles.empty())
			{
				const RenderSceneSyncWindowScope window{};
				for (const MeshHandle handle : binding->handles)
				{
					_attachment.Scene().GetMeshFeature().ReleaseMesh(handle);
				}
			}
		}
	}

	bool WorldPartitionRenderSink::PrepareCell(const uint32_t cell, const wp::StaticGeometryChunk& chunk)
	{
		std::unique_ptr<CellBinding>& slot{ _cells[cell] };
		if (slot == nullptr)
		{
			slot = std::make_unique<CellBinding>();
		}
		CellBinding& binding{ *slot };
		ResourceManager& resources{ _attachment.Binding().BindContext().resources };
		binding.meshes.resize(chunk.assets.size());
		binding.materials.resize(chunk.assets.size());

		// 枡の種類(メッシュかマテリアルか)は個体の参照の仕方で決まる。
		std::vector<uint8_t> kind(chunk.assets.size(), 0); // 1 = メッシュ / 2 = マテリアル
		for (const wp::StaticGeometryInstance& instance : chunk.instances)
		{
			kind[instance.mesh] = 1;
			for (const uint32_t material : instance.materialOverrides)
			{
				if (material != wp::kDefaultMaterial)
				{
					kind[material] = 2;
				}
			}
		}
		bool ready{ true };
		std::vector<ResourceId> missing{};
		for (uint32_t asset{ 0 }; asset < chunk.assets.size(); ++asset)
		{
			const ResourceId id{ chunk.assets[asset] };
			if (kind[asset] == 1 && !binding.meshes[asset])
			{
				binding.meshes[asset] = resources.TryGet<ResStaticMesh>(id, LoadPolicy::SelfOnly);
				if (!binding.meshes[asset])
				{
					ready = false;
					missing.push_back(id);
				}
			}
			else if (kind[asset] == 2 && !binding.materials[asset])
			{
				binding.materials[asset] = resources.TryGet<ResMaterial>(id);
				if (!binding.materials[asset])
				{
					ready = false;
					missing.push_back(id);
				}
			}
		}
		// メッシュの既定マテリアルも揃うまで待つ(未達の slot を fallback で焼き込まない)。
		for (const TResourcePtr<ResStaticMesh>& mesh : binding.meshes)
		{
			if (!mesh)
			{
				continue;
			}
			for (const ResourceId& material : mesh->DefaultMaterials())
			{
				if (material.IsValid() && !resources.TryGet<ResMaterial>(material))
				{
					ready = false;
					missing.push_back(material);
				}
			}
		}
		if (!ready && !binding.requested && !missing.empty())
		{
			resources.RequestRoots(Span<const ResourceId>{ missing.data(), missing.size() }); // 初回だけ(行ベースで冪等)
			binding.requested = true;
		}
		return ready;
	}

	void WorldPartitionRenderSink::AddCell(const uint32_t cell, const wp::StaticGeometryChunk& chunk)
	{
		const auto found{ _cells.find(cell) };
		if (found == _cells.end())
		{
			return; // 準備を通っていない(契約違反。World Partition は Prepare の後でだけ呼ぶ)
		}
		CellBinding& binding{ *found->second };
		const RenderBindContext& context{ _attachment.Binding().BindContext() };
		MeshFeature& meshes{ _attachment.Scene().GetMeshFeature() };
		const RenderSceneSyncWindowScope window{};
		binding.handles.reserve(chunk.instances.size());
		for (const wp::StaticGeometryInstance& instance : chunk.instances)
		{
			const TResourcePtr<ResStaticMesh>& mesh{ binding.meshes[instance.mesh] };
			const StaticMeshRenderResource* resource{ mesh ? context.bridge.ResolveMesh(*mesh) : nullptr };
			if (resource == nullptr)
			{
				continue; // GPU 実体を作れない(ResolveMesh がログを出す)
			}
			uint32_t slotCount{ 1 };
			for (const SubMesh& subMesh : resource->SubMeshes())
			{
				slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
			}
			TArray<TResourcePtr<ResMaterial>> overrides{};
			for (const uint32_t material : instance.materialOverrides)
			{
				overrides.Add(material != wp::kDefaultMaterial ? binding.materials[material] : TResourcePtr<ResMaterial>{});
			}
			SlotMaterialResolution resolved{ ResolveSlotMaterials(context, slotCount, overrides, mesh->DefaultMaterials()) };
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(instance.scale, instance.rotation, instance.translation) };
			binding.handles.push_back(meshes.AcquireMesh(*resource, std::move(resolved.slots), transform));
		}
	}

	void WorldPartitionRenderSink::RemoveCell(const uint32_t cell)
	{
		const auto found{ _cells.find(cell) };
		if (found == _cells.end() || found->second->handles.empty())
		{
			return;
		}
		MeshFeature& meshes{ _attachment.Scene().GetMeshFeature() };
		const RenderSceneSyncWindowScope window{};
		for (const MeshHandle handle : found->second->handles)
		{
			meshes.ReleaseMesh(handle);
		}
		found->second->handles.clear();
	}

	void WorldPartitionRenderSink::ReleaseCell(const uint32_t cell)
	{
		const auto found{ _cells.find(cell) };
		if (found != _cells.end() && found->second->handles.empty())
		{
			_cells.erase(found); // 準備の結果を捨てる
		}
	}

	uint32_t WorldPartitionRenderSink::GetRegisteredInstanceCount() const noexcept
	{
		uint32_t count{ 0 };
		for (const auto& [cell, binding] : _cells)
		{
			count += static_cast<uint32_t>(binding->handles.size());
		}
		return count;
	}
}
