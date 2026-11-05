#include <ZnRenderer/TerrainFeature.h>
#include <ZnRenderer/TerrainMorph.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnMeshCook/MeshVertexPack.h> // ComputeMeshVertexQuantization / WriteMeshVertexHeader
#include "TerrainSurfacePool.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdint>
#include <cstddef>
#include <memory>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderer/TerrainCut.h>
#include <ZnRenderer/TerrainGenerationRef.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/TerrainSurfaceComposeRef.h>
#include <utility>
#include <vector>

#include <Passes/TerrainVertexGen.CsTerrainVertexGen.g.h>
#include <Passes/TerrainSurfaceCompose.CsTerrainSurfaceCompose.g.h>

namespace zen
{
	namespace terraingen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrain, Info, All);

		static CVarInt GCVarTerrainDisplacement(u8"r.Terrain.Displacement", 1,
			u8"地形の表面変位バッファ(TerrainFeature::SetSurfaceDisplacement)を頂点生成に足す: 0=Off 1=On");

		constexpr uint64_t kTerrainFeatureNodeVertexBufferBytes{
			kPackedMeshVertexHeaderBytes + static_cast<uint64_t>(kTerrainRenderVerticesPerNode) * kPackedMeshVertexStride };

	}

	TerrainFeature::TerrainFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders,
		PsoCache& psoCache, MaterialShaderCache& materialShaders, MeshFeature& meshFeature)
		: _device{ device }
		, _uploads{ uploads }
		, _materialShaders{ materialShaders }
		, _meshFeature{ meshFeature }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.TerrainVertexGen", "CsTerrainVertexGen");
		desc.debugName = u8"TerrainVertexGenPipeline";
		_vertexGenPipeline = psoCache.GetOrCreate(desc);

		rhi::ComputePipelineDesc composeDesc{};
		composeDesc.computeShader = shaders.GetBytecode("Passes.TerrainSurfaceCompose", "CsTerrainSurfaceCompose");
		composeDesc.debugName = u8"TerrainSurfaceComposePipeline";
		_surfaceComposePipeline = psoCache.GetOrCreate(composeDesc);
		_surfacePool = std::make_unique<TerrainSurfacePool>(device);

		// 地形 resolve PS(エンジン組み込み)。MaterialShaderCache のキー空間に固定ハッシュで登録する
		// (同一 PSO はバケットへ dedupe される=1 バケット消費)。
		_resolvePipeline = _materialShaders.GetOrCreate("zen-terrain-resolve",
			shaders.GetBytecode("Passes.TerrainResolve", "CsTerrainResolve"), MaterialVertexPath::VisBufferResolve);
		// レガシー G-Buffer 経路の PSO(MeshletPathSupported が pipeline の有効性を要求する)。VisBuffer 無効時は
		// 共有トポロジのダミー頂点(全部 0)が退化三角形として描かれる=何も出ない。
		_legacyPipeline = _materialShaders.DefaultPipeline(MaterialVertexPath::Standard);
	}

	TerrainFeature::~TerrainFeature()
	{
		for (TerrainInstance& instance : _instances)
		{
			for (TerrainActiveNode& node : instance.active)
			{
				ReleaseNode(instance.terrain, node);
			}
		}
		for (const rhi::BufferHandle& buffer : _vertexBufferPool)
		{
			if (buffer.IsValid())
			{
				_device.DestroyBuffer(buffer);
			}
		}
		_vertexBufferPool.clear();
		_surfacePool.reset();
	}

	void TerrainFeature::MarkAllSurfacesDirty()
	{
		for (TerrainInstance& instance : _instances)
		{
			for (TerrainActiveNode& node : instance.active)
			{
				node.surfaceDirty = true;
			}
		}
	}

	void TerrainFeature::MarkSurfacesDirty(const TerrainRenderResource& terrain)
	{
		for (TerrainInstance& instance : _instances)
		{
			if (instance.terrain != &terrain)
			{
				continue;
			}
			for (TerrainActiveNode& node : instance.active)
			{
				node.surfaceDirty = true;
			}
		}
	}

	TerrainHandle TerrainFeature::Acquire(const TerrainRenderResource& terrain, const Matrix44f& transform,
		const uint32_t pickingId, const float lodDistanceScale)
	{
		TerrainInstance instance{};
		instance.terrain = &terrain;
		instance.transform = transform;
		instance.pickingId = pickingId;
		instance.lodDistanceScale = lodDistanceScale > 0.0f ? lodDistanceScale : 1.0f;
		instance.cutNodes.reserve(terrain.Nodes().size());
		for (const TerrainNodeRenderResource& node : terrain.Nodes())
		{
			TerrainCutNode cutNode{};
			cutNode.lod = node.lod;
			cutNode.gridX = node.gridX;
			cutNode.gridZ = node.gridZ;
			cutNode.minHeight = node.minHeight;
			cutNode.maxHeight = node.maxHeight;
			cutNode.resident = node.heightSrv != 0xFFFFFFFFu;
			instance.cutNodes.push_back(cutNode);
		}
		BuildTerrainCutGrid(MakeCutParams(instance), instance.cutGrid);
		return _instances.emplace(std::move(instance));
	}

	TerrainHandle TerrainFeature::Acquire(TerrainGenerationRef hold, const Matrix44f& transform,
		const uint32_t pickingId, const float lodDistanceScale)
	{
		if (!hold)
		{
			return TerrainHandle{};
		}
		const TerrainHandle handle{ Acquire(*hold.Get(), transform, pickingId, lodDistanceScale) };
		if (TerrainInstance* instance{ _instances.get(handle) })
		{
			instance->hold = std::move(hold);
		}
		return handle;
	}

	void TerrainFeature::SetTransform(const TerrainHandle handle, const Matrix44f& transform)
	{
		if (TerrainInstance* instance{ _instances.get(handle) })
		{
			if (std::memcmp(&instance->transform, &transform, sizeof(Matrix44f)) != 0)
			{
				instance->transform = transform;
				for (TerrainActiveNode& node : instance->active)
				{
					_meshFeature.SetTransform(node.mesh, NodeTransform(*instance, node.nodeIndex));
				}
			}
		}
	}

	void TerrainFeature::SetLodDistanceScale(const TerrainHandle handle, const float scale)
	{
		if (TerrainInstance* instance{ _instances.get(handle) })
		{
			const float next{ scale > 0.0f ? scale : 1.0f };
			if (next != instance->lodDistanceScale)
			{
				instance->lodDistanceScale = next;
				for (TerrainActiveNode& node : instance->active)
				{
					node.dirty = true; // モーフ距離が変わる
				}
			}
		}
	}

	void TerrainFeature::SetSelected(const TerrainHandle handle, const bool selected)
	{
		if (TerrainInstance* instance{ _instances.get(handle) })
		{
			instance->selected = selected;
			for (TerrainActiveNode& node : instance->active)
			{
				_meshFeature.SetSelected(node.mesh, selected);
			}
		}
	}

	void TerrainFeature::Release(const TerrainHandle handle)
	{
		if (TerrainInstance* instance{ _instances.get(handle) })
		{
			for (TerrainActiveNode& node : instance->active)
			{
				ReleaseNode(instance->terrain, node);
			}
			instance->active.clear();
			_instances.erase(handle);
		}
	}

	void TerrainFeature::ReleaseAllFor(const TerrainRenderResource& terrain)
	{
		for (TerrainInstance& instance : _instances)
		{
			if (instance.terrain != &terrain)
			{
				continue;
			}
			for (TerrainActiveNode& node : instance.active)
			{
				ReleaseNode(instance.terrain, node);
			}
			instance.active.clear();
			instance.cut.clear();
			instance.cutNodes.clear();
			instance.cutGrid = TerrainCutGrid{};
			instance.terrain = nullptr;
			instance.hold.Reset();
		}
	}

	void TerrainFeature::WriteSurfaceRow(const TerrainRenderResource& terrain, const uint32_t nodeIndex,
		const TerrainActiveNode& node)
	{
		if (!terrain.SurfaceTable().IsValid() || nodeIndex >= terrain.Nodes().size() || !node.surfaceAlbedo.IsValid())
		{
			return;
		}
		TerrainSurfaceRowGpu row{};
		row.albedoSrv = node.surfaceAlbedoSrv;
		row.normalSrv = node.surfaceNormalSrv;
		row.paramsSrv = node.surfaceParamsSrv;
		row.flags = 1;
		_uploads.UploadBuffer(terrain.SurfaceTable(), static_cast<uint64_t>(nodeIndex) * kTerrainSurfaceRowStride,
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(&row), sizeof(row) });
	}

	void TerrainFeature::ReleaseNode(const TerrainRenderResource* terrain, TerrainActiveNode& node)
	{
		// 地表テーブルの行は**戻さない**: cut 外のノードの行は誰も読まず、cut に戻れば再度書く。戻す書き込みは
		// 遅延アップロードなので、resource が Flush 前に破棄される順序(instance Release → resource Destroy →
		// 次フレーム Flush)で破棄済みバッファへのコピーになる。同一 resource を複数インスタンスが共有する場合、
		// 行は最後に書いたインスタンスのもの(既知の制限: 合成は位置だけの関数なので段階 B で (resource, node) 共有にする)。
		(void)terrain;
		_meshFeature.ReleaseMesh(node.mesh);
		if (node.vertexBuffer.IsValid())
		{
			_vertexBufferPool.push_back(node.vertexBuffer); // 遅延破棄はしない(プールへ戻す)
		}
		if (node.surfaceAlbedo.IsValid())
		{
			TerrainSurfaceSet set{};
			set.albedo = node.surfaceAlbedo;
			set.normal = node.surfaceNormal;
			set.params = node.surfaceParams;
			set.albedoSrv = node.surfaceAlbedoSrv;
			set.normalSrv = node.surfaceNormalSrv;
			set.paramsSrv = node.surfaceParamsSrv;
			set.initialized = node.surfaceInitialized;
			_surfacePool->Release(set);
		}
		if (_activeNodeCount > 0)
		{
			--_activeNodeCount;
		}
		node = TerrainActiveNode{};
	}

	rhi::BufferHandle TerrainFeature::AcquireVertexBuffer()
	{
		if (!_vertexBufferPool.empty())
		{
			const rhi::BufferHandle buffer{ _vertexBufferPool.back() };
			_vertexBufferPool.pop_back();
			return buffer;
		}
		rhi::BufferDesc desc{};
		desc.sizeInBytes = kTerrainFeatureNodeVertexBufferBytes;
		desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopyDst;
		desc.memory = rhi::MemoryAccess::GpuOnly;
		desc.debugName = u8"TerrainNodeVertices";
		++_vertexBuffersCreated;
		return _device.CreateBuffer(desc);
	}

	Matrix44f TerrainFeature::NodeTransform(const TerrainInstance& instance, const uint32_t nodeIndex) const
	{
		const TerrainRenderResource& terrain{ *instance.terrain };
		const TerrainNodeRenderResource& node{ terrain.Nodes()[nodeIndex] };
		const float size{ terrain.SectorSizeMeters() * static_cast<float>(1u << node.lod) };
		const Vector3f offset{
			terrain.Origin().GetX() + static_cast<float>(node.gridX) * size,
			terrain.Origin().GetY(),
			terrain.Origin().GetZ() + static_cast<float>(node.gridZ) * size };
		return instance.transform * Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, offset);
	}

	TerrainCutParams TerrainFeature::MakeCutParams(const TerrainInstance& instance) const
	{
		const TerrainRenderResource& terrain{ *instance.terrain };
		TerrainCutParams params{};
		params.origin = terrain.Origin();
		params.sectorSizeMeters = terrain.SectorSizeMeters();
		params.sectorsX = terrain.SectorsX();
		params.sectorsZ = terrain.SectorsZ();
		params.lodCount = terrain.LodCount();
		params.rootCount = terrain.RootCount();
		params.lodDistanceScale = instance.lodDistanceScale;
		params.mergeHysteresis = kMergeHysteresis;
		params.maxNodes = kMaxActiveNodes;
		params.nodes = Span<const TerrainCutNode>{ instance.cutNodes.data(), instance.cutNodes.size() };
		return params;
	}

	void TerrainFeature::ApplyCut(TerrainInstance& instance, const std::vector<uint32_t>& cut)
	{
		const TerrainRenderResource& terrain{ *instance.terrain };
		std::vector<TerrainActiveNode> next{};
		next.reserve(cut.size());
		// 既存ノードは引き継ぐ(nodeIndex 昇順のマージ)。
		size_t oldIt{ 0 };
		for (const uint32_t index : cut)
		{
			while (oldIt < instance.active.size() && instance.active[oldIt].nodeIndex < index)
			{
				ReleaseNode(instance.terrain, instance.active[oldIt]);
				++oldIt;
			}
			if (oldIt < instance.active.size() && instance.active[oldIt].nodeIndex == index)
			{
				next.push_back(instance.active[oldIt]);
				instance.active[oldIt] = TerrainActiveNode{}; // 所有を移した
				++oldIt;
				continue;
			}
			// 新規ノード: VB 貸与 + ヘッダ書き + MeshFeature へ acquire。
			const TerrainNodeRenderResource& node{ terrain.Nodes()[index] };
			TerrainActiveNode active{};
			active.nodeIndex = index;
			active.vertexBuffer = AcquireVertexBuffer();
			active.vertexSrv = _device.GetSrvIndex(active.vertexBuffer);
			const float size{ terrain.SectorSizeMeters() * static_cast<float>(1u << node.lod) };
			const float boundsMin[3]{ 0.0f, node.minHeight, 0.0f };
			const float boundsMax[3]{ size, node.maxHeight, size };
			const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
			active.quantBias[0] = quant.bias[0];
			active.quantBias[1] = quant.bias[1];
			active.quantBias[2] = quant.bias[2];
			active.quantStep = quant.step;
			std::byte header[kPackedMeshVertexHeaderBytes]{};
			WriteMeshVertexHeader(header, quant);
			_uploads.UploadBuffer(active.vertexBuffer, 0, Span<const std::byte>{ header, sizeof(header) });

			MeshMaterialBinding binding{};
			binding.pipeline = _legacyPipeline;
			binding.resolvePipeline = _resolvePipeline;
			binding.paramOffset = node.paramOffset;
			std::vector<MeshMaterialBinding> slots{ binding };
			active.mesh = _meshFeature.AcquireMesh(terrain.Topology(node.lod), std::move(slots), NodeTransform(instance, index));
			const float half{ 0.5f * size };
			const float yCenter{ 0.5f * (node.minHeight + node.maxHeight) };
			const float yHalf{ 0.5f * (node.maxHeight - node.minHeight) };
			const float bounds[4]{ half, yCenter, half, std::sqrt(2.0f * half * half + yHalf * yHalf) };
			_meshFeature.SetVertexBufferOverride(active.mesh, active.vertexSrv, bounds);
			_meshFeature.SetPickingId(active.mesh, instance.pickingId);
			_meshFeature.SetSelected(active.mesh, instance.selected);
			active.dirty = true;
			{
				const TerrainSurfaceSet set{ _surfacePool->Acquire() };
				active.surfaceAlbedo = set.albedo;
				active.surfaceNormal = set.normal;
				active.surfaceParams = set.params;
				active.surfaceAlbedoSrv = set.albedoSrv;
				active.surfaceNormalSrv = set.normalSrv;
				active.surfaceParamsSrv = set.paramsSrv;
				active.surfaceInitialized = set.initialized;
				active.surfaceDirty = true;
				WriteSurfaceRow(terrain, index, active); // 同フレームの Flush → AddPasses(合成 CS)→ リゾルブの順で読まれる
			}
			++_activeNodeCount;
			next.push_back(active);
		}
		while (oldIt < instance.active.size())
		{
			ReleaseNode(instance.terrain, instance.active[oldIt]);
			++oldIt;
		}
		// 隣接 LOD 差の更新(変わったノードは頂点再生成)。
		const TerrainCutParams params{ MakeCutParams(instance) };
		for (TerrainActiveNode& node : next)
		{
			const uint32_t delta{ ComputeTerrainEdgeLodDelta(params, instance.cutGrid, cut, node.nodeIndex) };
			if (delta != node.edgeLodDelta)
			{
				node.edgeLodDelta = delta;
				node.dirty = true;
			}
		}
		instance.active = std::move(next);
	}

	void TerrainFeature::UpdateLod(const Vector3f& cameraPos, const uint64_t frameIndex)
	{
		if (_instances.empty() || !_lodGate.Begin(frameIndex))
		{
			return;
		}
		std::vector<uint32_t> cut{};
		for (TerrainInstance& instance : _instances)
		{
			if (instance.terrain == nullptr || !instance.terrain->IsValid())
			{
				continue;
			}
			// MVP: transform は平行移動のみ想定(カメラを地形ローカルへ)。
			const Vector4f t{ instance.transform.GetColumn(3) };
			instance.cameraLocal = Vector3f{ cameraPos.GetX() - t.GetX(), cameraPos.GetY() - t.GetY(), cameraPos.GetZ() - t.GetZ() };
			ComputeTerrainCut(MakeCutParams(instance), instance.cutGrid, instance.cameraLocal, instance.cut, cut);
			ApplyCut(instance, cut);
			instance.cut = cut;
			UpdateMorphState(instance);
		}
	}

	void TerrainFeature::UpdateMorphState(TerrainInstance& instance)
	{
		// ジオモーフの状態(TerrainMorph.h): 段 k ごとに、ノード AABB 全体で m_k が 0 / 1 に確定しているか、
		// 距離で変わる(混在)か。混在ノードは毎フレーム再生成、確定ノードは状態が変わった時だけ再生成する
		// (確定 = 出力がカメラに依存しない、ので古いフレームの生成結果と隣ノードが必ず一致する)。
		const TerrainCutParams params{ MakeCutParams(instance) };
		for (TerrainActiveNode& node : instance.active)
		{
			const TerrainCutNode& cutNode{ instance.cutNodes[node.nodeIndex] };
			const uint32_t levels{ (std::min)(params.lodCount - 1 - cutNode.lod, kTerrainMorphMaxLevels) };
			if (levels == 0)
			{
				continue; // ルート = モーフ無し
			}
			const float dNear{ TerrainCutNodeDistance(params, cutNode, instance.cameraLocal) };
			const float dFar{ TerrainCutNodeFarDistance(params, cutNode, instance.cameraLocal) };
			uint32_t signature{ 0 };
			bool mixed{ false };
			for (uint32_t k = 0; k < levels; ++k)
			{
				const float end{ 2.0f * TerrainCutNodeSize(params, cutNode.lod + k) * instance.lodDistanceScale };
				const float start{ kTerrainMorphStartFraction * end };
				const uint32_t state{ dFar <= start ? 0u : (dNear >= end ? 1u : 2u) };
				mixed = mixed || state == 2u;
				signature |= state << (2 * k);
			}
			if (mixed || signature != node.morphSignature)
			{
				node.morphSignature = signature;
				node.dirty = true;
			}
		}
	}

	void TerrainFeature::AddPasses(RenderGraph& graph, const uint64_t frameIndex)
	{
		// SurfaceWrites はこの呼び出し(= このグラフ)で書く分だけ。先頭で必ず空にする(RenderGraph はスタック上に毎フレーム
		// 同じアドレスで作られうるので、ポインタの一致だけで「同じグラフ」とは判断できない)。
		_surfaceWrites.clear();
		_surfaceWritesGraph = &graph;
		if (_instances.empty() || !_passGate.Begin(frameIndex))
		{
			return;
		}

		AddSurfaceComposePasses(graph);

		// 表面変位の有効/無効・窓の変化 = cut 中の全ノードの頂点を作り直す(頂点生成は dirty ノードだけ走る)。
		const bool displacementOn{ _displacement.heightSrv != 0xFFFFFFFFu && _displacement.texels > 1u
			&& _displacement.extentMeters > 0.0f && GCVarTerrainDisplacement.Get() != 0 };
		if (displacementOn != _displacementWasEnabled || (displacementOn && _displacement.revision != _displacementAppliedRevision))
		{
			MarkAllNodesDirty();
			_displacementWasEnabled = displacementOn;
			_displacementAppliedRevision = _displacement.revision;
		}

		for (TerrainInstance& instance : _instances)
		{
			if (instance.terrain == nullptr)
			{
				continue;
			}
			const TerrainRenderResource& terrain{ *instance.terrain };
			for (TerrainActiveNode& active : instance.active)
			{
				if (!active.dirty)
				{
					continue;
				}
				active.dirty = false;
				const TerrainNodeRenderResource& node{ terrain.Nodes()[active.nodeIndex] };
				if (node.heightSrv == 0xFFFFFFFFu)
				{
					continue;
				}
				const RGBufferHandle dst{ graph.ImportBuffer(u8"TerrainNodeVertices", active.vertexBuffer,
					_device.GetBufferDesc(active.vertexBuffer), rhi::PipelineAccess::Undefined,
					rhi::PipelineAccess::SrvNonPixel) };

				terraingen::gTerrainVertexGenCB constants{};
				constants.heightSrv = node.heightSrv;
				constants.edgeLodDelta = active.edgeLodDelta;
				constants.samplesPerNode = kTerrainRenderSamplesPerNode;
				constants.spacing = terrain.SampleSpacing() * static_cast<float>(1u << node.lod);
				constants.heightOffset = terrain.HeightOffset();
				constants.heightScale = terrain.HeightScale();
				constants.quantBias = Vector3f{ active.quantBias[0], active.quantBias[1], active.quantBias[2] };
				constants.quantStep = active.quantStep;
				// 同 LOD の隣ノード(テクスチャは全ノード常駐なので cut に関係なく引ける)。法線をノード境界で
				// 両側差分にする=境界の照明シームを消す。
				const auto neighbourSrv{ [&](int32_t dx, int32_t dz) -> uint32_t {
					const uint32_t idx{ terrain.NodeAt(node.lod, node.gridX + dx, node.gridZ + dz) };
					return idx == kTerrainRenderInvalidNode ? 0xFFFFFFFFu : terrain.Nodes()[idx].heightSrv;
				} };
				constants.neighbourNegX = neighbourSrv(-1, 0);
				constants.neighbourPosX = neighbourSrv(1, 0);
				constants.neighbourNegZ = neighbourSrv(0, -1);
				constants.neighbourPosZ = neighbourSrv(0, 1);
				// 実データのある quad 数。セクタ数が 2^lod で割り切れない端の粗ノードは子象限が欠け、cook は
				// 隣の複製で埋めている。範囲外の頂点は CS が境界へ畳むので幽霊地形は描かれない。
				const auto validQuads{ [&](int32_t grid, uint32_t sectors) -> uint32_t {
					const uint32_t span{ 1u << node.lod };
					const uint32_t used{ static_cast<uint32_t>(grid) * span };
					const uint32_t valid{ used < sectors ? (std::min)(span, sectors - used) : 1u };
					return valid * (kTerrainRenderQuadsPerNode >> node.lod);
				} };
				constants.validQuadsX = validQuads(node.gridX, terrain.SectorsX());
				constants.validQuadsZ = validQuads(node.gridZ, terrain.SectorsZ());
				// ジオモーフ(TerrainMorph.h と同じ規則を CS が評価する)。
				constants.cameraLocal = instance.cameraLocal;
				constants.splitDistance = terrain.SectorSizeMeters() * static_cast<float>(1u << node.lod) * instance.lodDistanceScale;
				constants.origin = terrain.Origin();
				constants.spacing0 = terrain.SampleSpacing();
				constants.sampleBaseLod0X = (static_cast<uint32_t>(node.gridX) * kTerrainRenderQuadsPerNode) << node.lod;
				constants.sampleBaseLod0Z = (static_cast<uint32_t>(node.gridZ) * kTerrainRenderQuadsPerNode) << node.lod;
				constants.lod = node.lod;
				constants.morphLevels = (std::min)(terrain.LodCount() - 1 - node.lod, kTerrainMorphMaxLevels);
				// 穴(ID 255)と表面変位バッファ(ProceduralLandscape.md §3.4)。bindless の 0 は有効な index なので、
				// 無しは必ず 0xFFFFFFFF を詰める(定数のゼロ初期化のままだと SRV 0 を穴テクスチャとして読んでしまう)。
				constants.materialIdSrv = node.materialIdSrv;
				constants.dispEnabled = displacementOn ? 1u : 0u;
				constants.dispHeightSrv = displacementOn ? _displacement.heightSrv : 0xFFFFFFFFu;
				constants.dispFlagsSrv = displacementOn ? _displacement.flagsSrv : 0xFFFFFFFFu;
				constants.dispCenterX = _displacement.centerX;
				constants.dispCenterZ = _displacement.centerZ;
				constants.dispExtent = _displacement.extentMeters;
				constants.dispTexels = _displacement.texels;
				constants.dispMetersPerTexel = _displacement.texels > 1u
					? 2.0f * _displacement.extentMeters / static_cast<float>(_displacement.texels - 1u) : 0.0f;

				struct TerrainVertexGenData final
				{
					RGBufferWriteAccess dst{};
				};
				rhi::Device* const device{ &_device };
				const rhi::PipelineHandle pipeline{ _vertexGenPipeline };
				(void)graph.AddComputePass<TerrainVertexGenData>(u8"TerrainVertexGen",
					[&](ComputePassBuilder& builder, TerrainVertexGenData& data)
					{
						data.dst = builder.Write(dst, rhi::PipelineAccess::UavCompute);
					},
					[device, pipeline, constants](const RenderGraphRegistry& registry, const TerrainVertexGenData& data,
						rhi::CommandContext& commandContext) mutable
					{
						constants.dstUav = registry.GetUavIndex(data.dst);
						commandContext.SetPipeline(pipeline);
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Dispatch(kTerrainRenderMeshletsPerNode, 1, 1);
					});
			}
		}
	}

	TerrainWorldDataGpu TerrainFeature::FirstWorldData() const
	{
		for (const TerrainInstance& instance : _instances)
		{
			if (instance.terrain != nullptr && instance.terrain->WorldData().IsValid())
			{
				TerrainWorldDataGpu wd{ instance.terrain->WorldData() };
				// origin は resource 座標(entity の平行移動を含まない)。配置ぶんを足してワールドにする(TerrainEditSession と同じ)。
				const Vector4f t{ instance.transform.GetColumn(3) };
				wd.originX += t.GetX();
				wd.originZ += t.GetZ();
				wd.heightOffset += t.GetY();
				return wd;
			}
		}
		return TerrainWorldDataGpu{};
	}

	void TerrainFeature::MarkNodeDirty(const TerrainRenderResource& terrain, const uint32_t nodeIndex)
	{
		for (TerrainInstance& instance : _instances)
		{
			if (instance.terrain != &terrain)
			{
				continue;
			}
			for (TerrainActiveNode& active : instance.active)
			{
				if (active.nodeIndex == nodeIndex)
				{
					active.dirty = true;
					active.surfaceDirty = true;
				}
			}
		}
	}

	void TerrainFeature::SetSurfaceDisplacement(const uint32_t heightSrv, const uint32_t flagsSrv, const uint32_t texels,
		const float centerX, const float centerZ, const float extentMeters)
	{
		_displacement.heightSrv = heightSrv;
		_displacement.flagsSrv = flagsSrv;
		_displacement.texels = texels;
		_displacement.centerX = centerX;
		_displacement.centerZ = centerZ;
		_displacement.extentMeters = extentMeters;
		++_displacement.revision;
	}

	void TerrainFeature::ClearSurfaceDisplacement()
	{
		_displacement = SurfaceDisplacementState{ .revision = _displacement.revision + 1 };
	}

	void TerrainFeature::MarkAllNodesDirty()
	{
		for (TerrainInstance& instance : _instances)
		{
			for (TerrainActiveNode& active : instance.active)
			{
				active.dirty = true;
			}
		}
	}

	void TerrainFeature::AddSurfaceComposePasses(RenderGraph& graph)
	{
		// 地表合成(TerrainSurfaceComposite.md §3)。カメラ非依存なので surfaceDirty のノードだけ。
		for (TerrainInstance& instance : _instances)
		{
			if (instance.terrain == nullptr)
			{
				continue;
			}
			const TerrainRenderResource& terrain{ *instance.terrain };
			for (TerrainActiveNode& active : instance.active)
			{
				if (!active.surfaceDirty || !active.surfaceAlbedo.IsValid())
				{
					continue;
				}
				active.surfaceDirty = false;
				const TerrainNodeRenderResource& node{ terrain.Nodes()[active.nodeIndex] };
				// 現在状態は「前に実行されたグラフが SrvPixel へ戻した」ときだけ SrvPixel。フラグは実行後に立てる
				// (記録だけで捨てたグラフの後に SrvPixel で import すると、実体は Undefined のままでバリアが食い違う)。
				const rhi::PipelineAccess current{ active.surfaceInitialized ? rhi::PipelineAccess::SrvPixel : rhi::PipelineAccess::Undefined };
				if (!active.surfaceInitialized)
				{
					graph.AddPostExecute([this, albedo = active.surfaceAlbedo](const RenderGraph&)
						{
							// import の final = SrvPixel なので、書き手の cull に依らず実行後は 3 面とも SrvPixel。
							// ノードはハンドルで引き直す(ベクタの再配置・解放に依存しない。見つからなければ立てない=安全側)。
							for (TerrainInstance& owner : _instances)
							{
								for (TerrainActiveNode& node : owner.active)
								{
									if (node.surfaceAlbedo == albedo)
									{
										node.surfaceInitialized = true;
									}
								}
							}
						});
				}
				const RGTextureHandle albedo{ graph.ImportTexture(u8"TerrainSurfaceAlbedo", active.surfaceAlbedo,
					_device.GetTextureDesc(active.surfaceAlbedo), current, rhi::PipelineAccess::SrvPixel) };
				const RGTextureHandle normal{ graph.ImportTexture(u8"TerrainSurfaceNormal", active.surfaceNormal,
					_device.GetTextureDesc(active.surfaceNormal), current, rhi::PipelineAccess::SrvPixel) };
				const RGTextureHandle params{ graph.ImportTexture(u8"TerrainSurfaceParams", active.surfaceParams,
					_device.GetTextureDesc(active.surfaceParams), current, rhi::PipelineAccess::SrvPixel) };
				// 読み手(VisBuffer リゾルブ)が依存を宣言できるように、このグラフで書く 3 面を覚える(SurfaceWrites)。
				_surfaceWrites.push_back(albedo);
				_surfaceWrites.push_back(normal);
				_surfaceWrites.push_back(params);

				const auto neighbourIdSrv{ [&](int32_t dx, int32_t dz) -> uint32_t {
					const uint32_t idx{ terrain.NodeAt(node.lod, node.gridX + dx, node.gridZ + dz) };
					return idx == kTerrainRenderInvalidNode ? 0xFFFFFFFFu : terrain.Nodes()[idx].materialIdSrv;
				} };
				const float nodeSize{ terrain.SectorSizeMeters() * static_cast<float>(1u << node.lod) };
				namespace composegen = generated::targets::windows_dx12;
				composegen::gTerrainSurfaceComposeCB constants{};
				constants.materialIdSrv = node.materialIdSrv;
				constants.neighbourNegX = neighbourIdSrv(-1, 0);
				constants.neighbourPosX = neighbourIdSrv(1, 0);
				constants.neighbourNegZ = neighbourIdSrv(0, -1);
				constants.neighbourPosZ = neighbourIdSrv(0, 1);
				constants.layerTableSrv = terrain.LayerTableSrv();
				constants.layerCount = terrain.LayerCount();
				constants.texels = kTerrainSurfaceTexels;
				constants.gutter = kTerrainSurfaceGutter;
				constants.nodeOriginX = terrain.Origin().GetX() + static_cast<float>(node.gridX) * nodeSize;
				constants.nodeOriginZ = terrain.Origin().GetZ() + static_cast<float>(node.gridZ) * nodeSize;
				constants.nodeSizeMeters = nodeSize;

				struct SurfaceComposeData final
				{
					RGTextureUAV albedo{};
					RGTextureUAV normal{};
					RGTextureUAV params{};
				};
				rhi::Device* const device{ &_device };
				const rhi::PipelineHandle pipeline{ _surfaceComposePipeline };
				(void)graph.AddComputePass<SurfaceComposeData>(u8"TerrainSurfaceCompose",
					[&](ComputePassBuilder& builder, SurfaceComposeData& data)
					{
						data.albedo = builder.Write(graph.CreateUAV(albedo));
						data.normal = builder.Write(graph.CreateUAV(normal));
						data.params = builder.Write(graph.CreateUAV(params));
					},
					[device, pipeline, constants](const RenderGraphRegistry& registry, const SurfaceComposeData& data,
						rhi::CommandContext& commandContext) mutable
					{
						constants.albedoUav = registry.GetUavIndex(data.albedo);
						constants.normalUav = registry.GetUavIndex(data.normal);
						constants.paramsUav = registry.GetUavIndex(data.params);
						commandContext.SetPipeline(pipeline);
						UploadPassConstants(*device, commandContext, constants);
						const uint32_t groups{ (kTerrainSurfaceSize + 7) / 8 };
						commandContext.Dispatch(groups, groups, 1);
					});
			}
		}
	}
}
