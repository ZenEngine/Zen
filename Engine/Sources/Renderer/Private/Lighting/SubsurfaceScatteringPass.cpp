#include "SubsurfaceScatteringPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/SubsurfaceScattering.CsSubsurfaceScattering.g.h>

namespace zen
{
	namespace sssgen = generated::targets::windows_dx12;

	namespace
	{
		// チューニング CVar(有効/無効の r.SSS は RenderPipeline 側 = パスを積むか自体のゲート)。
		// 肌 1 プロファイル固定: 距離はワールド(m)。RadiusCm が赤の拡散距離 d_R、G/B はその比率。
		static CVarFloat GCVarSssRadiusCm(u8"r.SSS.RadiusCm", 1.2f,
			u8"肌 SSS の拡散距離(赤チャネル d、cm)。大きいほど広くぼける");
		static CVarFloat GCVarSssGreenRatio(u8"r.SSS.GreenRatio", 0.35f,
			u8"緑チャネルの拡散距離 / 赤(肌は赤が最も深く散乱する)");
		static CVarFloat GCVarSssBlueRatio(u8"r.SSS.BlueRatio", 0.2f,
			u8"青チャネルの拡散距離 / 赤");
		static CVarInt GCVarSssSamples(u8"r.SSS.Samples", 24,
			u8"円盤サンプル数(中心込み。TAA で収束するので 16-32 が実用域)");
		static CVarFloat GCVarSssMaxRadiusU(u8"r.SSS.MaxRadiusU", 0.97f,
			u8"半径サンプルの CDF 上限(裾の切り捨て。0.97 ≈ 3.5d)");
		static CVarFloat GCVarSssDepthReject(u8"r.SSS.DepthReject", 3.0f,
			u8"深度差の棄却距離(d の倍数)。小さいと輪郭で鋭く切れ、大きいと前後の肌が混ざる");
		static CVarFloat GCVarSssTransmission(u8"r.SSS.Transmission", 1.0f,
			u8"背面光の透過強度(0 = 無効)。厚みピンが薄いほど耳・鼻が透ける");
		static CVarFloat GCVarSssThicknessCm(u8"r.SSS.ThicknessCm", 2.0f,
			u8"マテリアルの追加厚み 1.0 に対応する実距離(cm)");
		static CVarFloat GCVarSssShadowThickness(u8"r.SSS.ShadowThickness", 1.0f,
			u8"シャドウマップ深度差から求める透過厚みの倍率(0 = 使わず追加厚みのみ)");
		static CVarFloat GCVarSssRoughness0(u8"r.SSS.Roughness0", 0.75f,
			u8"肌の二層鏡面: ローブ 0(鋭い方)の粗さ倍率");
		static CVarFloat GCVarSssRoughness1(u8"r.SSS.Roughness1", 1.3f,
			u8"肌の二層鏡面: ローブ 1(広い方)の粗さ倍率");
		static CVarFloat GCVarSssLobeMix(u8"r.SSS.LobeMix", 0.85f,
			u8"肌の二層鏡面: ローブ 1 の重み(0 = 単層 GGX)");
	}

	SubsurfaceScatteringPass::SubsurfaceScatteringPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.SubsurfaceScattering", "CsSubsurfaceScattering");
		desc.debugName = u8"SubsurfaceScatteringPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	SubsurfaceScatteringPass::~SubsurfaceScatteringPass()
	{
	}

	SubsurfaceProfile SubsurfaceScatteringPass::CurrentProfile()
	{
		SubsurfaceProfile profile{};
		const float radiusWs{ (std::max)(GCVarSssRadiusCm.Get(), 0.01f) * 0.01f };
		// G/B は赤以下にクランプ(x = 最大 = 半径サンプリングの基準 d0 という Slang 側の前提)。
		const float g{ std::clamp(GCVarSssGreenRatio.Get(), 0.01f, 1.0f) };
		const float b{ std::clamp(GCVarSssBlueRatio.Get(), 0.01f, 1.0f) };
		profile.diffusionDistanceWs = Vector3f{ radiusWs, radiusWs * g, radiusWs * b };
		profile.transmissionScale = (std::max)(GCVarSssTransmission.Get(), 0.0f);
		profile.thicknessScaleWs = (std::max)(GCVarSssThicknessCm.Get(), 0.0f) * 0.01f;
		profile.shadowThicknessScale = (std::max)(GCVarSssShadowThickness.Get(), 0.0f);
		profile.specularLobe = Vector3f{
			std::clamp(GCVarSssRoughness0.Get(), 0.05f, 4.0f),
			std::clamp(GCVarSssRoughness1.Get(), 0.05f, 4.0f),
			std::clamp(GCVarSssLobeMix.Get(), 0.0f, 1.0f) };
		return profile;
	}

	RGTextureHandle SubsurfaceScatteringPass::CreateDiffuseTexture(RenderGraph& graph, uint32_t width, uint32_t height)
	{
		rhi::TextureDesc desc{};
		desc.width = width;
		desc.height = height;
		desc.format = rhi::TextureFormat::R16G16B16A16_Float;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		return graph.CreateTexture(u8"SssDiffuse", desc);
	}

	RGTextureHandle SubsurfaceScatteringPass::AddPass(RenderGraph& graph, const RenderView& view,
		RGTextureHandle sceneColor, RGTextureHandle sssDiffuse,
		RGTextureHandle gbufferBaseColor, RGTextureHandle gbufferRoughnessMetallic, RGTextureHandle sceneDepth,
		const uint32_t temporalNoiseIndex)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// 出力は新しいシーンカラー(SceneColorHdr は RTV のみで UAV 書き不可)。以降のスカイ/雲/半透明/
		// グリッド/参照球は成果 SceneColor 経由でこちらへ **RTV(Load_Store)で描き込む**ため RenderTarget も必須。
		rhi::TextureDesc outputDesc{};
		outputDesc.width = width;
		outputDesc.height = height;
		outputDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		outputDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::RenderTarget;
		const RGTextureHandle output{ graph.CreateTexture(u8"SceneColorSss", outputDesc) };

		// 射影から深度線形化と tanHalfFov を取る(SSAOPass::UpdateGtaoConstants と同じ規約。
		// 無限遠 reverse-Z: viewZ = mul / (add - depth) = near / depth)。
		float proj[16];
		static_assert(sizeof(proj) == sizeof(Matrix44f));
		std::memcpy(proj, &view.ViewToClip(), sizeof(proj));
		const float depthLinearizeMul{ -proj[3 * 4 + 2] };
		float depthLinearizeAdd{ proj[2 * 4 + 2] };
		if (depthLinearizeMul * depthLinearizeAdd < 0.0f)
		{
			depthLinearizeAdd = -depthLinearizeAdd;
		}
		const Vector2f tanHalfFov{ 1.0f / proj[0 * 4 + 0], 1.0f / proj[1 * 4 + 1] };
		const SubsurfaceProfile profile{ CurrentProfile() };
		const uint32_t sampleCount{ static_cast<uint32_t>(std::clamp(GCVarSssSamples.Get(), 1, 128)) };
		const float maxRadiusU{ std::clamp(GCVarSssMaxRadiusU.Get(), 0.5f, 0.995f) };
		const float depthReject{ (std::max)(GCVarSssDepthReject.Get(), 0.1f) };

		struct SssPassData
		{
			RGTextureSRV sceneColor{};
			RGTextureSRV diffuse{};
			RGTextureSRV baseColor{};
			RGTextureSRV rm{};
			RGTextureSRV depth{};
			RGTextureUAV output{};
		};
		(void)graph.AddComputePass<SssPassData>(
			u8"Passes.SubsurfaceScattering",
			[&](ComputePassBuilder& builder, SssPassData& passData)
			{
				passData.sceneColor = builder.Read(graph.CreateSRV(sceneColor), rhi::PipelineAccess::SrvCompute);
				passData.diffuse = builder.Read(graph.CreateSRV(sssDiffuse), rhi::PipelineAccess::SrvCompute);
				passData.baseColor = builder.Read(graph.CreateSRV(gbufferBaseColor), rhi::PipelineAccess::SrvCompute);
				passData.rm = builder.Read(graph.CreateSRV(gbufferRoughnessMetallic), rhi::PipelineAccess::SrvCompute);
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvCompute);
				passData.output = builder.Write(graph.CreateUAV(output));
			},
			[device = &_device, pipeline = _pipeline, viewConstantsVa = view.ViewConstants(), width, height,
				depthLinearizeMul, depthLinearizeAdd, tanHalfFov, profile, sampleCount, maxRadiusU, depthReject, temporalNoiseIndex](
				const RenderGraphRegistry& registry, const SssPassData& passData, rhi::CommandContext& commandContext)
			{
				sssgen::gSssCB constants{};
				constants.sceneColorIndex = registry.GetSrvIndex(passData.sceneColor);
				constants.sssDiffuseIndex = registry.GetSrvIndex(passData.diffuse);
				constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
				constants.rmIndex = registry.GetSrvIndex(passData.rm);
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.outputUavIndex = registry.GetUavIndex(passData.output);
				constants.width = width;
				constants.height = height;
				constants.sampleCount = sampleCount;
				constants.depthLinearizeMul = depthLinearizeMul;
				constants.depthLinearizeAdd = depthLinearizeAdd;
				constants.maxRadiusU = maxRadiusU;
				constants.tanHalfFov = tanHalfFov;
				constants.depthRejectScale = depthReject;
				constants.noiseFrameIndex = temporalNoiseIndex;
				constants.diffusionDistanceWs = profile.diffusionDistanceWs;
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			});
		return output;
	}
}
