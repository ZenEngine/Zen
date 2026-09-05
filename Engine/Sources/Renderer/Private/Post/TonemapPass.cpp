#include "TonemapPass.h"
#include "Aces2OutputTransform.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <ZnShaders/PostProcess/Tonemap.PsTonemap.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// トーンマップ演算子(A/B 用にロックフリー読みで毎フレーム参照)。
	// 2=ACES 2.0(フル出力変換。mid-gray 0.18 → 表示 10%)。1=GT(旧既定・フォールバック)。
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

		// ACES 2.0 パラメータ + 色相表(SDR 100 nits / Rec.709)。不変データなので Upload 常駐のまま
		// raw SRV で読む(12KB。staging コピー不要)。表の探索は数 ms(Debug ~10ms)で、パイプラインは
		// viewport ごと(プレビュー窓/サムネイルで生成・破棄を繰り返す)なので CPU 側の表はプロセスで
		// 一度だけ作って共有する(GPU バッファはデバイス寿命の都合で per-pass)。
		{
			static const aces2::Params params{ []
			{
				aces2::Params built{}; // ~12KB。静的記憶域へ 1 回だけ(ヒープ無し)
				aces2::BuildParams(built);
				return built;
			}() };
			rhi::BufferDesc acesDesc{};
			acesDesc.sizeInBytes = sizeof(aces2::Params);
			acesDesc.usage = rhi::BufferUsage::ShaderResource;
			acesDesc.memory = rhi::MemoryAccess::Upload;
			acesDesc.debugName = u8"Aces2OutputTransformParams";
			_acesParams = device.CreateBuffer(acesDesc);
			std::memcpy(device.GetMappedAddress(_acesParams), &params, sizeof(aces2::Params));
		}
	}

	TonemapPass::~TonemapPass()
	{
		if (_acesParams.IsValid()) { _device.DestroyBuffer(_acesParams); }
	}

	RGTextureHandle TonemapPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RGBufferHandle autoExposureState)
	{
		return AddPass(graph, sceneColorHdr, width, height, autoExposureState, _settings);
	}

	RGTextureHandle TonemapPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
		uint32_t width, uint32_t height, RGBufferHandle autoExposureState, const TonemapSettings& settings)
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
			[device = &_device, pipeline = _pipeline, exposure = settings.exposure,
				tonemapOperator = static_cast<uint32_t>(GCVarTonemap.Get()),
				acesParamsIndex = _device.GetSrvIndex(_acesParams)](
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
				constants.acesParamsIndex = acesParamsIndex;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return pass.output;
	}
}
