#include <ZnCore/Hal/PlatformInstant.h>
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

		/** 層 slot の Texture2DArray(257² × ノード数。slot 0 = R16_Unorm・他 = R8_Unorm)。 */
		[[nodiscard]] rhi::TextureHandle CreateNodeLayerArray(rhi::Device& device, const uint32_t slot, const uint32_t nodeCount)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kTerrainRenderSamplesPerNode;
			desc.height = kTerrainRenderSamplesPerNode;
			desc.depthOrArraySize = static_cast<uint16_t>(nodeCount);
			desc.format = slot == 0 ? rhi::TextureFormat::R16_Unorm : rhi::TextureFormat::R8_Unorm;
			desc.numMipLevels = 1;
			desc.dimension = rhi::TextureDimension::Texture2D;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination | kTerrainNodeTextureUsage;
			desc.debugName = slot == 0 ? u8"TerrainHeightArray" : slot == 3 ? u8"TerrainMaterialIdArray" : u8"TerrainWorldDataArray";
			return device.CreateTexture(desc);
		}

		/** ノード 1 スライスだけを見る Texture2DArray ビュー(シェーダは slice 0 を Load)。 */
		[[nodiscard]] rhi::TextureViewDesc NodeSliceView(const uint32_t slice)
		{
			rhi::TextureViewDesc view{};
			view.dimension = rhi::TextureViewDimension::Texture2DArray;
			view.baseMip = 0;
			view.mipCount = 1;
			view.firstSlice = static_cast<uint16_t>(slice);
			view.sliceCount = 1;
			return view;
		}

		/** ノードの層 slot に配列の別名と 1 スライス SRV を置く。 */
		void BindNodeLayer(TerrainNodeRenderResource& node, const uint32_t slot, const rhi::TextureHandle array, const uint32_t srv)
		{
			switch (slot)
			{
			case 0: node.height = array; node.heightSrv = srv; break;
			case 1: node.slope = array; node.slopeSrv = srv; break;
			case 2: node.curvature = array; node.curvatureSrv = srv; break;
			case 3: node.materialId = array; node.materialIdSrv = srv; break;
			default:
				node.worldDataExtra[slot - kTerrainRenderWorldDataExtraFirstSlot] = array;
				node.worldDataExtraSrv[slot - kTerrainRenderWorldDataExtraFirstSlot] = srv;
				break;
			}
		}
	}

	std::vector<RenderMeshData> TerrainRenderResource::BuildTopology(const float sampleSpacing, const float heightOffset,
		const float heightScale, const uint32_t lodCount)
	{
		std::vector<RenderMeshData> topology{};
		topology.reserve(lodCount);
		for (uint32_t lod = 0; lod < lodCount; ++lod)
		{
			topology.push_back(BuildGridTopology(sampleSpacing * static_cast<float>(1u << lod), heightOffset, heightOffset + heightScale, 0.0f));
		}
		return topology;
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
		resource->_layerRows = layerTable;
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
		const PlatformInstant topologyStart{ PlatformInstant::Now() }; // 生成の内訳計測(ResourceGenerationSwap.md §0)
		resource->_topology.reserve(view.lodCount);
		if (view.sharedTopology.size() == view.lodCount)
		{
			resource->_sharedTopology = view.sharedTopology; // 所有者(RenderTerrainSystem)の共有実体を参照するだけ
		}
		else if (view.topology.size() == view.lodCount)
		{
			for (uint32_t lod = 0; lod < view.lodCount; ++lod) // 事前構築(ワーカー)済み = GPU 化だけ
			{
				resource->_topology.push_back(StaticMeshRenderResource::Create(device, uploads, view.topology[lod], u8"TerrainTopology"));
			}
		}
		else
		{
			const std::vector<RenderMeshData> topology{ BuildTopology(view.sampleSpacing, view.heightOffset, view.heightScale, view.lodCount) };
			for (uint32_t lod = 0; lod < view.lodCount; ++lod)
			{
				resource->_topology.push_back(StaticMeshRenderResource::Create(device, uploads, topology[lod], u8"TerrainTopology"));
			}
		}

		const double topologyMs{ topologyStart.ElapsedAsSeconds() * 1000.0 };
		const PlatformInstant nodesStart{ PlatformInstant::Now() };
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
		// ---- 層ごとの Texture2DArray(スライス = ノード)。データのある層だけ作る。 ----
		const auto nodeLayer{ [](const TerrainNodeDesc& desc, uint32_t slot) -> Span<const std::byte> {
			const Span<const uint8_t>* u8{ nullptr };
			switch (slot)
			{
			case 0: return desc.heights.size() >= kSamples
				? Span<const std::byte>{ reinterpret_cast<const std::byte*>(desc.heights.data()), kSamples * 2 } : Span<const std::byte>{};
			case 1: u8 = &desc.slope; break;
			case 2: u8 = &desc.curvature; break;
			case 3: u8 = &desc.materialIds; break;
			default: u8 = &desc.worldDataExtra[slot - kTerrainRenderWorldDataExtraFirstSlot]; break;
			}
			return u8->size() >= kSamples ? Span<const std::byte>{ reinterpret_cast<const std::byte*>(u8->data()), kSamples } : Span<const std::byte>{};
		} };
		const uint32_t nodeCount{ static_cast<uint32_t>(view.nodes.size()) };
		for (uint32_t slot = 0; slot < kTerrainRenderWorldDataSlotCount; ++slot)
		{
			bool any{ false };
			for (size_t i = 0; i < view.nodes.size() && !any; ++i)
			{
				any = !nodeLayer(view.nodes[i], slot).empty();
			}
			if (any)
			{
				resource->_layerArrays[slot] = CreateNodeLayerArray(device, slot, nodeCount);
			}
		}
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
			node.slice = static_cast<uint32_t>(i);
			for (uint32_t slot = 0; slot < kTerrainRenderWorldDataSlotCount; ++slot)
			{
				const Span<const std::byte> bytes{ nodeLayer(desc, slot) };
				const rhi::TextureHandle array{ resource->_layerArrays[slot] };
				if (bytes.empty() || !array.IsValid())
				{
					continue;
				}
				uploads.UploadTexture(array, 0, node.slice, bytes);
				const uint32_t srv{ device.GetSrvIndex(array, NodeSliceView(node.slice)) };
				BindNodeLayer(node, slot, array, srv);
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
		const double nodesMs{ nodesStart.ElapsedAsSeconds() * 1000.0 };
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
		ZEN_LOG(LogTerrainRender, Info, u8"Terrain GPU 実体を生成: nodes={Nodes} sectors={SX}x{SZ} lods={Lods} layers={Layers} トポロジ={TopologyMs}ms ノードテクスチャ={NodesMs}ms",
			static_cast<uint32_t>(resource->_nodes.size()), view.sectorsX, view.sectorsZ, view.lodCount, resource->_layerCount, topologyMs, nodesMs);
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
		if (!_layerArrays[slot].IsValid())
		{
			// 層が無かった(cooked に chunk が無い)= 配列を作る(他のノードのスライスは未書き込み = 行 SRV は無効のまま)。
			_layerArrays[slot] = CreateNodeLayerArray(device, slot, static_cast<uint32_t>(_nodes.size()));
		}
		uploads.UploadTexture(_layerArrays[slot], 0, node.slice, bytes);
		if (!node.worldDataExtra[k].IsValid())
		{
			// このノードにその層が無かった = 1 スライス SRV を作って行テーブルへ登録する。
			BindNodeLayer(node, slot, _layerArrays[slot], device.GetSrvIndex(_layerArrays[slot], NodeSliceView(node.slice)));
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
		}
		return true;
	}

	void TerrainRenderResource::Destroy(rhi::Device& device)
	{
		_nodes.clear(); // ノードのハンドルは配列の別名(非所有)
		for (rhi::TextureHandle& array : _layerArrays)
		{
			if (array.IsValid()) device.DestroyTexture(array); // 遅延破棄 = 全スライスのビューも回収される
			array = {};
		}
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

	bool TerrainRenderResource::SetLayerTextures(GpuUploadManager& uploads, const uint32_t layer, const uint32_t albedoSrv,
		const uint32_t normalSrv, const uint32_t armSrv)
	{
		if (layer >= _layerRows.size() || !_layerTable.IsValid())
		{
			return false;
		}
		TerrainLayerGpu& row{ _layerRows[layer] };
		if (row.albedoSrv == albedoSrv && row.normalSrv == normalSrv && row.armSrv == armSrv)
		{
			return false;
		}
		row.albedoSrv = albedoSrv;
		row.normalSrv = normalSrv;
		row.armSrv = armSrv;
		uploads.UploadBuffer(_layerTable, static_cast<uint64_t>(layer) * sizeof(TerrainLayerGpu),
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(&row), sizeof(TerrainLayerGpu) });
		return true;
	}

	void TerrainRenderResource::GetLayerTextures(const uint32_t layer, uint32_t& outAlbedoSrv, uint32_t& outNormalSrv,
		uint32_t& outArmSrv) const noexcept
	{
		if (layer >= _layerRows.size())
		{
			outAlbedoSrv = outNormalSrv = outArmSrv = 0xFFFFFFFFu;
			return;
		}
		outAlbedoSrv = _layerRows[layer].albedoSrv;
		outNormalSrv = _layerRows[layer].normalSrv;
		outArmSrv = _layerRows[layer].armSrv;
	}
}
