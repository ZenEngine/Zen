#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <ZnMeshCook/MeshVertexPack.h> // ComputeMeshVertexQuantization / WriteMeshVertexHeader(dst ヘッダ確定)
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <algorithm>
#include <cstring>
#include <vector>

#include <Passes/Skinning.CsSkinning.g.h>

namespace zen
{
	namespace skinninggen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSkinning, Info, All);
	}

	SkinningFeature::SkinningFeature(
		rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _uploads{ uploads }
		, _palettes{ device, u8"SkinningPalettes" }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.Skinning", "CsSkinning");
		desc.debugName = u8"SkinningPipeline";
		_pipeline = psoCache.GetOrCreate(desc);

		// 量子化範囲超過の診断カウンタ(uint 1 個)。毎フレーム readback リングへ読み戻して
		// クリアし、BeginFrame の poll が検出時に警告する(黙って clamp しない)。
		rhi::BufferDesc counterDesc{};
		counterDesc.sizeInBytes = sizeof(uint32_t);
		counterDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource
			| rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
		counterDesc.memory = rhi::MemoryAccess::GpuOnly;
		counterDesc.debugName = u8"SkinningOverflowCounter";
		_overflowCounter = _device.CreateBuffer(counterDesc);

		// readback リング(4B × MaxFramesInFlight。スロット = frameIndex % N。PickingPass と同じ規約)。
		rhi::BufferDesc readbackDesc{};
		readbackDesc.sizeInBytes = sizeof(uint32_t) * rhi::MaxFramesInFlight;
		readbackDesc.usage = rhi::BufferUsage::CopyDst;
		readbackDesc.memory = rhi::MemoryAccess::Readback;
		readbackDesc.debugName = u8"SkinningOverflowReadback";
		_overflowReadback = _device.CreateBuffer(readbackDesc);

		// counter クリア用のゼロ定数(FillBuffer が RHI に無いためコピー元で代用)。
		rhi::BufferDesc zeroDesc{};
		zeroDesc.sizeInBytes = sizeof(uint32_t);
		zeroDesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
		zeroDesc.memory = rhi::MemoryAccess::GpuOnly;
		zeroDesc.debugName = u8"SkinningOverflowZero";
		_overflowZero = _device.CreateBuffer(zeroDesc);
		const uint32_t zero{ 0 };
		_uploads.UploadBuffer(_overflowZero, 0,
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(&zero), sizeof(zero) });
	}

	SkinningFeature::~SkinningFeature()
	{
		for (SkinnedInstance& instance : _instances)
		{
			ReleaseBuffers(instance);
		}
		if (_overflowCounter.IsValid())
		{
			_device.DestroyBuffer(_overflowCounter);
		}
		if (_overflowReadback.IsValid())
		{
			_device.DestroyBuffer(_overflowReadback);
		}
		if (_overflowZero.IsValid())
		{
			_device.DestroyBuffer(_overflowZero);
		}
	}

	void SkinningFeature::ReleaseBuffers(SkinnedInstance& instance)
	{
		if (instance.rayTracingBlas.IsValid())
		{
			_device.DestroyAccelStruct(instance.rayTracingBlas); // RHI 遅延破棄=インフライト安全
			instance.rayTracingBlas = {};
			instance.rayTracingBlasBuilt = false;
		}
		for (rhi::BufferHandle& buffer : instance.skinnedVb)
		{
			if (buffer.IsValid())
			{
				_device.DestroyBuffer(buffer); // RHI 遅延破棄=インフライト安全
				buffer = {};
			}
		}
	}

	namespace
	{
		// ソース VB のサイズから頂点数を逆算(32B ヘッダ+16B×N)。
		[[nodiscard]] uint32_t VertexCountOfBuffer(rhi::Device& device, const rhi::BufferHandle buffer)
		{
			const uint64_t vertexBytes{ device.GetBufferDesc(buffer).sizeInBytes };
			ZEN_EXPECTS(vertexBytes > kPackedMeshVertexHeaderBytes);
			return static_cast<uint32_t>((vertexBytes - kPackedMeshVertexHeaderBytes) / kPackedMeshVertexStride);
		}
	}

	SkinningHandle SkinningFeature::Acquire(const SkinnedMeshRenderResource* source)
	{
		ZEN_EXPECTS(source != nullptr && source->IsValid());

		SkinnedInstance instance{};
		instance.source = source;
		// バッファ容量 = 全 LOD の最大頂点数(切替でスキン済み VB を再確保しない。SkinnedMeshLod.md)。
		// 起点 LOD は 0(最詳細)。
		instance.lodVertexCount = VertexCountOfBuffer(_device, source->Base().VertexBuffer());
		instance.vertexCount = instance.lodVertexCount;
		for (uint32_t lod = 1; lod < source->LodCount(); ++lod)
		{
			instance.vertexCount = (std::max)(instance.vertexCount,
				VertexCountOfBuffer(_device, source->LodBase(lod).VertexBuffer()));
		}
		instance.lodIndex = 0;
		instance.jointCount = source->SkinJointCount();
		instance.paletteCapacity = source->MaxSkinJointCount();
		instance.paletteOffset = _paletteHighWater;
		_paletteHighWater += instance.paletteCapacity;

		// dst 量子化 = cook の quantBounds(全クリップ sweep 済み)から 1 回だけ確定(以後不変)。
		const float boundsMin[3]{ source->QuantBoundsMin().GetX(), source->QuantBoundsMin().GetY(), source->QuantBoundsMin().GetZ() };
		const float boundsMax[3]{ source->QuantBoundsMax().GetX(), source->QuantBoundsMax().GetY(), source->QuantBoundsMax().GetZ() };
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
		for (int slot = 0; slot < 2; ++slot)
		{
			instance.quantBias[slot][0] = quant.bias[0];
			instance.quantBias[slot][1] = quant.bias[1];
			instance.quantBias[slot][2] = quant.bias[2];
			instance.quantStep[slot] = quant.step;
		}

		std::byte header[kPackedMeshVertexHeaderBytes]{};
		WriteMeshVertexHeader(header, quant);
		for (int slot = 0; slot < 2; ++slot)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = kPackedMeshVertexHeaderBytes
				+ static_cast<uint64_t>(instance.vertexCount) * kPackedMeshVertexStride;
			desc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess
				| rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = slot == 0 ? u8"SkinnedVertices(A)" : u8"SkinnedVertices(B)";
			instance.skinnedVb[slot] = _device.CreateBuffer(desc);
			// ヘッダ 32B は CPU が 1 回だけ書く(CS は触らない契約)。
			_uploads.UploadBuffer(instance.skinnedVb[slot], 0, Span<const std::byte>{ header, sizeof(header) });
		}

		const SkinningHandle handle{ _instances.emplace(std::move(instance)) };

		// palette を identity で初期化(SetPalette 前でも破綻しない=バインドポーズではなく
		// 「変形なし」。バインドポーズ相当は M2 の attachment が bind palette を毎フレーム供給する)。
		const SkinnedInstance& stored{ *_instances.get(handle) };
		SkinningPaletteRecord identity{};
		identity.rows[0] = 1.0f;
		identity.rows[5] = 1.0f;
		identity.rows[10] = 1.0f;
		// 区画全体(全 LOD の最大 joint 数)を identity で初期化 — どの LOD へ切り替えても
		// SetPalette 前の 1 フレームが「変形なし」で破綻しない。
		for (uint32_t joint = 0; joint < stored.paletteCapacity; ++joint)
		{
			_palettes.Set(stored.paletteOffset + joint, identity);
		}
		return handle;
	}

	void SkinningFeature::SetLod(const SkinningHandle handle, const uint32_t lodIndex)
	{
		SkinnedInstance* instance{ _instances.get(handle) };
		if (instance == nullptr || instance->source == nullptr)
		{
			return;
		}
		const uint32_t clamped{ lodIndex < instance->source->LodCount()
			? lodIndex : instance->source->LodCount() - 1 };
		if (clamped == instance->lodIndex)
		{
			return;
		}
		instance->lodIndex = clamped;
		instance->jointCount =
			static_cast<uint32_t>(instance->source->LodSkinJointPathHashes(clamped).size());
		instance->lodVertexCount =
			VertexCountOfBuffer(_device, instance->source->LodBase(clamped).VertexBuffer());
		ZEN_EXPECTS(instance->jointCount <= instance->paletteCapacity);
		ZEN_EXPECTS(instance->lodVertexCount <= instance->vertexCount);
		// prev バッファは別 LOD の頂点=velocity が壊れるため、切替フレームは prev=cur(velocity ゼロ)。
		instance->firstFrame = true;
		instance->paletteValid = false; // binder が同フレーム内に新 LOD の palette を積み直す契約
	}

	void SkinningFeature::Release(const SkinningHandle handle)
	{
		if (SkinnedInstance* instance{ _instances.get(handle) })
		{
			ReleaseBuffers(*instance);
			_instances.erase(handle);
			// paletteOffset の区画は再利用しない(bump。キャラ数規模で問題になったら圧縮を入れる)。
		}
	}

	void SkinningFeature::SetPalette(const SkinningHandle handle, const Span<const SkinningPaletteRecord> palette)
	{
		SkinnedInstance* instance{ _instances.get(handle) };
		if (instance == nullptr)
		{
			return;
		}
		ZEN_EXPECTS(palette.size() == instance->jointCount);
		for (uint32_t joint = 0; joint < instance->jointCount; ++joint)
		{
			_palettes.Set(instance->paletteOffset + joint, palette[joint]);
		}
		instance->paletteValid = true;
		instance->palettePosed = true;
	}

	void SkinningFeature::ClearPalette(const SkinningHandle handle)
	{
		SkinnedInstance* instance{ _instances.get(handle) };
		if (instance == nullptr || !instance->palettePosed)
		{
			return;
		}
		SkinningPaletteRecord identity{};
		identity.rows[0] = 1.0f;
		identity.rows[5] = 1.0f;
		identity.rows[10] = 1.0f;
		for (uint32_t joint = 0; joint < instance->paletteCapacity; ++joint)
		{
			_palettes.Set(instance->paletteOffset + joint, identity);
		}
		instance->paletteValid = true;
		instance->palettePosed = false;
	}

	void SkinningFeature::SetFrameBounds(const SkinningHandle handle,
		const Vector3f& centerLocal, const float radiusLocal)
	{
		SkinnedInstance* instance{ _instances.get(handle) };
		if (instance == nullptr || !(radiusLocal > 0.0f))
		{
			return;
		}
		const float boundsMin[3]{ centerLocal.GetX() - radiusLocal, centerLocal.GetY() - radiusLocal,
			centerLocal.GetZ() - radiusLocal };
		const float boundsMax[3]{ centerLocal.GetX() + radiusLocal, centerLocal.GetY() + radiusLocal,
			centerLocal.GetZ() + radiusLocal };
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
		const uint8_t cur{ instance->curIndex };
		if (instance->quantBias[cur][0] == quant.bias[0] && instance->quantBias[cur][1] == quant.bias[1]
			&& instance->quantBias[cur][2] == quant.bias[2] && instance->quantStep[cur] == quant.step)
		{
			return; // 窓が同一(静止シーン)= ヘッダ再アップロード不要
		}
		instance->quantBias[cur][0] = quant.bias[0];
		instance->quantBias[cur][1] = quant.bias[1];
		instance->quantBias[cur][2] = quant.bias[2];
		instance->quantStep[cur] = quant.step;
		std::byte header[kPackedMeshVertexHeaderBytes]{};
		WriteMeshVertexHeader(header, quant);
		// 同一 Graphics キューへの FIFO submit(Flush は描画より前)なので、前フレームの読みと
		// 競合しない(cur は今フレームの CS が書き直すスロット)。
		_uploads.UploadBuffer(instance->skinnedVb[cur], 0, Span<const std::byte>{ header, sizeof(header) });
	}

	void SkinningFeature::BeginFrame(const uint64_t frameIndex)
	{
		// フレームに 1 回だけ flip(初回=Acquire 直後は cur を据え置き、prev 未確定のまま)。
		if (_lastBeginFrame == frameIndex)
		{
			return;
		}
		_lastBeginFrame = frameIndex;

		// overflow readback の poll(提出から MaxFramesInFlight 経過 = GPU 完了済み。PickingPass と
		// 同じ根拠)。量子化範囲超過は Skinning.slang が clamp+カウントする — 黙って壊れた見た目に
		// しないため、ここで検出して警告する(継続中はスパムしないエッジトリガ)。
		if (const void* mapped{ _device.GetMappedAddress(_overflowReadback) })
		{
			for (uint32_t slotIndex = 0; slotIndex < rhi::MaxFramesInFlight; ++slotIndex)
			{
				OverflowSlot& slot{ _overflowSlots[slotIndex] };
				if (!slot.armed || frameIndex < slot.frameIndex + rhi::MaxFramesInFlight)
				{
					continue;
				}
				slot.armed = false;
				uint32_t count{ 0 };
				std::memcpy(&count, static_cast<const uint8_t*>(mapped) + slotIndex * sizeof(uint32_t),
					sizeof(count));
				if (count > 0 && _lastOverflowCount == 0)
				{
					ZEN_LOG(LogSkinning, Warning,
						u8"スキニング量子化範囲超過: {Count} 頂点を clamp した(dst 量子化窓がポーズを"
						u8"包んでいない — SetFrameBounds の境界供給を確認)",
						static_cast<uint64_t>(count));
				}
				_lastOverflowCount = count;
			}
		}
		for (SkinnedInstance& instance : _instances)
		{
			if (!instance.firstFrame)
			{
				instance.curIndex ^= 1;
			}
		}
	}

	void SkinningFeature::AddPasses(RenderGraph& graph, const uint64_t frameIndex)
	{
		// フレームグローバル契約: 最初のグラフだけが dispatch(ヘッダのクラスコメント参照)。
		if (_instances.empty() || _lastPassFrame == frameIndex)
		{
			return;
		}
		_lastPassFrame = frameIndex;

		_palettes.Flush(graph);

		const RGBufferHandle overflow{ graph.ImportBuffer(u8"SkinningOverflow", _overflowCounter,
			_device.GetBufferDesc(_overflowCounter), rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::UavCompute) };

		// overflow counter のクリア(dispatch より前)。GpuOnly バッファは生成時に 0 保証が無いので、
		// 「dispatch → 読み戻し → クリア」だと初回の読み戻しが未初期化値(偽の警告)になる。
		// 毎フレーム先にゼロ定数をコピーしておけば初回も含めて読み戻しは今フレームの加算分だけになる。
		{
			struct OverflowClearData final
			{
				RGBufferWriteAccess dst{};
			};
			(void)graph.AddComputePass<OverflowClearData>(u8"SkinningOverflowClear",
				[&](ComputePassBuilder& builder, OverflowClearData& data)
				{
					data.dst = builder.Write(overflow, rhi::PipelineAccess::CopyDst);
					builder.SideEffect(); // 入力(ゼロ定数)はグラフ外リソース
				},
				[zero = _overflowZero](const RenderGraphRegistry& registry, const OverflowClearData& data,
					rhi::CommandContext& commandContext)
				{
					commandContext.CopyBuffer(registry.GetBuffer(data.dst), 0, zero, 0, sizeof(uint32_t));
				});
		}

		for (const SkinnedInstance& instance : _instances)
		{
			const rhi::BufferHandle target{ instance.skinnedVb[instance.curIndex] };
			// cur を UAV 書き込みで import。終端 SrvNonPixel=以後の全読みパス(カリング/ラスタ/影)は
			// bindless で宣言なしに読む(グラフ終端遷移がフレーム内の可視性を保証する)。
			const RGBufferHandle dst{ graph.ImportBuffer(u8"SkinnedVertices", target,
				_device.GetBufferDesc(target), rhi::PipelineAccess::Undefined,
				rhi::PipelineAccess::SrvNonPixel) };

			struct SkinningPassData final
			{
				RGBufferWriteAccess dst{};
				RGBufferWriteAccess overflow{};
			};
			// 現 LOD のソース頂点/ウェイトを読む(dst は共有スキン済み VB。SkinnedMeshLod.md)。
			skinninggen::gSkinningCB constants{};
			constants.srcVertexSrv = _device.GetSrvIndex(
				instance.source->LodBase(instance.lodIndex).VertexBuffer());
			constants.weightsSrv = _device.GetSrvIndex(
				instance.source->LodWeightBuffer(instance.lodIndex));
			constants.paletteSrv = _palettes.Srv();
			constants.paletteOffset = instance.paletteOffset;
			constants.vertexCount = instance.lodVertexCount;
			constants.dstBias = Vector3f{ instance.quantBias[instance.curIndex][0],
				instance.quantBias[instance.curIndex][1], instance.quantBias[instance.curIndex][2] };
			constants.dstStep = instance.quantStep[instance.curIndex];

			rhi::Device* const device{ &_device };
			const rhi::PipelineHandle pipeline{ _pipeline };
			const uint32_t vertexCount{ instance.lodVertexCount };
			(void)graph.AddComputePass<SkinningPassData>(u8"Skinning",
				[&](ComputePassBuilder& builder, SkinningPassData& data)
				{
					data.dst = builder.Write(dst, rhi::PipelineAccess::UavCompute);
					data.overflow = builder.Write(overflow, rhi::PipelineAccess::UavCompute);
				},
				[device, pipeline, constants, vertexCount](
					const RenderGraphRegistry& registry, const SkinningPassData& data, rhi::CommandContext& commandContext) mutable
				{
					constants.dstUav = registry.GetUavIndex(data.dst);
					constants.overflowUav = registry.GetUavIndex(data.overflow);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((vertexCount + 63) / 64, 1, 1);
				});
		}

		// overflow counter の読み戻し(黙って壊れない: 量子化範囲超過は CPU が検出して警告)。
		// クリアは dispatch より前(上)で済ませてあるので、ここで読む値は今フレームの dispatch 分だけ。
		{
			struct OverflowReadbackData final
			{
				RGBufferReadAccess src{};
			};
			(void)graph.AddComputePass<OverflowReadbackData>(u8"SkinningOverflowReadback",
				[&](ComputePassBuilder& builder, OverflowReadbackData& data)
				{
					data.src = builder.Read(overflow, rhi::PipelineAccess::CopySrc);
					builder.SideEffect(); // 出力(readback バッファ)はグラフ外リソース
				},
				[readback = _overflowReadback,
					slotOffset = (frameIndex % rhi::MaxFramesInFlight) * sizeof(uint32_t)](
					const RenderGraphRegistry& registry, const OverflowReadbackData& data,
					rhi::CommandContext& commandContext)
				{
					commandContext.CopyBuffer(readback, slotOffset,
						registry.GetBuffer(data.src), 0, sizeof(uint32_t));
				});

			OverflowSlot& slot{ _overflowSlots[frameIndex % rhi::MaxFramesInFlight] };
			slot.frameIndex = frameIndex;
			slot.armed = true;
		}

		// これ以降 prev(旧 cur)は書き込み済み=次フレームの BeginFrame から flip 対象になる。
		for (SkinnedInstance& instance : _instances)
		{
			instance.firstFrame = false;
		}
	}

	SkinningFeature::FrameState SkinningFeature::GetFrameState(const SkinningHandle handle) const
	{
		FrameState state{};
		const SkinnedInstance* instance{ _instances.get(handle) };
		if (instance == nullptr)
		{
			return state;
		}
		const uint32_t cur{ instance->curIndex };
		state.curSrv = _device.GetSrvIndex(instance->skinnedVb[cur]);
		// 初回は prev が未書き込み=cur を prev としても提出する(velocity ゼロ)。
		state.prevSrv = instance->firstFrame
			? state.curSrv : _device.GetSrvIndex(instance->skinnedVb[cur ^ 1]);
		return state;
	}

	SkinningFeature::RayTracingBlas SkinningFeature::AcquireRayTracingBlas(const SkinningHandle handle, const StaticMeshRenderResource& mesh)
	{
		RayTracingBlas result{};
		SkinnedInstance* instance{ _instances.get(handle) };
		if (instance == nullptr || !_device.SupportsRayTracing() || mesh.SubMeshes().empty())
		{
			return result;
		}
		const uint32_t cur{ instance->curIndex };
		const rhi::BufferHandle vertexBuffer{ instance->skinnedVb[cur] };

		// LOD 切替は頂点数・インデックスが変わる = 更新(refit)できないので作り直す。
		if (instance->rayTracingBlas.IsValid() && instance->rayTracingBlasLod != instance->lodIndex)
		{
			_device.DestroyAccelStruct(instance->rayTracingBlas);
			instance->rayTracingBlas = {};
			instance->rayTracingBlasBuilt = false;
		}
		if (!instance->rayTracingBlas.IsValid())
		{
			// スキン済み頂点はソースと同じ 16B パック(32B ヘッダ + R16G16B16A16_SNORM の位置)。submesh ごとに 1 ジオメトリ
			// (RayTracingScene の静的メッシュと同じ並び = シェーディングテーブルの GeometryIndex と一致)。
			const uint32_t indexSize{ mesh.GetIndexFormat() == rhi::IndexFormat::Uint16 ? 2u : 4u };
			std::vector<rhi::BlasTriangleGeometry> geometries{};
			geometries.reserve(mesh.SubMeshes().size());
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				rhi::BlasTriangleGeometry geometry{};
				geometry.vertexBuffer = vertexBuffer;
				geometry.vertexOffsetBytes = kPackedMeshVertexHeaderBytes + static_cast<uint64_t>(subMesh.baseVertex) * kPackedMeshVertexStride;
				geometry.vertexCount = instance->lodVertexCount - static_cast<uint32_t>(subMesh.baseVertex);
				geometry.vertexStrideBytes = kPackedMeshVertexStride;
				geometry.snorm16Positions = true;
				geometry.indexBuffer = mesh.IndexBuffer();
				geometry.indexOffsetBytes = static_cast<uint64_t>(subMesh.firstIndex) * indexSize;
				geometry.indexCount = subMesh.indexCount;
				geometry.uint16Indices = (indexSize == 2);
				geometry.opaque = false; // 不透明かどうかはインスタンス(TLAS フラグ)で決める(RayTracingScene と同じ規約)
				geometries.push_back(geometry);
			}
			instance->rayTracingBlas = _device.CreateBlas({ .geometries = geometries.data(),
				.geometryCount = static_cast<uint32_t>(geometries.size()), .allowUpdate = true, .debugName = u8"SkinnedBlas" });
			instance->rayTracingBlasLod = instance->lodIndex;
			instance->rayTracingBlasBuilt = false;
			if (!instance->rayTracingBlas.IsValid())
			{
				return result;
			}
		}

		result.blas = instance->rayTracingBlas;
		result.needsBuild = !instance->rayTracingBlasBuilt;
		instance->rayTracingBlasBuilt = true;
		result.vertexBuffer = vertexBuffer;
		// 位置のデコード p = bias + s·step を snorm 生値(s/32767)に対する変換にする(StaticMeshRenderResource::PositionDequantTransform と同じ形)。
		const float snormScale{ 32767.0f * instance->quantStep[cur] };
		result.dequantTransform = Matrix44f::FromScaleRotationTranslation(Vector3f{ snormScale, snormScale, snormScale }, Quaternion::Identity,
			Vector3f{ instance->quantBias[cur][0], instance->quantBias[cur][1], instance->quantBias[cur][2] });
		return result;
	}
}
