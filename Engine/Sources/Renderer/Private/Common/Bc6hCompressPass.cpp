#include "Bc6hCompressPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <array>

// パス定数(b2)の生成ミラー。
#include <Passes/Bc6hCompress.CsBc6hCompress.g.h>
#include <cstdint>

namespace zen
{
	namespace bc6hgen = generated::targets::windows_dx12;

	namespace
	{
		[[nodiscard]] constexpr uint64_t AlignUp(const uint64_t value, const uint64_t alignment)
		{
			return (value + alignment - 1) & ~(alignment - 1);
		}
	}

	Bc6hCompressPass::Bc6hCompressPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.Bc6hCompress", "CsBc6hCompress");
		desc.debugName = u8"Bc6hCompressPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	Bc6hCompressPass::~Bc6hCompressPass()
	{
	}

	RGTextureHandle Bc6hCompressPass::AddCubeCompressPasses(RenderGraph& graph, const RGTextureHandle srcCube,
		const rhi::TextureHandle dstCube, const uint32_t cubeSize, const uint32_t numMips, const bool highQuality)
	{
		ZEN_EXPECTS((cubeSize >> (numMips - 1)) >= 4); // 全 mip が 4×4 ブロック以上(BC の粒度)
		ZEN_EXPECTS((cubeSize & 3) == 0);

		// 中身は全 mip/face を書き換えるので現在状態は不問(Undefined)。以後はサンプル専用。
		const RGTextureHandle dst{ graph.ImportTexture(u8"Bc6hTargetCube", dstCube,
			_device.GetTextureDesc(dstCube), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };

		// mip 毎のステージング(圧縮 → CopyTextureToBuffer の書き込み先)。最終転送は 1 パスに
		// まとめて dst の全 mip 遷移を一括にする(mip 毎の離れたパスで書くと split barrier 化される)。
		static constexpr uint32_t kMaxMips{ 8 };
		ZEN_EXPECTS(numMips <= kMaxMips);
		RGBufferHandle stagings[kMaxMips]{};
		uint64_t faceSlots[kMaxMips]{};

		for (uint32_t mip{ 0 }; mip < numMips; ++mip)
		{
			const uint32_t mipSize{ cubeSize >> mip };
			const uint32_t blocksPerSide{ mipSize / 4 };

			// 1 ブロック = 1 texel の uint4 テクスチャ(6 面ぶんの配列)。
			rhi::TextureDesc blocksDesc{};
			blocksDesc.width = blocksPerSide;
			blocksDesc.height = blocksPerSide;
			blocksDesc.depthOrArraySize = 6;
			blocksDesc.format = rhi::TextureFormat::R32G32B32A32_Uint;
			// ShaderResource は RG の読み取り宣言(ビュー必須)のため(コピー元として読むだけだが、
			// SRV ビューの実体化が usage を要求する)。
			blocksDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource
				| rhi::TextureUsage::ShaderResource;
			const RGTextureHandle blocks{ graph.CreateTexture(u8"Bc6hBlocks", blocksDesc) };

			// ---- 圧縮 CS: 6 面を Z で一括(1 スレッド = 1 ブロック)。 ----
			struct CompressPassData
			{
				RGTextureSRV source{};
				RGTextureUAV blocks{};
			};
			(void)graph.AddComputePass<CompressPassData>(u8"Bc6hCompress",
				[&](ComputePassBuilder& builder, CompressPassData& data)
				{
					// キューブの単一 mip を Texture2DArray として読む(圧縮はサンプリング不要 = Load)。
					data.source = builder.Read(graph.CreateSRV(srcCube,
						RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip)),
						rhi::TextureViewColorSpace::Default, rhi::TextureViewDimension::Texture2DArray));
					data.blocks = builder.Write(graph.CreateUAV(blocks));
				},
				[device = &_device, pipeline = _pipeline, blocksPerSide, highQuality](
					const RenderGraphRegistry& registry, const CompressPassData& data, rhi::CommandContext& ctx)
				{
					bc6hgen::gBc6hCompressCB constants{};
					constants.sourceSrv = registry.GetSrvIndex(data.source);
					constants.blocksUav = registry.GetUavIndex(data.blocks);
					constants.blocksPerSide = blocksPerSide;
					constants.encodeP2 = highQuality ? 1u : 0u;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch((blocksPerSide + 7) / 8, (blocksPerSide + 7) / 8, 6);
				});

			// ---- ブロック → ステージング(mip 毎)。フットプリントは GetTextureUploadLayout 規約
			//      (行ピッチ 256 アライン)で BC6H mip と一致。面スロットはテクスチャデータ配置の 512 アライン。 ----
			const uint64_t rowPitch{ AlignUp(static_cast<uint64_t>(blocksPerSide) * 16, 256) };
			const uint64_t faceSlotBytes{ AlignUp(rowPitch * blocksPerSide, 512) };
			faceSlots[mip] = faceSlotBytes;
			rhi::BufferDesc stagingDesc{};
			stagingDesc.sizeInBytes = faceSlotBytes * 6;
			stagingDesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
			stagingDesc.memory = rhi::MemoryAccess::GpuOnly;
			stagings[mip] = graph.CreateBuffer(u8"Bc6hStaging", stagingDesc);

			struct BlocksToStagingData
			{
				RGTextureSRV blocks{};
				RGBufferWriteAccess staging{};
			};
			(void)graph.AddComputePass<BlocksToStagingData>(u8"Bc6hBlocksToStaging",
				[&](ComputePassBuilder& builder, BlocksToStagingData& data)
				{
					data.blocks = builder.Read(graph.CreateSRV(blocks), rhi::PipelineAccess::CopySrc);
					data.staging = builder.Write(stagings[mip], rhi::PipelineAccess::CopyDst);
				},
				[faceSlotBytes, blocks](
					const RenderGraphRegistry& registry, const BlocksToStagingData& data, rhi::CommandContext& ctx)
				{
					for (uint32_t face{ 0 }; face < 6; ++face)
					{
						ctx.CopyTextureToBuffer(registry.GetBuffer(data.staging), face * faceSlotBytes,
							registry.GetTexture(blocks), 0, face);
					}
				});
		}

		// ---- ステージング → BC6H(全 mip×face を **単一パス**で転送)。dst の全 mip 遷移が 1 か所に
		//      まとまる = mip 毎の離れたパスによる split barrier 化を構造的に避ける。 ----
		struct StagingToBc6hData
		{
			RGBufferReadAccess stagings[kMaxMips]{};
			RGTextureSRV dstViews[kMaxMips]{}; // 非シェーダ書き込み(CopyDst)の追跡用ビュー(mip 毎)
		};
		(void)graph.AddComputePass<StagingToBc6hData>(u8"Bc6hStagingToTarget",
			[&](ComputePassBuilder& builder, StagingToBc6hData& data)
			{
				for (uint32_t mip{ 0 }; mip < numMips; ++mip)
				{
					data.stagings[mip] = builder.Read(stagings[mip], rhi::PipelineAccess::CopySrc);
					data.dstViews[mip] = builder.Write(graph.CreateSRV(dst,
						RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))), rhi::PipelineAccess::CopyDst);
				}
			},
			[dstCube, numMips, faceSlots = std::array<uint64_t, kMaxMips>{
				faceSlots[0], faceSlots[1], faceSlots[2], faceSlots[3],
				faceSlots[4], faceSlots[5], faceSlots[6], faceSlots[7] }](
				const RenderGraphRegistry& registry, const StagingToBc6hData& data, rhi::CommandContext& ctx)
			{
				for (uint32_t mip{ 0 }; mip < numMips; ++mip)
				{
					for (uint32_t face{ 0 }; face < 6; ++face)
					{
						ctx.CopyBufferToTexture(dstCube, mip, face,
							registry.GetBuffer(data.stagings[mip]), face * faceSlots[mip]);
					}
				}
			});

		return dst;
	}
}
