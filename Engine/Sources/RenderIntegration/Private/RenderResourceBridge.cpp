#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <vector>
#include <ZnEngine/Assets/ResMaterial.h> // SourceGuid(Resolve のキー)
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include "MaterialBindingCache.h"
#include "TextureResidency.h"
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>

namespace zen
{
	RenderResourceBridge::RenderResourceBridge(ResourceManager& resources, RenderScene& scene,
		RenderTextureSystem& renderTextures, RenderMeshSystem& renderMeshes, RenderTerrainSystem& renderTerrains)
		: _resources{ resources }
		, _renderTextures{ renderTextures }
		, _renderMeshes{ renderMeshes }
		, _renderTerrains{ renderTerrains }
		, _textures{ std::make_unique<TextureResidency>(renderTextures) }
		, _materials{ std::make_unique<MaterialBindingCache>(
			resources, *_textures, scene.GetMaterialSystem(), scene.GetMaterialShaderCache(), scene.GetSamplerCache()) }
	{
	}

	RenderResourceBridge::~RenderResourceBridge() = default;

	const StaticMeshRenderResource* RenderResourceBridge::ResolveMesh(const ResStaticMesh& mesh)
	{
		const RenderMeshView* data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr; // 未ロード/復号失敗 = 未解決
		}
		const StaticMeshRenderResource* resource{
			_renderMeshes.Resolve(RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() }, *data) };
		if (resource != nullptr)
		{
			// GPU 化済み = レンダー CPU bulk は不要(upload は staging へ同期 memcpy 済み)。
			// GPU 実体はグローバル共有(Guid+世代キー)なので evict は無条件で安全。payload
			// (subMeshes/凸包)と complex コリジョンは常駐のまま=物理/可視化は動き続ける。
			_resources.EvictCpuBulk(AssetId{ mesh.SourceGuid() });
		}
		return resource;
	}

	const SkinnedMeshRenderResource* RenderResourceBridge::ResolveSkinnedMesh(const ResSkinnedMesh& mesh)
	{
		const SkinnedRenderMeshView* data{ mesh.MeshData() };
		if (data == nullptr)
		{
			return nullptr;
		}
		return _renderMeshes.ResolveSkinned(
			RenderAssetKey{ mesh.SourceGuid(), mesh.Generation() }, *data, mesh.Lods());
	}

	uint32_t RenderResourceBridge::ResolveTexture(const ResTexture& texture)
	{
		return _textures->Ensure(texture);
	}

	uint32_t RenderResourceBridge::ResolveTextureCube(const ResTextureCube& texture)
	{
		return _textures->EnsureCube(texture);
	}

	const TerrainRenderResource* RenderResourceBridge::ResolveTerrain(const ResTerrain& terrain)
	{
		if (!terrain.IsLoaded())
		{
			return nullptr;
		}
		const RenderAssetKey key{ terrain.SourceGuid(), terrain.Generation() };
		if (const TerrainRenderResource* existing{ _renderTerrains.Find(key) })
		{
			return existing;
		}
		// ノード bulk(高さ u16 / マテリアル ID u8)を全ノードぶん読み、view に詰めて 1 回で GPU 化する。
		// (MVP: 全ノード常駐。ストリーミングは M4)
		const TerrainProduct& product{ *terrain.Product() };
		const Span<const TerrainNodeRecord> records{ terrain.Nodes() };
		std::vector<std::vector<uint16_t>> heights(records.size());
		std::vector<std::vector<uint8_t>> materials(records.size());
		std::vector<TerrainNodeDesc> nodes(records.size());
		for (size_t i = 0; i < records.size(); ++i)
		{
			const TerrainNodeRecord& record{ records[i] };
			TerrainNodeDesc& node{ nodes[i] };
			node.lod = record.lod;
			node.gridX = record.gridX;
			node.gridZ = record.gridZ;
			node.minHeight = record.minHeight;
			node.maxHeight = record.maxHeight;
			node.childBase = record.childBase;
			if (terrain.ReadNodeHeights(static_cast<uint32_t>(i), heights[i]))
			{
				node.heights = Span<const uint16_t>{ heights[i].data(), heights[i].size() };
			}
			if (terrain.ReadNodeMaterialIds(static_cast<uint32_t>(i), materials[i]))
			{
				node.materialIds = Span<const uint8_t>{ materials[i].data(), materials[i].size() };
			}
		}
		std::vector<TerrainLayerDesc> layers{};
		for (const TerrainLayerRecord& record : terrain.Layers())
		{
			TerrainLayerDesc layer{};
			layer.tilingMeters = record.tilingMeters;
			layer.heightBlendSharpness = record.heightBlendSharpness;
			layer.coverageSlopeStartDeg = record.coverageSlopeStartDeg;
			layer.coverageSlopeEndDeg = record.coverageSlopeEndDeg;
			layer.coverageHeightStart = record.coverageHeightStart;
			layer.coverageHeightEnd = record.coverageHeightEnd;
			layer.coverageStrength = record.coverageStrength;
			const auto resolve{ [&](const Guid& guid) -> uint32_t {
				if (!AssetId{ guid }.IsValid())
				{
					return rhi::InvalidBindlessIndex;
				}
				const TResourcePtr<ResTexture> texture{ _resources.TryGet<ResTexture>(AssetId{ guid }, LoadPolicy::SelfOnly) };
				return texture ? ResolveTexture(*texture) : rhi::InvalidBindlessIndex;
			} };
			layer.albedoSrv = resolve(record.albedo);
			layer.normalSrv = resolve(record.normal);
			layer.armSrv = resolve(record.arm);
			layers.push_back(layer);
		}
		TerrainRenderView view{};
		view.originX = product.originX;
		view.originY = product.originY;
		view.originZ = product.originZ;
		view.sampleSpacing = product.sampleSpacing;
		view.heightOffset = product.heightOffset;
		view.heightScale = product.heightScale;
		view.sectorsX = product.sectorsX;
		view.sectorsZ = product.sectorsZ;
		view.lodCount = product.lodCount;
		view.rootCount = product.rootCount;
		view.nodes = Span<const TerrainNodeDesc>{ nodes.data(), nodes.size() };
		view.layers = Span<const TerrainLayerDesc>{ layers.data(), layers.size() };
		return _renderTerrains.Resolve(key, view);
	}

	bool RenderResourceBridge::InvalidateTerrain(const Guid& guid)
	{
		return _renderTerrains.Invalidate(guid);
	}

	MeshMaterialBinding RenderResourceBridge::ResolveMaterial(const ResMaterial& material)
	{
		return _materials->Resolve(material.SourceGuid(), material);
	}

	MeshMaterialBinding RenderResourceBridge::FallbackMaterial() const
	{
		return _materials->Fallback();
	}

	bool RenderResourceBridge::InvalidateMesh(const Guid& guid)
	{
		// static/skinned 共通の全世代 retire(所有者=RenderMeshSystem)。skinned 専用口は互換のため残す。
		return _renderMeshes.Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateSkinnedMesh(const Guid& guid)
	{
		return _renderMeshes.Invalidate(guid);
	}

	bool RenderResourceBridge::InvalidateMaterialBinding(const Guid& guid)
	{
		return _materials->Invalidate(guid);
	}

	void RenderResourceBridge::CollectMaterialSamplerChanges(std::vector<Guid>& outInvalidated)
	{
		_materials->CollectSamplerSettingsChanges(outInvalidated);
	}

	void RenderResourceBridge::InvalidateTexture(const Guid& guid)
	{
		_renderTextures.Invalidate(guid);
	}

	void RenderResourceBridge::EndFrame()
	{
		_renderTerrains.DrainRetired();
		// retire 済み旧世代の実破棄。所有者はグローバル(RenderSystem 配下)なので
		// 複数シーンの bridge が呼んでも安全(2 回目以降は空)。
		_renderMeshes.DrainRetired();
		_renderTextures.DrainRetired();
	}
}
