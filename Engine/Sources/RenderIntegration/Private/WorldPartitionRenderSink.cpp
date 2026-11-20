#include <ZnRenderIntegration/WorldPartitionRenderSink.h>

#include "Binders/BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/MeshFeature.h> // InstanceRandomSeedFrom
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Math/Matrix44.h>

namespace zen
{
	/**
	* セル 1 個ぶん: 準備で解決した資産と、公開中の描画物の ID。meshes のピンが、描画物が使っている世代の資産(と、その GPU 実体)を
	* 生かす(外す変更を積んでから放す = RemoveCell → ReleaseCell の順。§7-6 の寿命の規則)。
	*/
	struct WorldPartitionRenderSink::CellBinding final
	{
		std::vector<TResourcePtr<ResStaticMesh>> meshes{};      // chunk.assets と同じ並び(メッシュでない枡は空)
		std::vector<TResourcePtr<ResMaterial>> materials{};     // 同上(マテリアルでない枡は空)
		std::vector<StaticMeshObjectId> objects{};                // 公開中の個体(AddCell 〜 RemoveCell)
		bool requested{ false };                                // 初回のロード要求を出したか
	};

	WorldPartitionRenderSink::WorldPartitionRenderSink(WorldRenderAttachment& attachment)
		: _attachment{ attachment }
	{
	}

	WorldPartitionRenderSink::~WorldPartitionRenderSink()
	{
		// 契約では World Partition が先に全セルを外す。残っていても「外す」を積んでから死ぬ(取り残さない)。
		// 積んだ分は、結線層の次の同期点か、結線層の破棄(binding はこの sink より後に死ぬ)で適用される。
		for (auto& [cell, binding] : _cells)
		{
			RemoveObjects(*binding);
		}
	}

	void WorldPartitionRenderSink::RemoveObjects(CellBinding& binding)
	{
		const RenderBindContext& context{ _attachment.Binding().BindContext() };
		for (const StaticMeshObjectId object : binding.objects)
		{
			context.commands.Push<u8"StaticMesh.Remove">(&MeshFeature::RemoveStaticMesh, object);
			context.objectIds.staticMeshes.Release(object);
		}
		binding.objects.clear();
	}

	bool WorldPartitionRenderSink::PrepareCell(const uint32_t cell, const wp::StaticGeometryChunk& chunk)
	{
		std::unique_ptr<CellBinding>& slot{ _cells[cell] };
		if (slot == nullptr)
		{
			slot = std::make_unique<CellBinding>();
		}
		CellBinding& binding{ *slot };
		const RenderBindContext& context{ _attachment.Binding().BindContext() };
		ResourceManager& resources{ context.resources };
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
		// メッシュの GPU への準備も待つ(読めた時点で要求を出す。準備済みの資産だけを描画へ送る = §7-6)。
		// 準備できない資産(描画データなし・生成に失敗)は待たない: その個体は AddCell が飛ばす。
		for (const TResourcePtr<ResStaticMesh>& mesh : binding.meshes)
		{
			if (!mesh)
			{
				continue;
			}
			if (context.bridge.RequestMesh(*mesh) == RenderResourceBridge::MeshReadiness::Preparing)
			{
				ready = false;
			}
			for (const ResourceId& material : mesh->DefaultMaterials())
			{
				if (!material.IsValid())
				{
					continue;
				}
				const TResourcePtr<ResMaterial> loaded{ resources.TryGet<ResMaterial>(material) };
				if (!loaded)
				{
					ready = false;
					missing.push_back(material);
					continue;
				}
				// マテリアルの PSO も待つ(読めた時点で生成を頼む。AddCell は結び直さないので、揃ってから公開する)。
				bool pending{ false };
				(void)context.bridge.FindOrRequestMaterial(*loaded, pending);
				ready = ready && !pending;
			}
		}
		for (const TResourcePtr<ResMaterial>& material : binding.materials)
		{
			if (material)
			{
				bool pending{ false };
				(void)context.bridge.FindOrRequestMaterial(*material, pending);
				ready = ready && !pending;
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
		// 描画シーンへは書かない: 個体ごとの「今の状態」をコマンドとして積むだけ(適用は次の同期点の後。StaticMeshComponent の結線と同じ経路)。
		binding.objects.reserve(chunk.instances.size());
		uint32_t instanceIndex{ 0 };
		for (const wp::StaticGeometryInstance& instance : chunk.instances)
		{
			const uint32_t index{ instanceIndex++ };
			const TResourcePtr<ResStaticMesh>& mesh{ binding.meshes[instance.mesh] };
			// 準備済みの GPU 実体(PrepareCell が待った)。無い = 準備できない資産(描画データなし・生成に失敗。bridge がログを出す)。
			const StaticMeshRenderResource* resource{ mesh ? context.bridge.FindOrRequestMesh(*mesh) : nullptr };
			if (resource == nullptr)
			{
				continue;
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
			const StaticMeshObjectId object{ context.objectIds.staticMeshes.Allocate() };
			const uint32_t pickingId{ 0 }; // Entity が無いので選択の対象外
			// Per-Instance Random の種 = セルと、セルの中の順番から(同じ個体は読み直しても同じ値)。
			context.commands.Push<u8"StaticMesh.Set">(&MeshFeature::SetStaticMesh, object,
				RenderAssetKey{ mesh->SourceGuid(), mesh->Generation() }, std::move(resolved.slots),
				Matrix44f::FromScaleRotationTranslation(instance.scale, instance.rotation, instance.translation),
				pickingId, MeshFeature::InstanceRandomSeedFrom((static_cast<uint64_t>(cell) << 32) | index));
			binding.objects.push_back(object);
		}
	}

	void WorldPartitionRenderSink::RemoveCell(const uint32_t cell)
	{
		const auto found{ _cells.find(cell) };
		if (found == _cells.end() || found->second->objects.empty())
		{
			return;
		}
		RemoveObjects(*found->second);
	}

	void WorldPartitionRenderSink::ReleaseCell(const uint32_t cell)
	{
		const auto found{ _cells.find(cell) };
		if (found != _cells.end() && found->second->objects.empty())
		{
			_cells.erase(found); // 準備の結果を捨てる(資産のピンもここで放す = 「外す」を積んだ後)
		}
	}

	uint32_t WorldPartitionRenderSink::GetRegisteredInstanceCount() const noexcept
	{
		uint32_t count{ 0 };
		for (const auto& [cell, binding] : _cells)
		{
			count += static_cast<uint32_t>(binding->objects.size());
		}
		return count;
	}
}
