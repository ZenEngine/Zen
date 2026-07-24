#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include "MeshVertexPack.h" // ComputeMeshVertexQuantization / WriteMeshVertexHeader(dst ヘッダ確定)
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>

#include <Passes/Skinning.CsSkinning.g.h>
#include <cstdint>
#include <cstddef>
#include <utility>

namespace zen
{
	namespace skinninggen = generated::targets::windows_dx12;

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

		// 量子化範囲超過の診断カウンタ(uint 1 個)。読み戻しは将来(まずはキャプチャで見える形に)。
		rhi::BufferDesc counterDesc{};
		counterDesc.sizeInBytes = sizeof(uint32_t);
		counterDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		counterDesc.memory = rhi::MemoryAccess::GpuOnly;
		counterDesc.debugName = u8"SkinningOverflowCounter";
		_overflowCounter = _device.CreateBuffer(counterDesc);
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
	}

	void SkinningFeature::ReleaseBuffers(SkinnedInstance& instance)
	{
		for (rhi::BufferHandle& buffer : instance.skinnedVb)
		{
			if (buffer.IsValid())
			{
				_device.DestroyBuffer(buffer); // RHI 遅延破棄=インフライト安全
				buffer = {};
			}
		}
	}

	SkinningHandle SkinningFeature::Acquire(const SkinnedMeshRenderResource* source)
	{
		ZEN_EXPECTS(source != nullptr && source->IsValid());

		SkinnedInstance instance{};
		instance.source = source;
		instance.vertexCount = 0;
		// 頂点数はソース VB のサイズから逆算(32B ヘッダ+16B×N)。
		const uint64_t vertexBytes{ _device.GetBufferDesc(source->Base().VertexBuffer()).sizeInBytes };
		ZEN_EXPECTS(vertexBytes > kPackedMeshVertexHeaderBytes);
		instance.vertexCount =
			static_cast<uint32_t>((vertexBytes - kPackedMeshVertexHeaderBytes) / kPackedMeshVertexStride);
		instance.jointCount = source->SkinJointCount();
		instance.paletteOffset = _paletteHighWater;
		_paletteHighWater += instance.jointCount;

		// dst 量子化 = cook の quantBounds(全クリップ sweep 済み)から 1 回だけ確定(以後不変)。
		const float boundsMin[3]{ source->QuantBoundsMin().GetX(), source->QuantBoundsMin().GetY(), source->QuantBoundsMin().GetZ() };
		const float boundsMax[3]{ source->QuantBoundsMax().GetX(), source->QuantBoundsMax().GetY(), source->QuantBoundsMax().GetZ() };
		const MeshVertexQuantization quant{ ComputeMeshVertexQuantization(boundsMin, boundsMax) };
		instance.quantBias[0] = quant.bias[0];
		instance.quantBias[1] = quant.bias[1];
		instance.quantBias[2] = quant.bias[2];
		instance.quantStep = quant.step;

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
		for (uint32_t joint = 0; joint < stored.jointCount; ++joint)
		{
			_palettes.Set(stored.paletteOffset + joint, identity);
		}
		return handle;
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
	}

	void SkinningFeature::BeginFrame(const uint64_t frameIndex)
	{
		// フレームに 1 回だけ flip(初回=Acquire 直後は cur を据え置き、prev 未確定のまま)。
		if (_lastBeginFrame == frameIndex)
		{
			return;
		}
		_lastBeginFrame = frameIndex;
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
			skinninggen::gSkinningCB constants{};
			constants.srcVertexSrv = _device.GetSrvIndex(instance.source->Base().VertexBuffer());
			constants.weightsSrv = _device.GetSrvIndex(instance.source->WeightBuffer());
			constants.paletteSrv = _palettes.Srv();
			constants.paletteOffset = instance.paletteOffset;
			constants.vertexCount = instance.vertexCount;
			constants.dstBias = Vector3f{ instance.quantBias[0], instance.quantBias[1], instance.quantBias[2] };
			constants.dstStep = instance.quantStep;

			rhi::Device* const device{ &_device };
			const rhi::PipelineHandle pipeline{ _pipeline };
			const uint32_t vertexCount{ instance.vertexCount };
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
}
