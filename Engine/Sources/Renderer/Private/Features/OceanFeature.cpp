#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/TerrainRenderResource.h> // 共有格子(BuildGridTopology)の寸法定数
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Quaternion.h>
#include "MeshVertexPack.h"
#include "../Resources/GridTopology.h"
#include <algorithm>
#include <cmath>
#include <cstring>

#include <Passes/OceanVertexGen.CsOceanVertexGen.g.h>

namespace zen
{
	namespace oceangen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogOceanFeature, Info, All);

		constexpr uint64_t kNodeVertexBufferBytes{
			kPackedMeshVertexHeaderBytes + static_cast<uint64_t>(OceanFeature::kNodeVertexCount) * kPackedMeshVertexStride };
		constexpr uint64_t kParamsBufferBytes{ sizeof(OceanParamsHeaderGpu) + sizeof(OceanSlotGpu) * OceanFeature::kSlotCapacity };
		/** スロットブロックの magic('OCEA')。WaterMaterial.slang の kOceanSlotMagic と一致。 */
		constexpr uint32_t kOceanSlotMagic{ 0x4145434Fu };
		/** スカートの頂点生成に渡す LOD(mip が必ず最終段へクランプされる大きな値)。 */
		constexpr uint32_t kSkirtVertexGenLod{ 24 };
	}

	OceanFeature::OceanFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
		MaterialShaderCache& materialShaders, MaterialSystem& materials, MeshFeature& meshFeature)
		: _device{ device }
		, _uploads{ uploads }
		, _materialShaders{ materialShaders }
		, _materials{ materials }
		, _meshFeature{ meshFeature }
		, _simulation{ std::make_unique<OceanSimulation>(device, shaders, psoCache) }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.OceanVertexGen", "CsOceanVertexGen");
		desc.debugName = u8"OceanVertexGenPipeline";
		_vertexGenPipeline = psoCache.GetOrCreate(desc);
		_resolvePipeline = _materialShaders.GetOrCreate("zen-ocean-resolve",
			shaders.GetBytecode("Passes.OceanResolve", "PsOceanResolve"), MaterialVertexPath::VisBufferResolve);
		_forwardPipeline = _materialShaders.GetOrCreate("zen-ocean-forward",
			shaders.GetBytecode("Passes.OceanForward", "PsOceanForward"), MaterialVertexPath::WaterForward);
		_legacyPipeline = _materialShaders.DefaultPipeline(MaterialVertexPath::Standard);

		rhi::BufferDesc bufferDesc{};
		bufferDesc.sizeInBytes = kParamsBufferBytes;
		bufferDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		bufferDesc.memory = rhi::MemoryAccess::GpuOnly;
		bufferDesc.debugName = u8"OceanParams";
		_paramsBuffer = _device.CreateBuffer(bufferDesc);
		_paramsSrv = _device.GetSrvIndex(_paramsBuffer);

		// スロット別パラメータブロックを全スロット分ここで登録する(内容は slot index と paramsSrv と magic だけ =
		// 生成時に確定する不変データ)。シーン生成はフレームの描画より前なので、次フレーム先頭の
		// MaterialSystem::Flush が全ブロックを GPU へ載せ、AcquireSlot 時点では常に GPU に存在する。
		// (AcquireSlot 内で登録すると Flush 後の追記になり、そのフレームの水面 PS が magic 不一致 → マゼンタ)
		_slotParamOffsets.reserve(kSlotCapacity);
		for (uint32_t slotIndex{ 0 }; slotIndex < kSlotCapacity; ++slotIndex)
		{
			OceanSlotParamsGpu params{};
			params.slot = slotIndex;
			params.paramsSrv = _paramsSrv;
			params.magic = kOceanSlotMagic;
			_slotParamOffsets.push_back(_materials.RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&params), sizeof(params) }));
		}
	}

	OceanFeature::~OceanFeature()
	{
		for (OceanInstance& instance : _instances)
		{
			ReleaseAllNodes(instance);
		}
		for (StaticMeshRenderResource& topology : _topology)
		{
			topology.Destroy(_device);
		}
		_topology.clear();
		if (_skirtTopologyValid)
		{
			_skirtTopology.Destroy(_device);
			_skirtTopologyValid = false;
		}
		for (VertexSlot& slot : _slots)
		{
			for (rhi::BufferHandle& buffer : slot.buffer)
			{
				if (buffer.IsValid())
				{
					_device.DestroyBuffer(buffer);
				}
			}
		}
		_slots.clear();
		if (_paramsBuffer.IsValid())
		{
			_device.DestroyBuffer(_paramsBuffer);
		}
	}

	OceanHandle OceanFeature::Acquire(const OceanSettings& settings, const Matrix44f& transform, const uint32_t pickingId)
	{
		if (!_instances.empty())
		{
			ZEN_LOG(LogOceanFeature, Warning, u8"Ocean は 1 世界 1 個です。2 個目の OceanComponent は無視します");
			return OceanHandle{};
		}
		OceanInstance instance{};
		instance.settings = settings;
		instance.transform = transform;
		instance.pickingId = pickingId;
		ApplySimulationSettings(settings);
		return _instances.emplace(std::move(instance));
	}

	void OceanFeature::ApplySimulationSettings(const OceanSettings& settings)
	{
		OceanSimulationSettings sim{ settings.simulation };
		if (_resolutionOverride != 0)
		{
			sim.spectrum.resolution = _resolutionOverride;
		}
		// 品質段階の上限(Low 128 / Medium 256)。High はコンポーネント値のまま。
		if (_quality == 0)
		{
			sim.spectrum.resolution = (std::min)(sim.spectrum.resolution, 128u);
		}
		else if (_quality == 1)
		{
			sim.spectrum.resolution = (std::min)(sim.spectrum.resolution, 256u);
		}
		if (_simulation->SetSettings(sim))
		{
			// 波が変わった: 遠景の間引き(最大 4 フレーム)や錐台外のノードが旧波形の VB のまま残らないよう、次の生成で全ノードを更新する。
			_regenerateAllNodes = true;
		}
	}

	void OceanFeature::SetSettings(const OceanHandle handle, const OceanSettings& settings)
	{
		if (OceanInstance* instance{ _instances.get(handle) })
		{
			if (instance->settings == settings)
			{
				return;
			}
			// 水マテリアルの PSO が変わる = binding 差し替えが要る(ノード再取得)。
			// materialParamOffset だけの変化は毎フレームのヘッダ upload が拾うので再取得不要。
			const bool bindingChanged{ instance->settings.waterPipeline != settings.waterPipeline };
			instance->settings = settings;
			ApplySimulationSettings(settings);
			if (bindingChanged)
			{
				ReleaseAllNodes(*instance);
			}
		}
	}

	void OceanFeature::SetResolutionOverride(const uint32_t resolution)
	{
		if (_resolutionOverride == resolution)
		{
			return;
		}
		_resolutionOverride = resolution;
		// cvar 変更を即反映する(旧実装は保存のみで、コンポーネント設定を触るまで無効だった)。
		for (const OceanInstance& instance : _instances)
		{
			ApplySimulationSettings(instance.settings);
		}
	}

	void OceanFeature::SetTranslucentEnabled(const bool enabled)
	{
		if (_translucent == enabled)
		{
			return;
		}
		_translucent = enabled;
		// バインディング(半透明 forward ⇔ 不透明 VisBuffer)を差し替えるため全ノードを解放し、
		// 次の UpdateLod に再取得させる(velocity の ping-pong 要否も変わる)。
		for (OceanInstance& instance : _instances)
		{
			ReleaseAllNodes(instance);
		}
	}

	void OceanFeature::SetEnabled(const bool enabled)
	{
		if (_enabled == enabled)
		{
			return;
		}
		_enabled = enabled;
		if (!enabled)
		{
			// 凍結した海面を残さない(r.Ocean 0 = cut を空にする)。再有効化は次フレームの UpdateLod が再取得。
			for (OceanInstance& instance : _instances)
			{
				ReleaseAllNodes(instance);
			}
		}
	}

	void OceanFeature::SetTransform(const OceanHandle handle, const Matrix44f& transform)
	{
		if (OceanInstance* instance{ _instances.get(handle) })
		{
			// Y だけが海面高度に効く(XZ/回転/スケールは無視)ので、Y が変わったときだけノード/スカートを更新する
			// (全行列比較だと entity の XZ 移動や親のジッタで毎同期スカートを作り直していた)。
			if (instance->transform.GetColumn(3).GetY() != transform.GetColumn(3).GetY())
			{
				instance->transform = transform;
				for (OceanActiveNode& node : instance->active)
				{
					_meshFeature.SetTransform(node.mesh, NodeTransform(*instance, node.key));
				}
				ReleaseSkirt(); // Y が変わる = 次の UpdateLod で新しい高さのスカートを再生成
			}
			else
			{
				instance->transform = transform; // 値は追従させる(比較対象の Y は同じ)
			}
		}
	}

	void OceanFeature::SetSelected(const OceanHandle handle, const bool selected)
	{
		if (OceanInstance* instance{ _instances.get(handle) })
		{
			instance->selected = selected;
			for (OceanActiveNode& node : instance->active)
			{
				_meshFeature.SetSelected(node.mesh, selected);
			}
			if (_skirtSlot < _slots.size())
			{
				_meshFeature.SetSelected(_skirtMesh, selected);
			}
		}
	}

	void OceanFeature::Release(const OceanHandle handle)
	{
		if (OceanInstance* instance{ _instances.get(handle) })
		{
			ReleaseAllNodes(*instance);
			_instances.erase(handle);
		}
	}

	void OceanFeature::ReleaseAllNodes(OceanInstance& instance)
	{
		for (OceanActiveNode& node : instance.active)
		{
			ReleaseNode(node);
		}
		instance.active.clear();
		ReleaseSkirt();
	}

	void OceanFeature::ReleaseSkirt()
	{
		if (_skirtSlot >= _slots.size())
		{
			return; // スカート未生成
		}
		_meshFeature.ReleaseMesh(_skirtMesh);
		_skirtMesh = MeshHandle{};
		_slots[_skirtSlot].inUse = false;
		_slots[_skirtSlot].lastWrittenFrame = -1;
		_skirtSlot = 0xFFFFFFFFu;
	}

	void OceanFeature::ReleaseNode(OceanActiveNode& node)
	{
		_meshFeature.ReleaseMesh(node.mesh);
		if (node.slot < _slots.size())
		{
			_slots[node.slot].inUse = false;
		}
		if (_activeNodeCount > 0)
		{
			--_activeNodeCount;
		}
		node = OceanActiveNode{};
	}

	uint32_t OceanFeature::AcquireSlot(const bool wantVelocity)
	{
		const auto makeBuffer{ [&]() {
			rhi::BufferDesc desc{};
			desc.sizeInBytes = kNodeVertexBufferBytes;
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = u8"OceanNodeVertices";
			return _device.CreateBuffer(desc);
		} };
		// 空きスロットは velocity 適性(ping-pong 2 枚目の有無)が合うものを優先(バッファ確保の往復を減らす)。
		uint32_t fallback{ 0xFFFFFFFFu };
		for (uint32_t i = 0; i < _slots.size(); ++i)
		{
			if (_slots[i].inUse)
			{
				continue;
			}
			const bool hasVelocity{ _slots[i].buffer[1].IsValid() };
			if (hasVelocity == wantVelocity)
			{
				fallback = i;
				break;
			}
			if (fallback == 0xFFFFFFFFu)
			{
				fallback = i;
			}
		}
		if (fallback == 0xFFFFFFFFu)
		{
			if (_slots.size() >= kSlotCapacity)
			{
				return 0xFFFFFFFFu;
			}
			VertexSlot slot{};
			slot.buffer[0] = makeBuffer();
			slot.srv[0] = _device.GetSrvIndex(slot.buffer[0]);
			// スロット別パラメータブロック(不変)は生成時に先行登録済み(GPU 反映済みのオフセットを引くだけ)。
			// 可変データは OceanParams バッファ側。
			slot.paramOffset = _slotParamOffsets[_slots.size()];
			_slots.push_back(slot);
			fallback = static_cast<uint32_t>(_slots.size() - 1);
		}
		VertexSlot& slot{ _slots[fallback] };
		if (wantVelocity && !slot.buffer[1].IsValid() && _velocitySlotCount < kMaxVelocitySlots)
		{
			slot.buffer[1] = makeBuffer();
			slot.srv[1] = _device.GetSrvIndex(slot.buffer[1]);
			++_velocitySlotCount;
		}
		slot.inUse = true;
		slot.lastWrittenFrame = -1; // 再利用スロットの前フレーム頂点は別ノードのもの = 無効化
		return fallback;
	}

	MeshMaterialBinding OceanFeature::MakeBinding(const OceanInstance& instance, const uint32_t paramOffset) const
	{
		MeshMaterialBinding binding{};
		binding.paramOffset = paramOffset;
		if (_translucent)
		{
			// 水面 forward(既定): Water リストへ WaterForward PSO で提出(深度 + velocity を書く準不透明)。
			// GBuffer/meshlet/シャドウは提出されない = 屈折の背景(不透明シーン)に自分が写らない。
			// SingleLayerWater マテリアル(cook 産の水テンプレート PS)があればそれ、なければ組み込み既定。
			binding.water = true;
			binding.forwardPipeline = instance.settings.waterPipeline.IsValid()
				? instance.settings.waterPipeline
				: _forwardPipeline;
		}
		else
		{
			// 不透明フォールバック(r.Ocean.Forward 0): 従来の VisBuffer リゾルブ経路(マテリアル非対応)。
			binding.pipeline = _legacyPipeline;
			binding.resolvePipeline = _resolvePipeline;
		}
		return binding;
	}

	void OceanFeature::UploadSlotHeader(const VertexSlot& slot, const MeshVertexQuantization& quant)
	{
		std::byte header[kPackedMeshVertexHeaderBytes]{};
		WriteMeshVertexHeader(header, quant);
		for (const rhi::BufferHandle& buffer : slot.buffer)
		{
			if (buffer.IsValid())
			{
				_uploads.UploadBuffer(buffer, 0, Span<const std::byte>{ header, sizeof(header) });
			}
		}
	}

	void OceanFeature::EnsureTopology()
	{
		const float heightBound{ _simulation->HeightBound() };
		const float horizontalBound{ _simulation->HorizontalBound() };
		const float patchLength{ _simulation->Settings().spectrum.patchLength };
		const bool same{ !_topology.empty() && _topologyHeightBound == heightBound
			&& _topologyHorizontalBound == horizontalBound && _topologyPatchLength == patchLength };
		if (same)
		{
			return;
		}
		// トポロジを作り直す = 参照している全ノード(スカート含む)を先に解放(次の cut で再取得される)。
		for (OceanInstance& instance : _instances)
		{
			ReleaseAllNodes(instance);
		}
		ReleaseSkirt();
		for (StaticMeshRenderResource& topology : _topology)
		{
			topology.Destroy(_device);
		}
		_topology.clear();
		_topology.reserve(kLodCount);
		for (uint32_t lod = 0; lod < kLodCount; ++lod)
		{
			const float spacing{ patchLength / static_cast<float>(kNodeQuadsPerSide) * static_cast<float>(1u << lod) };
			const RenderMeshData data{ BuildGridTopology(spacing, -heightBound, heightBound, horizontalBound,
				kNodePatchesPerSide) };
			_topology.push_back(StaticMeshRenderResource::Create(_device, _uploads, data, u8"OceanTopology"));
		}
		if (_skirtTopologyValid)
		{
			_skirtTopology.Destroy(_device);
		}
		{
			// スカートは平板なので粗い格子で作る(ノードの 1/64 の三角形数。見た目は同じ)。
			const float skirtSpacing{ patchLength * kSkirtSizeFactor / static_cast<float>(kSkirtQuadsPerSide) };
			const RenderMeshData data{ BuildGridTopology(skirtSpacing, -heightBound, heightBound, horizontalBound,
				kSkirtPatchesPerSide) };
			_skirtTopology = StaticMeshRenderResource::Create(_device, _uploads, data, u8"OceanSkirtTopology");
			_skirtTopologyValid = true;
		}
		_topologyHeightBound = heightBound;
		_topologyHorizontalBound = horizontalBound;
		_topologyPatchLength = patchLength;
	}

	void OceanFeature::EnsureSkirt(const OceanInstance& instance)
	{
		// 水平線スカート: 96km の有限被覆の外側を埋める 1 枚の巨大平板(2097km 四方・mip 最終段 ≈ 平坦)。
		// 実ノードとの z-fight を避けるため、海面より heightBound+1m 下げて置く(波の最下点より下 = 交差しない。
		// 被覆端での段差は ≥48km 先なのでサブピクセル)。origin は root 辺長でカメラにスナップ(スカート辺長は
		// root の 64 倍なので、スナップは常に格子整合。内容はワールド固定 uv なので再センタリングは見えない)。
		if (!_skirtTopologyValid)
		{
			return;
		}
		const OceanCutParams params{ CutParams(instance) };
		const float rootSize{ OceanNodeSize(params, kLodCount - 1) };
		const float skirtSize{ _simulation->Settings().spectrum.patchLength * kSkirtSizeFactor };
		const float originX{ (std::floor(_cameraHint.GetX() / rootSize) - std::floor(skirtSize / rootSize * 0.5f)) * rootSize };
		const float originZ{ (std::floor(_cameraHint.GetZ() / rootSize) - std::floor(skirtSize / rootSize * 0.5f)) * rootSize };
		const float skirtY{ instance.transform.GetColumn(3).GetY() - (_simulation->HeightBound() + 1.0f) };
		const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, Vector3f{ originX, skirtY, originZ }) };

		if (_skirtSlot >= _slots.size())
		{
			const uint32_t slotIndex{ AcquireSlot(false) };
			if (slotIndex == 0xFFFFFFFFu)
			{
				return; // 予算満杯(kSlotCapacity はスカート分を含むので来ないはず)
			}
			_skirtSlot = slotIndex;
			_skirtWrittenFrame = -1;
			const float h{ _simulation->HeightBound() };
			const float d{ _simulation->HorizontalBound() };
			const float boundsMin[3]{ -d, -h, -d };
			const float boundsMax[3]{ skirtSize + d, h, skirtSize + d };
			// 2097km の範囲を int16 に入れるので格子は 64m。XZ 頂点は 65,536m の倍数(誤差 0)、Y は最終 mip
			// (2×2 平均 ≈ 0)を 64m 格子へ丸めるので 0 になる = 平板として正しい。最終 mip に非零の平均が乗る
			// 設計変更をしたら Y だけ非量子化にすること(±64m に化ける)。
			const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
			_skirtQuantBias[0] = quant.bias[0];
			_skirtQuantBias[1] = quant.bias[1];
			_skirtQuantBias[2] = quant.bias[2];
			_skirtQuantStep = quant.step;
			UploadSlotHeader(_slots[_skirtSlot], quant);

			std::vector<MeshMaterialBinding> slots{ MakeBinding(instance, _slots[_skirtSlot].paramOffset) };
			_skirtMesh = _meshFeature.AcquireMesh(_skirtTopology, std::move(slots), transform);
			const float half{ 0.5f * skirtSize };
			const float radiusXz{ std::sqrt(2.0f) * (half + d) };
			const float bounds[4]{ half, 0.0f, half, std::sqrt(radiusXz * radiusXz + h * h) };
			_meshFeature.SetVertexBufferOverride(_skirtMesh, _slots[_skirtSlot].srv[0], bounds);
			// スカートはカメラを内包する(bounds 中心 = root 格子角 ≈ カメラ近傍)ので、自動ソートだと
			// 「最も手前」に化けてノードの上に描かれ、root 角の視線深度を境に波の無い平板へ切り替わる
			// 境界線が出る(2026-09-03 実機報告)。常に最初(最遠)に描く。
			_meshFeature.SetTranslucentSortDepth(_skirtMesh, 3.0e38f);
			_meshFeature.SetPickingId(_skirtMesh, instance.pickingId);
			_meshFeature.SetSelected(_skirtMesh, instance.selected);
			_skirtOriginX = originX;
			_skirtOriginZ = originZ;
			return;
		}
		if (originX != _skirtOriginX || originZ != _skirtOriginZ)
		{
			_skirtOriginX = originX;
			_skirtOriginZ = originZ;
			_meshFeature.SetTransform(_skirtMesh, transform);
		}
	}

	OceanCutParams OceanFeature::CutParams(const OceanInstance& instance) const noexcept
	{
		OceanCutParams params{};
		params.lod0SizeMeters = _simulation->Settings().spectrum.patchLength;
		params.lodCount = kLodCount;
		params.lodDistanceScale = instance.settings.lodDistanceScale > 0.0f ? instance.settings.lodDistanceScale : 1.0f;
		params.maxNodes = kMaxActiveNodes;
		params.oceanY = instance.transform.GetColumn(3).GetY();
		params.heightBound = _simulation->HeightBound();
		return params;
	}

	Matrix44f OceanFeature::NodeTransform(const OceanInstance& instance, const OceanNodeKey& key) const
	{
		const float size{ OceanNodeSize(CutParams(instance), key.lod) };
		const Vector3f offset{ static_cast<float>(key.gridX) * size, instance.transform.GetColumn(3).GetY(),
			static_cast<float>(key.gridZ) * size };
		return Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::Identity, offset);
	}

	void OceanFeature::ApplyCut(OceanInstance& instance, const std::vector<OceanNodeKey>& cut)
	{
		const OceanCutParams params{ CutParams(instance) };

		// ---- フェーズ 1: cut に無い旧ノードを先に**全部**解放する。 ----
		// 取得しながら解放する 1 パス走査だと、新旧キーの並び次第で「旧ノードがスロットを掴んだまま
		// 新ノードを取得」する過渡状態が最大 2×kMaxActiveNodes 必要になり、プール枯渇でノードを落とす
		// (= カメラを引いたときの矩形の穴)。解放を先に済ませれば過渡使用量 ≤ |cut| ≤ kMaxActiveNodes。
		std::vector<OceanActiveNode> survivors{};
		survivors.reserve(cut.size());
		{
			size_t cutIt{ 0 };
			for (OceanActiveNode& node : instance.active)
			{
				while (cutIt < cut.size() && cut[cutIt].Packed() < node.key.Packed())
				{
					++cutIt;
				}
				if (cutIt < cut.size() && cut[cutIt] == node.key)
				{
					survivors.push_back(node);
					++cutIt;
				}
				else
				{
					ReleaseNode(node);
				}
			}
		}

		// ---- フェーズ 2: cut を歩いて、生存ノードをマージしつつ欠けを取得する。 ----
		std::vector<OceanActiveNode> next{};
		next.reserve(cut.size());
		size_t surviveIt{ 0 };
		for (const OceanNodeKey& key : cut)
		{
			if (surviveIt < survivors.size() && survivors[surviveIt].key == key)
			{
				next.push_back(survivors[surviveIt]);
				++surviveIt;
				continue;
			}
			// velocity の ping-pong: 不透明(meshlet)経路は velocity MS が、水パスは水 VS が前フレーム VB を読む。
			const uint32_t slotIndex{ AcquireSlot(key.lod <= kVelocityLodMax) }; // 近景は VB を ping-pong(velocity)
			if (slotIndex == 0xFFFFFFFFu)
			{
				// cut ≤ kMaxActiveNodes が保証される限り来ない(来たら実装バグ)。
				ZEN_LOG(LogOceanFeature, Warning, u8"Ocean VB スロットが枯渇しました(ノードを描画から落とします)");
				continue;
			}
			const VertexSlot& slot{ _slots[slotIndex] };
			OceanActiveNode active{};
			active.key = key;
			active.slot = slotIndex;
			const float size{ OceanNodeSize(params, key.lod) };
			const float h{ _simulation->HeightBound() };
			const float d{ _simulation->HorizontalBound() };
			const float boundsMin[3]{ -d, -h, -d };
			const float boundsMax[3]{ size + d, h, size + d };
			const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
			active.quantBias[0] = quant.bias[0];
			active.quantBias[1] = quant.bias[1];
			active.quantBias[2] = quant.bias[2];
			active.quantStep = quant.step;
			UploadSlotHeader(slot, quant);

			std::vector<MeshMaterialBinding> slots{ MakeBinding(instance, slot.paramOffset) };
			active.mesh = _meshFeature.AcquireMesh(_topology[key.lod], std::move(slots), NodeTransform(instance, key));
			const float half{ 0.5f * size };
			const float radiusXz{ std::sqrt(2.0f) * (half + d) };
			const float bounds[4]{ half, 0.0f, half, std::sqrt(radiusXz * radiusXz + h * h) };
			std::memcpy(active.boundsLocal, bounds, sizeof(bounds));
			_meshFeature.SetVertexBufferOverride(active.mesh, slot.srv[0], bounds);
			_meshFeature.SetPickingId(active.mesh, instance.pickingId);
			_meshFeature.SetSelected(active.mesh, instance.selected);
			++_activeNodeCount;
			next.push_back(active);
		}
		for (OceanActiveNode& node : next)
		{
			node.edgeLodDelta = ComputeOceanEdgeLodDelta(params, cut, node.key);
		}
		instance.active = std::move(next);
	}

	void OceanFeature::AddViewFrustum(const uint64_t frameIndex, const Frustum& frustum)
	{
		// 「新フレーム」は FrameGate で検出する。frameIndex の一致比較だと、FrameCount が context ごとに違う場合に
		// 3 view 目以降で毎回 swap+clear が走り、先頭 view の錐台が union から落ちた(そのペインの波が更新されない)。
		if (_frustumGate.Begin(frameIndex))
		{
			_frustumsPrevious.swap(_frustumsCurrent);
			_frustumsCurrent.clear();
		}
		_frustumsCurrent.push_back(frustum);
	}

	void OceanFeature::SetQuality(const uint32_t quality)
	{
		const uint32_t clamped{ (std::min)(quality, 2u) };
		if (clamped == _quality)
		{
			return;
		}
		_quality = clamped;
		for (const OceanInstance& instance : _instances)
		{
			ApplySimulationSettings(instance.settings); // N の上限が変わる(テクスチャ再生成 → 次の UpdateLod が再結線)
		}
	}

	void OceanFeature::UpdateLod(const uint64_t frameIndex)
	{
		// カメラ hint 未受領(まだパースペクティブ view が来ていない)なら cut を作らない。
		if (!_enabled || _instances.empty() || !_hasCameraHint || !_lodGate.Begin(frameIndex))
		{
			return;
		}
		EnsureTopology();
		std::vector<OceanNodeKey> cut{};
		for (OceanInstance& instance : _instances)
		{
			ComputeOceanCut(CutParams(instance), _cameraHint, cut);
			ApplyCut(instance, cut);
			EnsureSkirt(instance);
		}
	}

	void OceanFeature::UploadParams()
	{
		// 設定 + スロット表(グラフごとに upload。forward PS が bindless で読む。SRV は全て永続)。
		std::byte bytes[kParamsBufferBytes]{};
		OceanParamsHeaderGpu header{};
		const OceanSimulationSettings& sim{ _simulation->Settings() };
		header.derivsSrv0 = _simulation->DerivsSrv(0);
		header.derivsSrv1 = _simulation->DerivsSrv(1);
		header.derivsSrv2 = _simulation->DerivsSrv(2);
		header.foamSrv = _simulation->FoamSrv();
		header.displacementSrv0 = _simulation->DisplacementSrv(0);
		header.displacementSrv1 = _simulation->DisplacementSrv(1);
		header.displacementSrv2 = _simulation->DisplacementSrv(2);
		header.invPatch0 = 1.0f / _simulation->CascadePatchLength(0);
		header.invPatch1 = 1.0f / _simulation->CascadePatchLength(1);
		header.invPatch2 = 1.0f / _simulation->CascadePatchLength(2);
		header.derivsSrv3 = _simulation->DerivsSrv(3);
		header.displacementSrv3 = _simulation->DisplacementSrv(3);
		header.invPatch3 = 1.0f / _simulation->CascadePatchLength(3);
		header.windDirX = sim.spectrum.windDirX;
		header.windDirZ = sim.spectrum.windDirZ;
		header.patch0 = sim.spectrum.patchLength;
		header.simResolution = static_cast<float>(_simulation->Resolution());
		header.simResolution3 = static_cast<float>(_simulation->CascadeResolution(3)); // うねりカスケードは N/4
		header.debugView = _debugView;
		header.slotCount = static_cast<uint32_t>(_slots.size());
		// forward(半透明)入力。SRV は永続(packet の定数確定後も安定)。無効 = シェーダ側フォールバック。
		header.sceneColorCopySrv = _forwardInputs.sceneColorCopySrv;
		header.sceneDepthCopySrv = _forwardInputs.sceneDepthCopySrv;
		header.dirLightBufferSrv = _forwardInputs.dirLightBufferSrv;
		header.dirLightCount = _forwardInputs.dirLightCount;
		header.skyShSrv = _forwardInputs.skyShSrv;
		header.prefilteredEnvSrv = _forwardInputs.prefilteredEnvSrv;
		header.envBrdfLutSrv = _forwardInputs.envBrdfLutSrv;
		header.prefilteredMipCount = _forwardInputs.prefilteredMipCount;
		header.cameraNear = _forwardInputs.cameraNear;
		header.refractionStrength = 1.0f;
		header.absorptionScale = 1.0f;
		header.sssStrength = 1.0f;
		header.materialParamOffset = 0xFFFFFFFFu;
		header.sunTransmittance[0] = _forwardInputs.sunTransmittance[0];
		header.sunTransmittance[1] = _forwardInputs.sunTransmittance[1];
		header.sunTransmittance[2] = _forwardInputs.sunTransmittance[2];
		// foam クリップマップ窓(sim が今フレーム決めた origin)。
		header.foamOriginX = _simulation->FoamOriginX();
		header.foamOriginZ = _simulation->FoamOriginZ();
		header.foamCoverage = OceanSimulation::kFoamCoverageMeters;
		header.foamInvCoverage = 1.0f / OceanSimulation::kFoamCoverageMeters;
		header.foamThreshold = sim.foamThreshold;
		header.foamSoftness = sim.foamSoftness;
		header.foamInvHeightBound = 1.0f / (std::max)(_simulation->WindWaveHeightBound(), 0.05f); // 風波のみ(sim と同じ)
		// 発生式の形は蓄積 CS と共有(片方だけ緩いと、瞬時値が表示の下限になって蓄積を絞れない)。
		header.foamSharpen = OceanSimulation::kFoamSharpen;
		header.foamCrestBias = OceanSimulation::kFoamCrestBias;
		header.foamValid = _simulation->FoamHistoryValid() ? 1u : 0u;
		header.orthoFar = _forwardInputs.orthoFar;
		header.orthoRange = _forwardInputs.orthoRange;
		header.fogVolumeSrv = _forwardInputs.fogVolumeSrv;
		header.fogMaxDistance = _forwardInputs.fogMaxDistance;
		// 未解像傾き分散表(有効 roughness 用。風向の枝 along / 直交 across の 2 軸)。
		for (uint32_t c = 0; c < OceanSimulation::kCascadeCount; ++c)
		{
			const OceanSlopeResidualTable& table{ _simulation->SlopeResidual(c) };
			for (uint32_t m = 0; m < kOceanSlopeTableMips; ++m)
			{
				header.slopeResidualAlong[c * kOceanSlopeTableMips + m] = table.residualAlong[m];
				header.slopeResidualAcross[c * kOceanSlopeTableMips + m] = table.residualAcross[m];
			}
		}
		for (const OceanInstance& instance : _instances)
		{
			header.oceanY = instance.transform.GetColumn(3).GetY();
			header.materialParamOffset = instance.settings.waterMaterialParamOffset;
			header.deepColorR = instance.settings.deepColor[0];
			header.deepColorG = instance.settings.deepColor[1];
			header.deepColorB = instance.settings.deepColor[2];
			header.roughness = instance.settings.roughness;
			header.foamRoughness = instance.settings.foamRoughness;
			const OceanCutParams params{ CutParams(instance) };
			for (const OceanActiveNode& node : instance.active)
			{
				const float size{ OceanNodeSize(params, node.key.lod) };
				OceanSlotGpu slot{};
				slot.originX = static_cast<float>(node.key.gridX) * size;
				slot.originZ = static_cast<float>(node.key.gridZ) * size;
				slot.size = size;
				std::memcpy(bytes + sizeof(OceanParamsHeaderGpu) + static_cast<size_t>(node.slot) * sizeof(OceanSlotGpu), &slot, sizeof(slot));
			}
		}
		if (_skirtSlot < _slots.size())
		{
			OceanSlotGpu slot{};
			slot.originX = _skirtOriginX;
			slot.originZ = _skirtOriginZ;
			slot.size = sim.spectrum.patchLength * kSkirtSizeFactor;
			std::memcpy(bytes + sizeof(OceanParamsHeaderGpu) + static_cast<size_t>(_skirtSlot) * sizeof(OceanSlotGpu), &slot, sizeof(slot));
		}
		std::memcpy(bytes, &header, sizeof(header));
		_uploads.UploadBuffer(_paramsBuffer, 0, Span<const std::byte>{ bytes, sizeof(bytes) });
	}

	void OceanFeature::AddPasses(RenderGraph& graph, const uint64_t frameIndex, const double timeSeconds)
	{
		if (!_enabled || _instances.empty())
		{
			return;
		}
		// 2 つ目以降のグラフ(複数ペイン)は、そのビューの forward 入力(シーンコピー/near)でヘッダだけ
		// 上書きする。upload はグラフの Compile 直前に flush されるので、先行グラフの描画の後に GPU へ届く。
		if (!_passGate.Begin(frameIndex))
		{
			UploadParams();
			return;
		}

		// ---- 1. FFT シミュレーション(3 カスケードの displacement / derivs + foam クリップマップを更新)----
		_simulation->AddPasses(graph, timeSeconds, _cameraHint.GetX(), _cameraHint.GetZ());

		// ---- 2. 設定 + スロット表 ----
		UploadParams();

		// ---- 3. 全 active ノードの頂点生成(毎フレーム)----
		// mip 補正: メッシュは常に 256 quad/辺なので、カスケード c の読む mip は
		// lod + log2(頂点間隔(lod0) / texel_c)。texel_c = L_c / N。最終 mip は 2×2。
		const float spacingLod0{ _simulation->Settings().spectrum.patchLength / static_cast<float>(kNodeQuadsPerSide) };
		float invPatch[OceanSimulation::kCascadeCount]{};
		float mipBias[OceanSimulation::kCascadeCount]{};
		float maxMipC[OceanSimulation::kCascadeCount]{};
		for (uint32_t c = 0; c < OceanSimulation::kCascadeCount; ++c)
		{
			const float patch{ _simulation->CascadePatchLength(c) };
			const uint32_t nc{ _simulation->CascadeResolution(c) }; // カスケード別 N(うねりは N/4)
			invPatch[c] = 1.0f / patch;
			mipBias[c] = std::log2(spacingLod0 * static_cast<float>(nc) / patch);
			maxMipC[c] = static_cast<float>(OceanSimulation::MipCountForResolution(nc) - 1);
		}

		// 連続 LOD の距離基準(全ノード共通): m(d) = log2(d / (lod0Size × lodDistanceScale))。
		// 1 バッファぶんの頂点生成パスを積む(ノード/スカート共用)。
		const auto addVertexGenPass{ [&](const rhi::BufferHandle dstBuffer, oceangen::gOceanVertexGenCB constants) {
			constants.invPatch0 = invPatch[0];
			constants.invPatch1 = invPatch[1];
			constants.invPatch2 = invPatch[2];
			constants.invPatch3 = invPatch[3];
			constants.mipBias0 = mipBias[0];
			constants.mipBias1 = mipBias[1];
			constants.mipBias2 = mipBias[2];
			constants.mipBias3 = mipBias[3];
			constants.maxMip0 = maxMipC[0];
			constants.maxMip1 = maxMipC[1];
			constants.maxMip2 = maxMipC[2];
			constants.maxMip3 = maxMipC[3];
			// 終端状態は SrvNonPixel|SrvPixel: VisBuffer リゾルブ/forward PS が bindless で頂点を pull する。
			const RGBufferHandle dst{ graph.ImportBuffer(u8"OceanNodeVertices", dstBuffer,
				_device.GetBufferDesc(dstBuffer), rhi::PipelineAccess::Undefined,
				rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel) };
			struct OceanVertexGenData final
			{
				RGTextureSRV displacement[OceanSimulation::kCascadeCount]{};
				RGTextureSRV derivs[OceanSimulation::kCascadeCount]{};
				RGTextureSRV foam{};
				RGBufferWriteAccess dst{};
			};
			rhi::Device* const device{ &_device };
			const rhi::PipelineHandle pipeline{ _vertexGenPipeline };
			(void)graph.AddComputePass<OceanVertexGenData>(u8"OceanVertexGen",
				[&](ComputePassBuilder& builder, OceanVertexGenData& data)
				{
					// 出力テクスチャは複合 SRV 状態で読む = このグラフ内で後続のリゾルブ PS が bindless で
					// 読んでも状態が合う(foam は CS では使わないが、PS 読みの状態遷移のための宣言)。
					for (uint32_t c = 0; c < OceanSimulation::kCascadeCount; ++c)
					{
						data.displacement[c] = builder.Read(graph.CreateSRV(_simulation->DisplacementHandle(c)), OceanSimulation::kOutputSteadyAccess);
						data.derivs[c] = builder.Read(graph.CreateSRV(_simulation->DerivsHandle(c)), OceanSimulation::kOutputSteadyAccess);
					}
					data.foam = builder.Read(graph.CreateSRV(_simulation->FoamHandle()), OceanSimulation::kOutputSteadyAccess);
					data.dst = builder.Write(dst, rhi::PipelineAccess::UavCompute);
				},
				[device, pipeline, constants](const RenderGraphRegistry& registry, const OceanVertexGenData& data,
					rhi::CommandContext& commandContext) mutable
				{
					constants.displacementSrv0 = registry.GetSrvIndex(data.displacement[0]);
					constants.displacementSrv1 = registry.GetSrvIndex(data.displacement[1]);
					constants.displacementSrv2 = registry.GetSrvIndex(data.displacement[2]);
					constants.displacementSrv3 = registry.GetSrvIndex(data.displacement[3]);
					constants.derivsSrv0 = registry.GetSrvIndex(data.derivs[0]);
					constants.derivsSrv1 = registry.GetSrvIndex(data.derivs[1]);
					constants.derivsSrv2 = registry.GetSrvIndex(data.derivs[2]);
					constants.derivsSrv3 = registry.GetSrvIndex(data.derivs[3]);
					constants.foamSrv = registry.GetSrvIndex(data.foam);
					constants.dstUav = registry.GetUavIndex(data.dst);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch(constants.patchesPerSide * constants.patchesPerSide, 1, 1);
				});
		} };

		const uint32_t parity{ static_cast<uint32_t>(frameIndex & 1u) };
		// ---- GPU 予算(Ocean.md §5): 通常時に全 126 ノードを毎フレーム再生成すると 1,070 万頂点 / 163MiB 書き込みになる。
		//      (a) 視錐台カリング: 登録された view(今+前フレームの union)のどれにも入らないノードは生成しない
		//          (cut はカメラ周囲 360° なので通常 6〜7 割が画面外)。錐台未登録のフレームは全生成(互換)。
		//      (b) 遠景の間引き: LOD ≥ kFarUpdateLod は品質に応じて 2/4 フレームに 1 回(位相をノードでずらす)。
		//      いずれも初回(未書き込み)は必ず生成する。生成しないノードは前フレームの VB のまま(静止扱い)。 ----
		const bool regenerateAll{ _regenerateAllNodes };
		_regenerateAllNodes = false;
		const bool useFrustums{ !regenerateAll && (!_frustumsCurrent.empty() || !_frustumsPrevious.empty()) };
		const uint32_t farInterval{ _quality >= 2 ? 1u : (_quality == 1 ? 2u : 4u) };
		const float heightBound{ _simulation->HeightBound() };
		const float horizontalBound{ _simulation->HorizontalBound() };
		_generatedNodeCount = 0;
		const auto visibleInAnyFrustum{ [&](const Vector3f& center, const Vector3f& halfExtent) {
			for (const Frustum& f : _frustumsCurrent)
			{
				if (f.Intersects(center, halfExtent)) { return true; }
			}
			for (const Frustum& f : _frustumsPrevious)
			{
				if (f.Intersects(center, halfExtent)) { return true; }
			}
			return false;
		} };
		for (const OceanInstance& instance : _instances)
		{
			const OceanCutParams params{ CutParams(instance) };
			const float lodScale{ params.lodDistanceScale };
			const float oceanY{ instance.transform.GetColumn(3).GetY() };
			for (const OceanActiveNode& node : instance.active)
			{
				VertexSlot& slot{ _slots[node.slot] };
				const float size{ OceanNodeSize(params, node.key.lod) };
				const float originX{ static_cast<float>(node.key.gridX) * size };
				const float originZ{ static_cast<float>(node.key.gridZ) * size };
				const bool neverWritten{ slot.lastWrittenFrame < 0 };
				if (!neverWritten)
				{
					if (useFrustums)
					{
						const Vector3f center{ originX + size * 0.5f, oceanY, originZ + size * 0.5f };
						const Vector3f halfExtent{ size * 0.5f + horizontalBound, heightBound, size * 0.5f + horizontalBound };
						if (!visibleInAnyFrustum(center, halfExtent))
						{
							continue;
						}
					}
					if (!regenerateAll && node.key.lod >= kFarUpdateLod && farInterval > 1)
					{
						const uint64_t phase{ static_cast<uint64_t>(node.key.gridX * 3 + node.key.gridZ * 7) };
						if (((frameIndex + phase) % farInterval) != 0)
						{
							continue;
						}
					}
				}
				++_generatedNodeCount;

				// velocity(TAA): 近景ノードは VB を ping-pong し、前フレーム側を velocity MS へ渡す
				// (スキンの prev VB と同機構)。前フレームを書いていなければ prev 無し = 静的扱い。
				const bool hasVelocity{ slot.buffer[1].IsValid() && node.key.lod <= kVelocityLodMax };
				const uint32_t current{ hasVelocity ? parity : 0u };
				if (hasVelocity)
				{
					_meshFeature.SetVertexBufferOverride(node.mesh, slot.srv[current], node.boundsLocal); // nullptr は bounds 解除になる
					const bool prevValid{ slot.lastWrittenFrame == static_cast<int64_t>(frameIndex) - 1 };
					_meshFeature.SetVertexBufferOverridePrev(node.mesh, prevValid ? slot.srv[current ^ 1u] : 0u);
				}
				slot.lastWrittenFrame = static_cast<int64_t>(frameIndex);

				oceangen::gOceanVertexGenCB constants{};
				constants.edgeLodDelta = node.edgeLodDelta;
				constants.lod = node.key.lod;
				constants.spacing = size / static_cast<float>(kNodeQuadsPerSide);
				constants.patchesPerSide = kNodePatchesPerSide;
				constants.lastVertex = kNodeQuadsPerSide;
				constants.originX = originX;
				constants.originZ = originZ;
				constants.cameraLocalX = _cameraHint.GetX() - originX;
				constants.cameraLocalY = _cameraHint.GetY() - oceanY;
				constants.cameraLocalZ = _cameraHint.GetZ() - originZ;
				constants.invMorphBase = 1.0f / (params.lod0SizeMeters * lodScale);
				constants.quantBias = Vector3f{ node.quantBias[0], node.quantBias[1], node.quantBias[2] };
				constants.quantStep = node.quantStep;
				addVertexGenPass(slot.buffer[current], constants);
			}

			// 水平線スカート(mip 最終段 ≈ 平坦。morph 無効 = invMorphBase 0)。遠景と同じ間隔で間引く。
			const bool skirtDue{ _skirtWrittenFrame < 0 || regenerateAll || (frameIndex % farInterval) == 0 };
			if (_skirtSlot < _slots.size() && skirtDue)
			{
				_skirtWrittenFrame = static_cast<int64_t>(frameIndex);
				const float skirtSize{ _simulation->Settings().spectrum.patchLength * kSkirtSizeFactor };
				oceangen::gOceanVertexGenCB constants{};
				constants.edgeLodDelta = 0;
				constants.lod = kSkirtVertexGenLod;
				constants.spacing = skirtSize / static_cast<float>(kSkirtQuadsPerSide);
				constants.patchesPerSide = kSkirtPatchesPerSide;
				constants.lastVertex = kSkirtQuadsPerSide;
				constants.originX = _skirtOriginX;
				constants.originZ = _skirtOriginZ;
				constants.invMorphBase = 0.0f;
				constants.quantBias = Vector3f{ _skirtQuantBias[0], _skirtQuantBias[1], _skirtQuantBias[2] };
				constants.quantStep = _skirtQuantStep;
				addVertexGenPass(_slots[_skirtSlot].buffer[0], constants);
			}
		}
	}
}
