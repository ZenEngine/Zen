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
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Quaternion.h>
#include "MeshVertexPack.h" // ComputeMeshVertexQuantization / WriteMeshVertexHeader
#include <algorithm>
#include <cmath>
#include <cstring>

#include <Passes/TerrainVertexGen.CsTerrainVertexGen.g.h>

namespace zen
{
	namespace terraingen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrain, Info, All);

		constexpr uint64_t kNodeVertexBufferBytes{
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

		// 地形 resolve PS(エンジン組み込み)。MaterialShaderCache のキー空間に固定ハッシュで登録する
		// (同一 PSO はバケットへ dedupe される=1 バケット消費)。
		_resolvePipeline = _materialShaders.GetOrCreate("zen-terrain-resolve",
			shaders.GetBytecode("Passes.TerrainResolve", "PsTerrainResolve"), MaterialVertexPath::VisBufferResolve);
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
				ReleaseNode(node);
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
				ReleaseNode(node);
			}
			instance->active.clear();
			_instances.erase(handle);
		}
	}

	void TerrainFeature::ReleaseNode(TerrainActiveNode& node)
	{
		_meshFeature.ReleaseMesh(node.mesh);
		if (node.vertexBuffer.IsValid())
		{
			_vertexBufferPool.push_back(node.vertexBuffer); // 遅延破棄はしない(プールへ戻す)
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
		desc.sizeInBytes = kNodeVertexBufferBytes;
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
				ReleaseNode(instance.active[oldIt]);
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
			++_activeNodeCount;
			next.push_back(active);
		}
		while (oldIt < instance.active.size())
		{
			ReleaseNode(instance.active[oldIt]);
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
		if (_instances.empty() || !_passGate.Begin(frameIndex))
		{
			return;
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
}
