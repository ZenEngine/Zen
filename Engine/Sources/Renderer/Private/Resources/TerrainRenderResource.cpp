#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/TerrainSurfaceComposeRef.h> // kTerrainSurface* 定数
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include "GridTopology.h"
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <atomic>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrainRender, Info, All);
		// ノードテクスチャは編集セッション(TerrainEditSession)が CS で上書き・読み戻すので UAV/CopySource も持つ。
		constexpr rhi::TextureUsage kTerrainNodeTextureUsage{ rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource };

	}

	std::unique_ptr<TerrainRenderResource> TerrainRenderResource::Create(
		rhi::Device& device, GpuUploadManager& uploads, MaterialSystem& materials, const TerrainRenderView& view)
	{
		if (view.nodes.empty() || view.lodCount == 0 || view.lodCount > 16 || view.sectorsX == 0 || view.sectorsZ == 0)
		{
			return nullptr;
		}
		auto resource{ std::make_unique<TerrainRenderResource>() };
		static std::atomic<uint64_t> s_nextSerial{ 1 };
		resource->_serial = s_nextSerial.fetch_add(1, std::memory_order_relaxed);
		resource->_rootCount = view.rootCount;
		resource->_lodCount = view.lodCount;
		resource->_sectorsX = view.sectorsX;
		resource->_sectorsZ = view.sectorsZ;
		resource->_sampleSpacing = view.sampleSpacing;
		resource->_heightOffset = view.heightOffset;
		resource->_heightScale = view.heightScale;
		resource->_origin = Vector3f{ view.originX, view.originY, view.originZ };

		// ---- 層テーブル(raw SRV) ----
		std::vector<TerrainLayerGpu> layerTable{};
		for (const TerrainLayerDesc& layer : view.layers)
		{
			if (layerTable.size() >= kTerrainRenderMaxLayers) break;
			TerrainLayerGpu gpu{};
			gpu.albedoSrv = layer.albedoSrv;
			gpu.normalSrv = layer.normalSrv;
			gpu.armSrv = layer.armSrv;
			gpu.tilingMeters = layer.tilingMeters > 0.0f ? layer.tilingMeters : 4.0f;
			gpu.heightBlendSharpness = layer.heightBlendSharpness;
			gpu.coverageSlopeStartDeg = layer.coverageSlopeStartDeg;
			gpu.coverageSlopeEndDeg = layer.coverageSlopeEndDeg;
			gpu.coverageHeightStart = layer.coverageHeightStart;
			gpu.coverageHeightEnd = layer.coverageHeightEnd;
			gpu.coverageStrength = layer.coverageStrength;
			gpu.flags = layer.coverageStrength > 0.0f ? 1u : 0u;
			layerTable.push_back(gpu);
		}
		if (layerTable.empty())
		{
			TerrainLayerGpu fallback{};
			fallback.albedoSrv = 0xFFFFFFFFu; // 値初期化の 0 は「有効な SRV 0」と解釈される(黒い地形の原因)
			fallback.normalSrv = 0xFFFFFFFFu;
			fallback.armSrv = 0xFFFFFFFFu;
			fallback.tilingMeters = 4.0f;
			fallback.heightBlendSharpness = 0.2f;
			fallback.coverageSlopeEndDeg = 90.0f;
			layerTable.push_back(fallback); // 層 0 = テクスチャ無し(シェーダが定数色)
		}
		resource->_layerCount = static_cast<uint32_t>(layerTable.size());
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = layerTable.size() * sizeof(TerrainLayerGpu);
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"TerrainLayerTable";
			resource->_layerTable = device.CreateBuffer(desc);
			uploads.UploadBuffer(resource->_layerTable, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(layerTable.data()), desc.sizeInBytes });
			resource->_layerTableSrv = device.GetSrvIndex(resource->_layerTable);
		}
		// ---- 地表テーブル(ノード数 × 16B。全行 flags=0 で初期化 = 未合成)。 ----
		if (!view.nodes.empty())
		{
			const std::vector<TerrainSurfaceRowGpu> rows(view.nodes.size());
			rhi::BufferDesc desc{};
			desc.sizeInBytes = rows.size() * sizeof(TerrainSurfaceRowGpu);
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"TerrainSurfaceTable";
			resource->_surfaceTable = device.CreateBuffer(desc);
			uploads.UploadBuffer(resource->_surfaceTable, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(rows.data()), desc.sizeInBytes });
			resource->_surfaceTableSrv = device.GetSrvIndex(resource->_surfaceTable);
		}

		// ---- 共有トポロジ(LOD 段ごと)----
		const float minH{ view.heightOffset };
		const float maxH{ view.heightOffset + view.heightScale };
		resource->_topology.reserve(view.lodCount);
		for (uint32_t lod = 0; lod < view.lodCount; ++lod)
		{
			const RenderMeshData data{ BuildGridTopology(view.sampleSpacing * static_cast<float>(1u << lod), minH, maxH, 0.0f) };
			resource->_topology.push_back(StaticMeshRenderResource::Create(device, uploads, data, u8"TerrainTopology"));
		}

		// ---- ノード(テクスチャ + パラメータブロック)----
		for (uint32_t lod = 0; lod < view.lodCount; ++lod)
		{
			resource->_nodeIndexByLod[lod].assign(
				static_cast<size_t>(resource->GridWidth(lod)) * resource->GridHeight(lod), kTerrainRenderInvalidNode);
		}
		const float sectorSize{ view.sampleSpacing * kTerrainRenderQuadsPerNode };
		constexpr size_t kSamples{ static_cast<size_t>(kTerrainRenderSamplesPerNode) * kTerrainRenderSamplesPerNode };
		resource->_nodes.reserve(view.nodes.size());
		std::vector<TerrainWorldDataRowGpu> worldDataRows(view.nodes.size());
		for (size_t i = 0; i < view.nodes.size(); ++i)
		{
			const TerrainNodeDesc& desc{ view.nodes[i] };
			TerrainNodeRenderResource node{};
			node.lod = desc.lod;
			node.gridX = desc.gridX;
			node.gridZ = desc.gridZ;
			node.minHeight = desc.minHeight;
			node.maxHeight = desc.maxHeight;
			node.childBase = desc.childBase;
			if (desc.heights.size() >= kSamples)
			{
				const TextureRenderResource tex{ TextureRenderResource::Create(device, uploads,
					kTerrainRenderSamplesPerNode, kTerrainRenderSamplesPerNode, rhi::TextureFormat::R16_Unorm,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(desc.heights.data()), kSamples * 2 },
					false, u8"TerrainHeight", 1, kTerrainNodeTextureUsage) };
				node.height = tex.Texture();
				node.heightSrv = tex.SrvIndex();
			}
			if (desc.materialIds.size() >= kSamples)
			{
				const TextureRenderResource tex{ TextureRenderResource::Create(device, uploads,
					kTerrainRenderSamplesPerNode, kTerrainRenderSamplesPerNode, rhi::TextureFormat::R8_Unorm,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(desc.materialIds.data()), kSamples },
					false, u8"TerrainMaterialId", 1, kTerrainNodeTextureUsage) };
				node.materialId = tex.Texture();
				node.materialIdSrv = tex.SrvIndex();
			}
			// WorldData 派生層(ProceduralLandscape.md §4。整数 R8 をそのまま常駐 = 配置/地表合成が同じ値を読む)。
			if (desc.slope.size() >= kSamples)
			{
				const TextureRenderResource tex{ TextureRenderResource::Create(device, uploads,
					kTerrainRenderSamplesPerNode, kTerrainRenderSamplesPerNode, rhi::TextureFormat::R8_Unorm,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(desc.slope.data()), kSamples },
					false, u8"TerrainWorldDataSlope", 1, kTerrainNodeTextureUsage) };
				node.slope = tex.Texture();
				node.slopeSrv = tex.SrvIndex();
			}
			if (desc.curvature.size() >= kSamples)
			{
				const TextureRenderResource tex{ TextureRenderResource::Create(device, uploads,
					kTerrainRenderSamplesPerNode, kTerrainRenderSamplesPerNode, rhi::TextureFormat::R8_Unorm,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(desc.curvature.data()), kSamples },
					false, u8"TerrainWorldDataCurvature", 1, kTerrainNodeTextureUsage) };
				node.curvature = tex.Texture();
				node.curvatureSrv = tex.SrvIndex();
			}
			// 追加層(Flow/Occlusion/距離場/占有/ペイント/バイオーム)= 同じ R8 常駐。無い層は SRV 無効のまま。
			for (uint32_t k = 0; k < kTerrainRenderWorldDataExtraCount; ++k)
			{
				if (desc.worldDataExtra[k].size() < kSamples) continue;
				const TextureRenderResource tex{ TextureRenderResource::Create(device, uploads,
					kTerrainRenderSamplesPerNode, kTerrainRenderSamplesPerNode, rhi::TextureFormat::R8_Unorm,
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(desc.worldDataExtra[k].data()), kSamples },
					false, u8"TerrainWorldDataLayer", 1, kTerrainNodeTextureUsage) };
				node.worldDataExtra[k] = tex.Texture();
				node.worldDataExtraSrv[k] = tex.SrvIndex();
			}
			TerrainWorldDataRowGpu& row{ worldDataRows[i] };
			row.srv[0] = node.heightSrv;
			row.srv[1] = node.slopeSrv;
			row.srv[2] = node.curvatureSrv;
			row.srv[3] = node.materialIdSrv;
			for (uint32_t k = 0; k < kTerrainRenderWorldDataExtraCount; ++k)
			{
				row.srv[kTerrainRenderWorldDataExtraFirstSlot + k] = node.worldDataExtraSrv[k];
			}
			const float nodeSize{ sectorSize * static_cast<float>(1u << desc.lod) };
			TerrainNodeParamsGpu params{};
			params.materialIdSrv = node.materialIdSrv;
			params.layerTableSrv = resource->_layerTableSrv;
			params.layerCount = resource->_layerCount;
			params.flags = 0;
			params.originX = view.originX + static_cast<float>(desc.gridX) * nodeSize;
			params.originZ = view.originZ + static_cast<float>(desc.gridZ) * nodeSize;
			params.sizeMeters = nodeSize;
			params.surfaceTableSrv = resource->_surfaceTableSrv;
			params.surfaceIndex = static_cast<uint32_t>(i);
			// ガター補正: uv0 ∈ [0,1](256 quad)→ テクセル座標 [gutter, gutter+texels] / size。
			params.surfaceUvScale = static_cast<float>(kTerrainSurfaceTexels) / static_cast<float>(kTerrainSurfaceSize);
			params.surfaceUvOffset = static_cast<float>(kTerrainSurfaceGutter) / static_cast<float>(kTerrainSurfaceSize);
			node.paramOffset = materials.RegisterBlock(Span<const std::byte>{
				reinterpret_cast<const std::byte*>(&params), sizeof(params) });
			if (desc.lod < 16 && desc.gridX >= 0 && desc.gridZ >= 0
				&& static_cast<uint32_t>(desc.gridX) < resource->GridWidth(desc.lod)
				&& static_cast<uint32_t>(desc.gridZ) < resource->GridHeight(desc.lod))
			{
				resource->_nodeIndexByLod[desc.lod][static_cast<size_t>(desc.gridZ) * resource->GridWidth(desc.lod)
					+ static_cast<size_t>(desc.gridX)] = static_cast<uint32_t>(i);
			}
			resource->_nodes.push_back(node);
		}
		// ---- WorldData テーブル(ノード数 × 64B raw SRV)+ 参照定数 ----
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = worldDataRows.size() * sizeof(TerrainWorldDataRowGpu);
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"TerrainWorldDataTable";
			resource->_worldDataTable = device.CreateBuffer(desc);
			uploads.UploadBuffer(resource->_worldDataTable, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(worldDataRows.data()), desc.sizeInBytes });
			TerrainWorldDataGpu& wd{ resource->_worldData };
			wd.tableSrv = device.GetSrvIndex(resource->_worldDataTable);
			wd.sectorsX = view.sectorsX;
			wd.sectorsZ = view.sectorsZ;
			wd.lodCount = view.lodCount;
			wd.originX = view.originX;
			wd.originZ = view.originZ;
			wd.sectorSizeMeters = sectorSize;
			wd.sampleSpacing = view.sampleSpacing;
			wd.heightOffset = view.originY + view.heightOffset;
			wd.heightScale = view.heightScale;
			wd.nodeCount = static_cast<uint32_t>(worldDataRows.size());
		}
		ZEN_LOG(LogTerrainRender, Info, u8"Terrain GPU 実体を生成: nodes={Nodes} sectors={SX}x{SZ} lods={Lods} layers={Layers}",
			static_cast<uint32_t>(resource->_nodes.size()), view.sectorsX, view.sectorsZ, view.lodCount, resource->_layerCount);
		return resource;
	}

	bool TerrainRenderResource::UploadWorldDataLayer(rhi::Device& device, GpuUploadManager& uploads,
		const uint32_t nodeIndex, const uint32_t slot, const Span<const uint8_t> data)
	{
		constexpr size_t kSamples{ static_cast<size_t>(kTerrainRenderSamplesPerNode) * kTerrainRenderSamplesPerNode };
		if (nodeIndex >= _nodes.size() || slot < kTerrainRenderWorldDataExtraFirstSlot || slot >= kTerrainRenderWorldDataSlotCount
			|| data.size() < kSamples || !_worldDataTable.IsValid())
		{
			return false;
		}
		const uint32_t k{ slot - kTerrainRenderWorldDataExtraFirstSlot };
		TerrainNodeRenderResource& node{ _nodes[nodeIndex] };
		const Span<const std::byte> bytes{ reinterpret_cast<const std::byte*>(data.data()), kSamples };
		if (!node.worldDataExtra[k].IsValid())
		{
			// 層が無かった(cooked に chunk が無い)= 作って行テーブルへ登録する。
			const TextureRenderResource tex{ TextureRenderResource::Create(device, uploads,
				kTerrainRenderSamplesPerNode, kTerrainRenderSamplesPerNode, rhi::TextureFormat::R8_Unorm,
				bytes, false, u8"TerrainWorldDataLayer", 1, kTerrainNodeTextureUsage) };
			node.worldDataExtra[k] = tex.Texture();
			node.worldDataExtraSrv[k] = tex.SrvIndex();
			TerrainWorldDataRowGpu row{};
			row.srv[0] = node.heightSrv;
			row.srv[1] = node.slopeSrv;
			row.srv[2] = node.curvatureSrv;
			row.srv[3] = node.materialIdSrv;
			for (uint32_t e = 0; e < kTerrainRenderWorldDataExtraCount; ++e)
			{
				row.srv[kTerrainRenderWorldDataExtraFirstSlot + e] = node.worldDataExtraSrv[e];
			}
			uploads.UploadBuffer(_worldDataTable, static_cast<uint64_t>(nodeIndex) * sizeof(TerrainWorldDataRowGpu),
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&row), sizeof(row) });
			return true;
		}
		uploads.UploadTexture(node.worldDataExtra[k], 0, 0, bytes);
		return true;
	}

	void TerrainRenderResource::Destroy(rhi::Device& device)
	{
		for (TerrainNodeRenderResource& node : _nodes)
		{
			if (node.height.IsValid()) device.DestroyTexture(node.height);
			if (node.materialId.IsValid()) device.DestroyTexture(node.materialId);
			if (node.slope.IsValid()) device.DestroyTexture(node.slope);
			if (node.curvature.IsValid()) device.DestroyTexture(node.curvature);
			for (rhi::TextureHandle& extra : node.worldDataExtra)
			{
				if (extra.IsValid()) device.DestroyTexture(extra);
			}
			node = {};
		}
		_nodes.clear();
		for (StaticMeshRenderResource& topology : _topology)
		{
			topology.Destroy(device);
		}
		_topology.clear();
		if (_worldDataTable.IsValid())
		{
			device.DestroyBuffer(_worldDataTable);
			_worldDataTable = {};
			_worldData = {};
		}
		if (_surfaceTable.IsValid())
		{
			device.DestroyBuffer(_surfaceTable);
			_surfaceTable = {};
			_surfaceTableSrv = 0xFFFFFFFFu;
		}
		if (_layerTable.IsValid())
		{
			device.DestroyBuffer(_layerTable);
			_layerTable = {};
		}
	}

	uint32_t TerrainRenderResource::NodeAt(const uint32_t lod, const int32_t gx, const int32_t gz) const noexcept
	{
		if (lod >= _lodCount || gx < 0 || gz < 0
			|| static_cast<uint32_t>(gx) >= GridWidth(lod) || static_cast<uint32_t>(gz) >= GridHeight(lod))
		{
			return kTerrainRenderInvalidNode;
		}
		return _nodeIndexByLod[lod][static_cast<size_t>(gz) * GridWidth(lod) + static_cast<size_t>(gx)];
	}

	uint32_t TerrainRenderResource::ChildIndex(const uint32_t nodeIndex, const uint32_t dx, const uint32_t dz) const noexcept
	{
		if (nodeIndex >= _nodes.size() || _nodes[nodeIndex].lod == 0)
		{
			return kTerrainRenderInvalidNode;
		}
		const TerrainNodeRenderResource& node{ _nodes[nodeIndex] };
		return NodeAt(node.lod - 1, node.gridX * 2 + static_cast<int32_t>(dx), node.gridZ * 2 + static_cast<int32_t>(dz));
	}
}
