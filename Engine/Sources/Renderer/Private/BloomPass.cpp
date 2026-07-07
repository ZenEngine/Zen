#include "BloomPass.h"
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

	BloomPass::BloomPass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.Bloom", entryPoint);
			desc.debugName = debugName;
			return device.CreateComputePipeline(desc);
		};
		_downsamplePipeline = makeComputePipeline("CsBloomDownsample", u8"BloomDownsamplePipeline");
		_upsamplePipeline = makeComputePipeline("CsBloomUpsample", u8"BloomUpsamplePipeline");
		_compositePipeline = makeComputePipeline("CsBloomComposite", u8"BloomCompositePipeline");
	}

	BloomPass::~BloomPass()
	{
		if (_compositePipeline.IsValid()) { _device.DestroyPipeline(_compositePipeline); }
		if (_upsamplePipeline.IsValid()) { _device.DestroyPipeline(_upsamplePipeline); }
		if (_downsamplePipeline.IsValid()) { _device.DestroyPipeline(_downsamplePipeline); }
	}

	RGTextureHandle BloomPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };
		if (width < 16 || height < 16)
		{
			return sceneColor;
		}

		// ---- ピラミッド段数(半解像度開始、最小 8px まで)。 ----
		MipLevel mips[kAbsoluteMaxMips]{};
		uint32_t mipCount{ 0 };
		const uint32_t maxMips{ (std::min)(_settings.maxMipCount, kAbsoluteMaxMips) };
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
			return sceneColor;
		}

		const auto makeTexture = [&](const char8_t* name, uint32_t w, uint32_t h) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = w;
			desc.height = h;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};

		struct BloomPassData final
		{
			RGTextureHandle source{};  // 読み A
			RGTextureHandle sourceB{}; // 読み B(up/composite のみ)
			RGTextureHandle target{};  // 書き
		};

		// CS 1 個ぶんのパスを積む共通ヘルパ(down/up/composite の違いは PSO と定数のみ)。
		const auto addComputePass = [&](const char8_t* name, rhi::PipelineHandle pipeline,
			RGTextureHandle source, RGTextureHandle sourceB, RGTextureHandle target,
			uint32_t targetWidth, uint32_t targetHeight, uint32_t karis, float radiusStrength) -> RGTextureHandle
		{
			const BloomPassData& pass{ graph.AddComputePass<BloomPassData>(
				name,
				[&](RenderGraphBuilder& builder, BloomPassData& passData)
				{
					passData.source = builder.Read(source, rhi::PipelineAccess::SrvCompute);
					if (sourceB.IsValid())
					{
						passData.sourceB = builder.Read(sourceB, rhi::PipelineAccess::SrvCompute);
					}
					passData.target = builder.Write(target, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline, targetWidth, targetHeight, karis, radiusStrength,
					hasSourceB = sourceB.IsValid()](
					const RenderGraphRegistry& registry, const BloomPassData& passData, rhi::CommandContext& commandContext)
				{
					bloomgen::gBloomCB constants{};
					constants.sourceIndex = device->GetSrvIndex(registry.GetTexture(passData.source));
					constants.sourceBIndex = hasSourceB
						? device->GetSrvIndex(registry.GetTexture(passData.sourceB)) : 0u;
					constants.targetUavIndex = device->GetUavIndex(registry.GetTexture(passData.target));
					constants.karisAverage = karis;
					constants.targetInvSize = Vector2f{ 1.0f / static_cast<float>(targetWidth),
						1.0f / static_cast<float>(targetHeight) };
					constants.radiusStrength = radiusStrength;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((targetWidth + 7) / 8, (targetHeight + 7) / 8, 1);
				}) };
			return pass.target;
		};

		// ---- ダウンサンプル連鎖(初段のみ Karis average)。 ----
		RGTextureHandle down[kAbsoluteMaxMips]{};
		for (uint32_t i{ 0 }; i < mipCount; ++i)
		{
			down[i] = makeTexture(u8"BloomDown", mips[i].width, mips[i].height);
			const RGTextureHandle source{ (i == 0) ? sceneColor : down[i - 1] };
			down[i] = addComputePass(u8"BloomDownsample", _downsamplePipeline,
				source, RGTextureHandle{}, down[i], mips[i].width, mips[i].height,
				(i == 0 && _settings.karisAverage) ? 1u : 0u, 0.0f);
		}

		// ---- アップサンプル連鎖(最下段から。lerp(current, tent(下段), radius) で蓄積)。 ----
		RGTextureHandle previousUp{ down[mipCount - 1] };
		for (int32_t i{ static_cast<int32_t>(mipCount) - 2 }; i >= 0; --i)
		{
			RGTextureHandle up{ makeTexture(u8"BloomUp", mips[i].width, mips[i].height) };
			up = addComputePass(u8"BloomUpsample", _upsamplePipeline,
				down[i], previousUp, up, mips[i].width, mips[i].height, 0u, _settings.radius);
			previousUp = up;
		}

		// ---- 合成: scene と bloom 最上段(半解像度)を低強度で混合した新しいシーンカラーを返す。 ----
		RGTextureHandle composited{ makeTexture(u8"SceneColorBloom", width, height) };
		return addComputePass(u8"BloomComposite", _compositePipeline,
			sceneColor, previousUp, composited, width, height, 0u, _settings.strength);
	}
}
