#include "SSAOPass.h"
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnShaders/PostProcess/Ssao.CsSsaoMainHigh.g.h> // 生成ミラー(gSsaoConstantsCB / GtaoConstants)。レイアウトは static_assert 済み。
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace zen
{
	namespace
	{
		// XeGtao.slang の XE_GTAO_DEPTH_MIP_LEVELS と一致させること。
		constexpr uint32_t kSsaoDepthMipLevels{ 5 };

		// Ssao.slang の SsaoPassConstants(b2)の生成ミラー。手書き複製は禁止(ずれは .g.h の static_assert が検出)。
		using SsaoPassConstants = zen::generated::targets::windows_dx12::gSsaoConstantsCB;

		// XeGTAO.h の GTAOUpdateConstants の移植(リソースインデックスは呼び出し側が埋める)。
		// Zen の Matrix44f は列優先の列ベクトル行列 = メモリレイアウトはオリジナルの rowMajor=true と同じ。
		// Zen の射影は PerspectiveInfiniteReverseRh(右手系・reverse-Z・無限遠)だが、下記の式はそのまま成立し、
		// viewZ = mul / (add - ndcDepth) = near / ndcDepth(正の view 空間深度)になる。
		void UpdateGtaoConstants(SsaoPassConstants& consts, uint32_t viewportWidth, uint32_t viewportHeight,
			const SsaoSettings& settings, const Matrix44f& worldToView, const Matrix44f& viewToClip)
		{
			float view[16];
			static_assert(sizeof(view) == sizeof(Matrix44f));
			std::memcpy(view, &worldToView, sizeof(view));
			consts.viewRotCol0 = Vector4f{ view[0], view[1], view[2], 0.0f };
			consts.viewRotCol1 = Vector4f{ view[4], view[5], view[6], 0.0f };
			consts.viewRotCol2 = Vector4f{ view[8], view[9], view[10], 0.0f };

			float proj[16];
			std::memcpy(proj, &viewToClip, sizeof(proj));

			const float pixelSizeX{ 1.0f / static_cast<float>(viewportWidth) };
			const float pixelSizeY{ 1.0f / static_cast<float>(viewportHeight) };
			consts.gtao.ViewportSize[0] = static_cast<int32_t>(viewportWidth);
			consts.gtao.ViewportSize[1] = static_cast<int32_t>(viewportHeight);
			consts.gtao.ViewportPixelSize = Vector2f{ pixelSizeX, pixelSizeY };

			// 深度線形化: depthLinearizeMul = (far * near) / (far - near), depthLinearizeAdd = far / (far - near)。
			// 無限遠 reverse-Z では mul = -near, add = 0。
			const float depthLinearizeMul{ -proj[3 * 4 + 2] };
			float depthLinearizeAdd{ proj[2 * 4 + 2] };
			if (depthLinearizeMul * depthLinearizeAdd < 0.0f)
			{
				depthLinearizeAdd = -depthLinearizeAdd;
			}
			consts.gtao.DepthUnpackConsts = Vector2f{ depthLinearizeMul, depthLinearizeAdd };

			const float tanHalfFovY{ 1.0f / proj[1 * 4 + 1] };
			const float tanHalfFovX{ 1.0f / proj[0 * 4 + 0] };
			consts.gtao.CameraTanHalfFOV = Vector2f{ tanHalfFovX, tanHalfFovY };

			const float ndcToViewMulX{ tanHalfFovX * 2.0f };
			const float ndcToViewMulY{ tanHalfFovY * -2.0f };
			consts.gtao.NDCToViewMul = Vector2f{ ndcToViewMulX, ndcToViewMulY };
			consts.gtao.NDCToViewAdd = Vector2f{ tanHalfFovX * -1.0f, tanHalfFovY * 1.0f };
			consts.gtao.NDCToViewMul_x_PixelSize = Vector2f{ ndcToViewMulX * pixelSizeX, ndcToViewMulY * pixelSizeY };

			consts.gtao.EffectRadius = settings.radius;
			consts.gtao.EffectFalloffRange = settings.falloffRange;
			consts.gtao.DenoiseBlurBeta = (settings.denoisePasses == 0) ? 1.0e4f : 1.2f; // 高値でデノイズ実質無効

			consts.gtao.RadiusMultiplier = settings.radiusMultiplier;
			consts.gtao.Padding0 = 0.0f;
			consts.gtao.SampleDistributionPower = settings.sampleDistributionPower;
			consts.gtao.ThinOccluderCompensation = settings.thinOccluderCompensation;
			consts.gtao.FinalValuePower = settings.finalValuePower;
			consts.gtao.DepthMIPSamplingOffset = settings.depthMipSamplingOffset;

			// TAA 有効時は frameIndex % 64(XeGTAO.h コメント参照。蓄積でノイズが平滑化される)。無効時は 0 固定。
			consts.gtao.NoiseIndex = static_cast<int32_t>(settings.temporalNoiseIndex);
		}

	}

	SSAOPass::SSAOPass(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// エントリはすべて Zen/PostProcess/Ssao.slang(ZnShaders.PostProcess.Ssao.shaderpkg)。PSO はここで一度だけ作る。
		const auto makeComputePipeline = [&](const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("ZnShaders.PostProcess.Ssao", entryPoint);
			desc.debugName = debugName;
			return device.CreateComputePipeline(desc);
		};
		_prefilterPipeline = makeComputePipeline("CsSsaoPrefilterDepths", u8"SsaoPrefilterDepthsPipeline");
		_mainPipelines[0] = makeComputePipeline("CsSsaoMainLow", u8"SsaoMainLowPipeline");
		_mainPipelines[1] = makeComputePipeline("CsSsaoMainMedium", u8"SsaoMainMediumPipeline");
		_mainPipelines[2] = makeComputePipeline("CsSsaoMainHigh", u8"SsaoMainHighPipeline");
		_mainPipelines[3] = makeComputePipeline("CsSsaoMainUltra", u8"SsaoMainUltraPipeline");
		_denoisePipeline = makeComputePipeline("CsSsaoDenoise", u8"SsaoDenoisePipeline");
		_denoiseLastPipeline = makeComputePipeline("CsSsaoDenoiseLast", u8"SsaoDenoiseLastPipeline");
	}

	SSAOPass::~SSAOPass()
	{
		if (_denoiseLastPipeline.IsValid()) { _device.DestroyPipeline(_denoiseLastPipeline); }
		if (_denoisePipeline.IsValid()) { _device.DestroyPipeline(_denoisePipeline); }
		for (int i{ 3 }; i >= 0; --i)
		{
			if (_mainPipelines[i].IsValid()) { _device.DestroyPipeline(_mainPipelines[i]); }
		}
		if (_prefilterPipeline.IsValid()) { _device.DestroyPipeline(_prefilterPipeline); }
	}

	RGTextureHandle SSAOPass::AddPasses(RenderGraph& graph, const RenderView& view,
		RGTextureHandle sceneDepth, RGTextureHandle gbufferNormal)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// ---- GTAO 定数の共通部を組み立てる。リソースインデックスは各パスの execute 時に埋め、
		//      パスごとに transient リングへ upload して b2 で供給する。 ----
		SsaoPassConstants baseConstants{};
		UpdateGtaoConstants(baseConstants, width, height, _settings, view.WorldToView(), view.ViewToClip());

		// ---- 作業テクスチャ(すべてトランジェント)。 ----
		// view 空間深度の MIP チェーン。プリフィルタが per-mip UAV へ書き、メインパスが SRV で SampleLevel する。
		rhi::TextureDesc workingDepthDesc{};
		workingDepthDesc.width = width;
		workingDepthDesc.height = height;
		workingDepthDesc.format = rhi::TextureFormat::R16_Float;
		workingDepthDesc.numMipLevels = kSsaoDepthMipLevels;
		workingDepthDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle workingDepth{ graph.CreateTexture(u8"SsaoWorkingDepth", workingDepthDesc) };

		const auto makeAoTexture = [&](const char8_t* name, rhi::TextureFormat format) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		// AO term(可視率 × 255)。デノイズのピンポン用に 2 枚。
		const RGTextureHandle aoTermPing{ makeAoTexture(u8"SsaoAOTerm", rhi::TextureFormat::R8_Uint) };
		const RGTextureHandle aoTermPong{ makeAoTexture(u8"SsaoAOTermPong", rhi::TextureFormat::R8_Uint) };
		// 深度ベースのエッジ(デノイザが使用)。
		const RGTextureHandle workingEdges{ makeAoTexture(u8"SsaoEdges", rhi::TextureFormat::R8_Unorm) };

		// ---- パス 1: 深度プリフィルタ(NDC 深度 → view 空間深度 MIP ×5)。 ----
		struct PrefilterPassData
		{
			RGTextureHandle srcDepth{};
			RGTextureHandle workingDepth{};
		};
		const PrefilterPassData& prefilter{ graph.AddComputePass<PrefilterPassData>(
			u8"SsaoPrefilterDepths",
			[&](RenderGraphBuilder& builder, PrefilterPassData& passData)
			{
				passData.srcDepth = builder.Read(sceneDepth, rhi::PipelineAccess::SrvCompute);
				passData.workingDepth = builder.Write(workingDepth, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _prefilterPipeline, constants = baseConstants, width, height](
				const RenderGraphRegistry& registry, const PrefilterPassData& passData, rhi::CommandContext& commandContext)
			{
				const rhi::TextureHandle workingDepthTexture{ registry.GetTexture(passData.workingDepth) };
				SsaoPassConstants passConstants{ constants };
				passConstants.input0Index = device->GetSrvIndex(registry.GetTexture(passData.srcDepth));
				passConstants.output0Index = device->GetUavIndex(workingDepthTexture, 0);
				passConstants.output1Index = device->GetUavIndex(workingDepthTexture, 1);
				passConstants.output2Index = device->GetUavIndex(workingDepthTexture, 2);
				passConstants.output3Index = device->GetUavIndex(workingDepthTexture, 3);
				passConstants.output4Index = device->GetUavIndex(workingDepthTexture, 4);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, passConstants);
				// 1 スレッドが 2x2 ピクセル処理(16x16 タイル / グループ)。
				commandContext.Dispatch((width + 15) / 16, (height + 15) / 16, 1);
			}) };

		// ---- パス 2: メイン GTAO(AO term + エッジ出力)。 ----
		const int qualityLevel{ std::clamp(_settings.qualityLevel, 0, 3) };
		struct MainPassData
		{
			RGTextureHandle workingDepth{};
			RGTextureHandle normal{};
			RGTextureHandle aoTerm{};
			RGTextureHandle edges{};
		};
		const MainPassData& main{ graph.AddComputePass<MainPassData>(
			u8"SsaoMain",
			[&](RenderGraphBuilder& builder, MainPassData& passData)
			{
				passData.workingDepth = builder.Read(prefilter.workingDepth, rhi::PipelineAccess::SrvCompute);
				passData.normal = builder.Read(gbufferNormal, rhi::PipelineAccess::SrvCompute);
				passData.aoTerm = builder.Write(aoTermPing, rhi::PipelineAccess::UavCompute);
				passData.edges = builder.Write(workingEdges, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _mainPipelines[qualityLevel], constants = baseConstants, width, height](
				const RenderGraphRegistry& registry, const MainPassData& passData, rhi::CommandContext& commandContext)
			{
				SsaoPassConstants passConstants{ constants };
				passConstants.input0Index = device->GetSrvIndex(registry.GetTexture(passData.workingDepth));
				passConstants.input1Index = device->GetSrvIndex(registry.GetTexture(passData.normal));
				passConstants.output0Index = device->GetUavIndex(registry.GetTexture(passData.aoTerm));
				passConstants.output1Index = device->GetUavIndex(registry.GetTexture(passData.edges));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, passConstants);
				commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
			}) };

		// ---- パス 3: デノイズ(ピンポン)。denoisePasses=0 でも最終スケール適用のため 1 回は回す。 ----
		struct DenoisePassData
		{
			RGTextureHandle srcAoTerm{};
			RGTextureHandle edges{};
			RGTextureHandle outAoTerm{};
		};
		const int denoisePassCount{ std::clamp(_settings.denoisePasses, 1, 3) };
		RGTextureHandle currentAoTerm{ main.aoTerm };
		RGTextureHandle spareAoTerm{ aoTermPong };
		for (int pass{ 0 }; pass < denoisePassCount; ++pass)
		{
			const bool lastPass{ pass == denoisePassCount - 1 };
			const DenoisePassData& denoise{ graph.AddComputePass<DenoisePassData>(
				lastPass ? u8"SsaoDenoiseLast" : u8"SsaoDenoise",
				[&](RenderGraphBuilder& builder, DenoisePassData& passData)
				{
					passData.srcAoTerm = builder.Read(currentAoTerm, rhi::PipelineAccess::SrvCompute);
					passData.edges = builder.Read(main.edges, rhi::PipelineAccess::SrvCompute);
					passData.outAoTerm = builder.Write(spareAoTerm, rhi::PipelineAccess::UavCompute);
				},
				[device = &_device, pipeline = lastPass ? _denoiseLastPipeline : _denoisePipeline,
					constants = baseConstants, width, height](
					const RenderGraphRegistry& registry, const DenoisePassData& passData, rhi::CommandContext& commandContext)
				{
					SsaoPassConstants passConstants{ constants };
					passConstants.input0Index = device->GetSrvIndex(registry.GetTexture(passData.srcAoTerm));
					passConstants.input1Index = device->GetSrvIndex(registry.GetTexture(passData.edges));
					passConstants.output0Index = device->GetUavIndex(registry.GetTexture(passData.outAoTerm));
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, passConstants);
					// 1 スレッドが水平 2 ピクセル処理。
					commandContext.Dispatch((width + 15) / 16, (height + 7) / 8, 1);
				}) };

			spareAoTerm = currentAoTerm;
			currentAoTerm = denoise.outAoTerm;
		}

		return currentAoTerm;
	}
}
