#include "TonemapPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/Tonemap.PsTonemap.g.h>
#include <cstdint>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// トーンマップ演算子(A/B 用にロックフリー読みで毎フレーム参照)。
	// 2=ACES 2.0(Daniele Evo トーンスケール。mid-gray 0.18 → 表示 10%)。1=GT(旧既定・フォールバック)。
	static CVarInt GCVarTonemap(u8"r.Tonemap", 2,
		u8"トーンマップ演算子: 1=GT(Uchimura) 2=ACES 2.0");

	TonemapPass::TonemapPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// フルスクリーンのトーンマップ PSO。深度・ブレンド無しの単純な変換(HDR → LDR)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("ZnShaders.PostProcess.Tonemap", "VsTonemap");
		desc.pixelShader = shaders.GetBytecode("ZnShaders.PostProcess.Tonemap", "PsTonemap");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::B8G8R8A8_Unorm;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"TonemapPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	TonemapPass::~TonemapPass()
	{
	}

	RGTextureHandle TonemapPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RGBufferHandle autoExposureState)
	{
		// LDR 出力(backbuffer と同形式。UiRenderer の合成はこれを 1:1 コピーする)。
		rhi::TextureDesc ldrDesc{};
		ldrDesc.width = width;
		ldrDesc.height = height;
		ldrDesc.format = rhi::TextureFormat::B8G8R8A8_Unorm;
		ldrDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle tonemappedColor{ graph.CreateTexture(u8"TonemappedColor", ldrDesc) };

		struct TonemapPassData
		{
			RGTextureSRV sceneColor{};
			RGBufferReadAccess autoExposure{};
			RGTextureHandle output{};
		};
		const TonemapPassData& pass{ graph.AddRasterPass<TonemapPassData>(
			u8"Tonemap",
			[&](RasterPassBuilder& builder, TonemapPassData& passData)
			{
				passData.sceneColor = builder.Read(graph.CreateSRV(sceneColorHdr));
				if (autoExposureState.IsValid())
				{
					// 自動露出の縮約 CS の出力を読む(依存宣言で UAV 書き → SRV 読みのバリアが引かれる)。
					passData.autoExposure = builder.Read(autoExposureState, rhi::PipelineAccess::SrvPixel);
				}
				passData.output = builder.UseColorTarget(graph.CreateRTV(tonemappedColor), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, pipeline = _pipeline, exposure = _settings.exposure,
				tonemapOperator = static_cast<uint32_t>(GCVarTonemap.Get())](
				const RenderGraphRegistry& registry, const TonemapPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。Tonemap.slang の TonemapPassConstants の生成ミラー。
				shadergen::gTonemapConstantsCB constants{};
				constants.sceneColorIndex = registry.GetSrvIndex(passData.sceneColor);
				constants.exposure = exposure;
				constants.exposureBufferIndex = passData.autoExposure.IsValid()
					? registry.GetSrvIndex(passData.autoExposure)
					: rhi::InvalidBindlessIndex;
				constants.tonemapOperator = tonemapOperator;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
