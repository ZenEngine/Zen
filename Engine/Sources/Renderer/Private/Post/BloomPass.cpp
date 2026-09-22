#include "BloomPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/Bloom.CsBloomDownsample.g.h>

namespace zen
{
	namespace bloomgen = generated::targets::windows_dx12;

	namespace
	{
		constexpr uint32_t kAbsoluteMaxMips{ 8 };

		struct MipLevel final
		{
			uint32_t width{ 0 };
			uint32_t height{ 0 };
		};
	}

	BloomPass::BloomPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.Bloom", entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_downsamplePipeline = makeComputePipeline("CsBloomDownsample", u8"BloomDownsamplePipeline");
		_upsamplePipeline = makeComputePipeline("CsBloomUpsample", u8"BloomUpsamplePipeline");
		_compositePipeline = makeComputePipeline("CsBloomComposite", u8"BloomCompositePipeline");
	}

	BloomPass::~BloomPass()
	{
	}

	RGTextureHandle BloomPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view,
		const BloomParams& settings)
	{
		return AddCompositePass(graph, sceneColor, AddPyramidPasses(graph, sceneColor, view, settings), view, settings);
	}

	BloomPass::Pyramid BloomPass::AddPyramidPasses(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view,
		const BloomParams& settings)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		if (width < 16 || height < 16)
		{
			return {};
		}

		// ---- ピラミッド段数(半解像度開始、最小 8px まで)。 ----
		MipLevel mips[kAbsoluteMaxMips]{};
		uint32_t mipCount{ 0 };
		const uint32_t maxMips{ (std::min)(settings.maxMipCount, kAbsoluteMaxMips) };
		for (uint32_t i{ 0 }; i < maxMips; ++i)
		{
			const uint32_t mipWidth{ (std::max)(width >> (i + 1), 1u) };
			const uint32_t mipHeight{ (std::max)(height >> (i + 1), 1u) };
			if (mipWidth < 8 || mipHeight < 8)
			{
				break;
			}
			mips[i] = MipLevel{ mipWidth, mipHeight };
			++mipCount;
		}
		if (mipCount == 0)
		{
			return {};
		}

		// ---- ピラミッドは**単一 mip チェーン ×2**(down / up)。段ごとの独立テクスチャは廃止
		//      (サブリソース追跡が mip 間の read/write を分離し、レイアウト遷移も mip 範囲で出る)。
		//      mip i の寸法 = (width>>1)>>i = width>>(i+1) で MipLevel 表と厳密に一致する。 ----
		rhi::TextureDesc chainDesc{};
		chainDesc.width = mips[0].width;
		chainDesc.height = mips[0].height;
		chainDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		chainDesc.numMipLevels = static_cast<uint8_t>(mipCount);
		chainDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle downChain{ graph.CreateTexture(u8"BloomDownChain", chainDesc) };

		// up チェーンは最下段を使わない(レベル 0..mipCount-2)。mipCount==1 なら不要。
		RGTextureHandle upChain{};
		if (mipCount > 1)
		{
			rhi::TextureDesc upDesc{ chainDesc };
			upDesc.numMipLevels = static_cast<uint8_t>(mipCount - 1);
			upChain = graph.CreateTexture(u8"BloomUpChain", upDesc);
		}

		struct BloomPassData final
		{
			RGTextureSRV source{};  // 読み A
			RGTextureSRV sourceB{}; // 読み B(up/composite のみ)
			RGTextureUAV target{};  // 書き
		};

		// CS 1 個ぶんのパスを積む共通ヘルパ(down/up/composite の違いは PSO と定数のみ)。
		const auto addComputePass = [&](const char8_t* name, rhi::PipelineHandle pipeline,
			RGTextureSRV source, RGTextureSRV sourceB, RGTextureUAV target,
			uint32_t targetWidth, uint32_t targetHeight, uint32_t karis, float radiusStrength)
		{
			(void)graph.AddComputePass<BloomPassData>(
				name,
				[&](ComputePassBuilder& builder, BloomPassData& passData)
				{
					passData.source = builder.Read(source);
					if (sourceB.IsValid())
					{
						passData.sourceB = builder.Read(sourceB);
					}
					passData.target = builder.Write(target);
				},
				[device = &_device, pipeline, targetWidth, targetHeight, karis, radiusStrength,
					hasSourceB = sourceB.IsValid()](
					const RenderGraphRegistry& registry, const BloomPassData& passData, rhi::CommandContext& commandContext)
				{
					bloomgen::gBloomCB constants{};
					constants.sourceIndex = registry.GetSrvIndex(passData.source);
					constants.sourceBIndex = hasSourceB
						? registry.GetSrvIndex(passData.sourceB) : 0u;
					constants.targetUavIndex = registry.GetUavIndex(passData.target);
					constants.karisAverage = karis;
					constants.targetInvSize = Vector2f{ 1.0f / static_cast<float>(targetWidth),
						1.0f / static_cast<float>(targetHeight) };
					constants.targetSize[0] = targetWidth;
					constants.targetSize[1] = targetHeight;
					constants.radiusStrength = radiusStrength;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((targetWidth + 7) / 8, (targetHeight + 7) / 8, 1);
				});
		};

		// ---- ダウンサンプル連鎖(初段のみ Karis average)。mip N-1 を読み mip N を書く。 ----
		for (uint16_t i{ 0 }; i < mipCount; ++i)
		{
			const RGTextureSRV source{ (i == 0)
				? graph.CreateSRV(sceneColor)
				: graph.CreateSRV(downChain, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(i - 1))) };
			addComputePass(u8"BloomDownsample", _downsamplePipeline,
				source, RGTextureSRV{}, graph.CreateUAV(downChain, RGTextureSubresourceRange::Mip(i)),
				mips[i].width, mips[i].height,
				(i == 0 && settings.karisAverage) ? 1u : 0u, 0.0f);
		}

		// ---- アップサンプル連鎖(最下段から。lerp(current, tent(下段), radius) で蓄積)。 ----
		for (int32_t i{ static_cast<int32_t>(mipCount) - 2 }; i >= 0; --i)
		{
			const uint16_t level{ static_cast<uint16_t>(i) };
			const RGTextureSRV lower{ (i == static_cast<int32_t>(mipCount) - 2)
				? graph.CreateSRV(downChain, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(i + 1)))
				: graph.CreateSRV(upChain, RGTextureSubresourceRange::Mip(static_cast<uint16_t>(i + 1))) };
			addComputePass(u8"BloomUpsample", _upsamplePipeline,
				graph.CreateSRV(downChain, RGTextureSubresourceRange::Mip(level)), lower,
				graph.CreateUAV(upChain, RGTextureSubresourceRange::Mip(level)),
				mips[i].width, mips[i].height, 0u, settings.radius);
		}

		return Pyramid{ (mipCount > 1) ? upChain : downChain, true };
	}

	RGTextureHandle BloomPass::AddCompositePass(RenderGraph& graph, RGTextureHandle sceneColor, const Pyramid& pyramid,
		const RenderView& view, const BloomParams& settings)
	{
		if (!pyramid.valid)
		{
			return sceneColor;
		}
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// ---- 合成: scene と bloom 最上段(半解像度)を低強度で混合した新しいシーンカラーを返す。 ----
		rhi::TextureDesc compositedDesc{};
		compositedDesc.width = width;
		compositedDesc.height = height;
		compositedDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		compositedDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle composited{ graph.CreateTexture(u8"SceneColorBloom", compositedDesc) };

		struct CompositePassData final
		{
			RGTextureSRV scene{};
			RGTextureSRV bloom{};
			RGTextureUAV target{};
		};
		(void)graph.AddComputePass<CompositePassData>(
			u8"BloomComposite",
			[&](ComputePassBuilder& builder, CompositePassData& passData)
			{
				passData.scene = builder.Read(graph.CreateSRV(sceneColor));
				passData.bloom = builder.Read(graph.CreateSRV(pyramid.texture, RGTextureSubresourceRange::Mip(0)));
				passData.target = builder.Write(graph.CreateUAV(composited));
			},
			[device = &_device, pipeline = _compositePipeline, width, height, strength = settings.strength](
				const RenderGraphRegistry& registry, const CompositePassData& passData, rhi::CommandContext& commandContext)
			{
				bloomgen::gBloomCB constants{};
				constants.sourceIndex = registry.GetSrvIndex(passData.scene);
				constants.sourceBIndex = registry.GetSrvIndex(passData.bloom);
				constants.targetUavIndex = registry.GetUavIndex(passData.target);
				constants.karisAverage = 0u;
				constants.targetInvSize = Vector2f{ 1.0f / static_cast<float>(width), 1.0f / static_cast<float>(height) };
				constants.targetSize[0] = width;
				constants.targetSize[1] = height;
				constants.radiusStrength = strength;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return composited;
	}
}
