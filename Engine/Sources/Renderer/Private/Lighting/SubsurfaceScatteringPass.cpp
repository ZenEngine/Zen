#include "SubsurfaceScatteringPass.h"
#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <algorithm>
#include <cstdint>

namespace
{
	constexpr uint32_t kSubsurfaceScatteringPassTileSize{ 16 }; // 肌のあるタイルの大きさ(画素。シェーダの kSssTileSize と同じ)
}

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/SubsurfaceScattering.PsSubsurfaceDisk.g.h>
#include "../Translucency/TranslucentPass.h" // kSceneColorHdrFormat
#include <ZnRenderer/SubsurfaceProfileBuffer.h> // 核の組(kSubsurfaceKernel*)

namespace zen
{
	namespace sssgen = generated::targets::windows_dx12;

	namespace
	{
		// チューニング CVar(有効/無効の r.SSS は RenderPipeline 側 = パスを積むか自体のゲート)。
		// 既定のプロファイル(表の枠 0): 距離はワールド(m)。RadiusCm が赤の拡散距離 d_R、G/B はその比率。
		// 既定 0.3cm = 実頭部(LeePerrySmith)の目視で合わせた値(SubsurfaceScattering.md §8.12)。
		static CVarFloat GCVarSssRadiusCm(u8"r.SSS.RadiusCm", 0.3f,
			u8"肌 SSS の拡散距離(赤チャネル d、cm)。大きいほど広くぼける");
		static CVarFloat GCVarSssGreenRatio(u8"r.SSS.GreenRatio", 0.35f,
			u8"緑チャネルの拡散距離 / 赤(肌は赤が最も深く散乱する)");
		static CVarFloat GCVarSssBlueRatio(u8"r.SSS.BlueRatio", 0.2f,
			u8"青チャネルの拡散距離 / 赤");
		static CVarInt GCVarSssQuality(u8"r.SSS.Quality", 2,
			u8"肌 SSS の品質段(0 = 分離型 11 タップ / 1 = 分離型 17 タップ / 2 = 円盤 上限 24 / 3 = 円盤 上限 48)");
		static CVarInt GCVarSssMethod(u8"r.SSS.Method", -1,
			u8"ぼかしの方式(-1 = 品質段に従う。時間方向の蓄積が無いビューは分離型へ落とす / 0 = 円盤 / 1 = 分離型)");
		static CVarInt GCVarSssSamples(u8"r.SSS.Samples", 0,
			u8"円盤サンプル数の上限(中心込み)の上書き。0 = 品質段の値(24 / 48)");
		static CVarFloat GCVarSssSamplesPerPixel(u8"r.SSS.SamplesPerPixel", 2.0f,
			u8"円盤: 半径 1 画素あたりのサンプル数(n = clamp(ceil(半径px × これ), 4, 上限))。0 = 常に上限");
		static CVarFloat GCVarSssSeparableFollowSurface(u8"r.SSS.Separable.FollowSurface", 1.0f,
			u8"分離型: 深度差のあるサンプルの値を中心値へ寄せる強さ(0 = 寄せない)");
		static CVarFloat GCVarSssMaxRadiusU(u8"r.SSS.MaxRadiusU", 0.97f,
			u8"半径サンプルの CDF 上限(裾の切り捨て。0.97 ≈ 9.66d = 拡散距離の約 9.7 倍まで集める)");
		static CVarFloat GCVarSssDepthReject(u8"r.SSS.DepthReject", 3.0f,
			u8"深度差の棄却距離(d の倍数)。小さいと輪郭で鋭く切れ、大きいと前後の肌が混ざる");
		static CVarFloat GCVarSssTransmission(u8"r.SSS.Transmission", 1.0f,
			u8"背面光の透過強度(0 = 無効)。厚みピンが薄いほど耳・鼻が透ける");
		static CVarFloat GCVarSssThicknessCm(u8"r.SSS.ThicknessCm", 2.0f,
			u8"マテリアルの追加厚み 1.0 に対応する実距離(cm)");
		static CVarFloat GCVarSssAmbientTransmission(u8"r.SSS.AmbientTransmission", 0.5f,
			u8"環境光の透過の強さ(0 = 無効)。厚みピンのある肌が、影・屋内でも裏からの環境光で透ける");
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
		const auto makePipeline = [&](const char* pixelEntry, const rhi::TextureFormat format, const bool additive, const char8_t* name)
		{
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = shaders.GetBytecode("Passes.SubsurfaceScattering", "VsSubsurfaceTile"); // 肌のあるタイルの四角形
			desc.pixelShader = shaders.GetBytecode("Passes.SubsurfaceScattering", pixelEntry);
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = format;
			if (additive)
			{
				// シーンカラーへ加算(肌の鏡面はライティングが既に書いている)。alpha は触らない(src alpha = 0)。
				desc.blend[0].blendEnable = true;
				desc.blend[0].srcColor = rhi::BlendFactor::One;
				desc.blend[0].dstColor = rhi::BlendFactor::One;
				desc.blend[0].colorOp = rhi::BlendOp::Add;
				desc.blend[0].srcAlpha = rhi::BlendFactor::One;
				desc.blend[0].dstAlpha = rhi::BlendFactor::One;
				desc.blend[0].alphaOp = rhi::BlendOp::Add;
			}
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		const auto makeCompute = [&](const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.SubsurfaceScattering", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_tilesClearPipeline = makeCompute("CsSubsurfaceTilesClear", u8"SubsurfaceTilesClearPipeline");
		_tilesPipeline = makeCompute("CsSubsurfaceTiles", u8"SubsurfaceTilesPipeline");
		_diskPipeline = makePipeline("PsSubsurfaceDisk", kSceneColorHdrFormat, true, u8"SubsurfaceDiskPipeline");
		_separableHPipeline = makePipeline("PsSubsurfaceSeparableH", rhi::TextureFormat::R16G16B16A16_Float, false,
			u8"SubsurfaceSeparableHPipeline");
		_separableVPipeline = makePipeline("PsSubsurfaceSeparableV", kSceneColorHdrFormat, true, u8"SubsurfaceSeparableVPipeline");
		_diskHalfPipeline = makePipeline("PsSubsurfaceDiskHalf", rhi::TextureFormat::R16G16B16A16_Float, false, u8"SubsurfaceDiskHalfPipeline");
		_separableVHalfPipeline = makePipeline("PsSubsurfaceSeparableVHalf", rhi::TextureFormat::R16G16B16A16_Float, false,
			u8"SubsurfaceSeparableVHalfPipeline");
		_upsamplePipeline = makePipeline("PsSubsurfaceUpsample", kSceneColorHdrFormat, true, u8"SubsurfaceUpsamplePipeline");
	}

	SubsurfaceScatteringPass::~SubsurfaceScatteringPass()
	{
	}

	float SubsurfaceScatteringPass::CurrentAmbientTransmission()
	{
		return (std::max)(GCVarSssAmbientTransmission.Get(), 0.0f);
	}

	float SubsurfaceScatteringPass::CurrentMaxRadiusU()
	{
		return std::clamp(GCVarSssMaxRadiusU.Get(), 0.5f, 0.995f);
	}

	SubsurfaceBlurSettings SubsurfaceScatteringPass::CurrentBlurSettings(const bool temporalAccumulation)
	{
		return ResolveBlurSettings(GCVarSssQuality.Get(), GCVarSssMethod.Get(), GCVarSssSamples.Get(),
			GCVarSssSamplesPerPixel.Get(), GCVarSssSeparableFollowSurface.Get(), temporalAccumulation);
	}

	SubsurfaceBlurSettings SubsurfaceScatteringPass::ResolveBlurSettings(const int32_t quality, const int32_t method,
		const int32_t samplesOverride, const float samplesPerPixel, const float followSurface,
		const bool temporalAccumulation) noexcept
	{
		// 段の表(§8.8)。段 0 は半解像度(ぼかしを半解像度で行い、アップサンプルで加算する)。
		struct Tier final
		{
			bool separable;
			uint32_t maxSamples;
			uint32_t thicknessTaps;
		};
		constexpr Tier kTiers[4]{
			{ true, 24, 1 },
			{ true, 24, 4 },
			{ false, 24, 4 },
			{ false, 48, 9 },
		};
		const int32_t tierIndex{ std::clamp(quality, 0, 3) };
		const Tier& tier{ kTiers[tierIndex] };

		SubsurfaceBlurSettings settings{};
		// 円盤のノイズは時間方向の蓄積で収束させる前提。蓄積が走らないビューでは段に関わらず分離型(乱数を使わない)。
		settings.separable = method == 1 || (method != 0 && (tier.separable || !temporalAccumulation));
		settings.maxSamples = static_cast<uint32_t>(std::clamp(samplesOverride > 0 ? samplesOverride : static_cast<int32_t>(tier.maxSamples), 1, 128));
		settings.samplesPerPixel = (std::max)(samplesPerPixel, 0.0f);
		// 核の組: 段 0 だけ片側 5、それ以外(段 1 と、段 2・3 から落ちてきたとき)は片側 8。
		const bool lowKernel{ tierIndex == 0 };
		settings.kernelBase = lowKernel ? kSubsurfaceKernelBaseLow : kSubsurfaceKernelBaseHigh;
		settings.kernelTaps = lowKernel ? kSubsurfaceKernelTapsLow : kSubsurfaceKernelTapsHigh;
		settings.followSurface = (std::max)(followSurface, 0.0f);
		settings.thicknessTaps = tier.thicknessTaps;
		settings.halfResolution = tierIndex == 0;
		return settings;
	}

	SubsurfaceProfileGpu SubsurfaceScatteringPass::CurrentProfileGpu()
	{
		// CVar に無い項目(境界の色・透過の色/法線の歪み・アルベドの掛け方)は SubsurfaceProfileGpu の既定値 = v1 と同じ見た目。
		const SubsurfaceProfile profile{ CurrentProfile() };
		SubsurfaceProfileGpu gpu{};
		gpu.diffusionDistance[0] = profile.diffusionDistanceWs.GetX();
		gpu.diffusionDistance[1] = profile.diffusionDistanceWs.GetY();
		gpu.diffusionDistance[2] = profile.diffusionDistanceWs.GetZ();
		gpu.transmission = profile.transmissionScale;
		gpu.thicknessScale = profile.thicknessScaleWs;
		gpu.shadowThickness = profile.shadowThicknessScale;
		gpu.roughness0 = profile.specularLobe.GetX();
		gpu.roughness1 = profile.specularLobe.GetY();
		gpu.lobeMix = profile.specularLobe.GetZ();
		return gpu;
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

	void SubsurfaceScatteringPass::AddPass(RenderGraph& graph, const RenderView& view,
		RGTextureHandle sceneColor, RGTextureHandle sssDiffuse,
		RGTextureHandle gbufferBaseColor, RGTextureHandle gbufferRoughnessMetallic, RGTextureHandle sceneDepth,
		const uint32_t temporalNoiseIndex, const uint32_t profileBufferSrv, const uint32_t kernelBufferSrv,
		const SubsurfaceBlurSettings& settings)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// 射影から深度線形化と tanHalfFov を取る(SSAOPass::UpdateGtaoConstants と同じ規約。
		// 無限遠 reverse-Z: viewZ = mul / (add - depth) = near / depth)。
		const Matrix44f& proj{ view.ViewToClip() };
		const float depthLinearizeMul{ -proj.GetColumn(3).GetZ() };
		float depthLinearizeAdd{ proj.GetColumn(2).GetZ() };
		if (depthLinearizeMul * depthLinearizeAdd < 0.0f)
		{
			depthLinearizeAdd = -depthLinearizeAdd;
		}
		const SubsurfaceProfile profile{ CurrentProfile() };

		// 入力の添字(テクスチャ・核)以外は全パス共通。
		sssgen::gSssCB base{};
		base.width = width;
		base.height = height;
		base.sampleCount = settings.maxSamples;
		base.samplesPerPixel = settings.samplesPerPixel;
		base.depthLinearizeMul = depthLinearizeMul;
		base.depthLinearizeAdd = depthLinearizeAdd;
		base.maxRadiusU = CurrentMaxRadiusU();
		base.depthRejectScale = (std::max)(GCVarSssDepthReject.Get(), 0.1f);
		base.tanHalfFov = Vector2f{ 1.0f / ProjectionScaleX(proj), 1.0f / ProjectionScaleY(proj) };
		base.noiseFrameIndex = temporalNoiseIndex;
		base.profileBufferIndex = profileBufferSrv; // ゼロ初期化は有効 index 0 なので必ず明示する
		base.diffusionDistanceWs = profile.diffusionDistanceWs;
		base.kernelBufferIndex = kernelBufferSrv;
		base.kernelBase = settings.kernelBase;
		base.kernelTaps = settings.kernelTaps;
		base.followSurface = settings.followSurface;
		const uint32_t tilesX{ (width + kSubsurfaceScatteringPassTileSize - 1) / kSubsurfaceScatteringPassTileSize };
		const uint32_t tilesY{ (height + kSubsurfaceScatteringPassTileSize - 1) / kSubsurfaceScatteringPassTileSize };
		base.tilesX = tilesX;

		// 肌のあるタイル(16×16)の一覧と間接描画の引数。ぼかしのパスはこのタイルの四角形だけを描く(肌の無い画面で PS を走らせない)。
		rhi::BufferDesc tileListDesc{};
		tileListDesc.sizeInBytes = static_cast<uint64_t>(tilesX) * tilesY * 4;
		tileListDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		tileListDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle tileList{ graph.CreateBuffer(u8"SssTileList", tileListDesc) };
		rhi::BufferDesc tileArgsDesc{};
		tileArgsDesc.sizeInBytes = 16;
		tileArgsDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::Indirect;
		tileArgsDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle tileArgs{ graph.CreateBuffer(u8"SssTileArgs", tileArgsDesc) };
		struct TilesData
		{
			RGTextureSRV baseColor{};
			RGTextureSRV depth{};
			RGBufferWriteAccess tileList{};
			RGBufferWriteAccess tileArgs{};
		};
		(void)graph.AddComputePass<TilesData>(u8"Passes.SubsurfaceScattering.TilesClear",
			[&](ComputePassBuilder& builder, TilesData& passData)
			{
				passData.tileArgs = builder.Write(tileArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _tilesClearPipeline, base](
				const RenderGraphRegistry& registry, const TilesData& passData, rhi::CommandContext& commandContext)
			{
				sssgen::gSssCB constants{ base };
				constants.sssDiffuseIndex = rhi::InvalidBindlessIndex;
				constants.baseColorIndex = rhi::InvalidBindlessIndex;
				constants.rmIndex = rhi::InvalidBindlessIndex;
				constants.depthIndex = rhi::InvalidBindlessIndex;
				constants.tileListIndex = rhi::InvalidBindlessIndex;
				constants.tileArgsIndex = registry.GetUavIndex(passData.tileArgs);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(1, 1, 1);
			});
		(void)graph.AddComputePass<TilesData>(u8"Passes.SubsurfaceScattering.Tiles",
			[&](ComputePassBuilder& builder, TilesData& passData)
			{
				passData.baseColor = builder.Read(graph.CreateSRV(gbufferBaseColor), rhi::PipelineAccess::SrvCompute);
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvCompute);
				passData.tileList = builder.Write(tileList, rhi::PipelineAccess::UavCompute);
				passData.tileArgs = builder.ReadWrite(tileArgs, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _tilesPipeline, base, tilesX, tilesY](
				const RenderGraphRegistry& registry, const TilesData& passData, rhi::CommandContext& commandContext)
			{
				sssgen::gSssCB constants{ base };
				constants.sssDiffuseIndex = rhi::InvalidBindlessIndex;
				constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
				constants.rmIndex = rhi::InvalidBindlessIndex;
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.tileListIndex = registry.GetUavIndex(passData.tileList);
				constants.tileArgsIndex = registry.GetUavIndex(passData.tileArgs);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(tilesX, tilesY, 1);
			});

		struct SssPassData
		{
			RGTextureSRV input{};
			RGTextureSRV baseColor{};
			RGTextureSRV rm{};
			RGTextureSRV depth{};
			RGBufferReadAccess tileList{};
			RGBufferReadAccess tileArgs{};
		};
		// 1 回ぶんの全画面パス(input をぼかして target へ描く)。
		const auto addBlur = [&](const char8_t* name, const rhi::PipelineHandle pipeline, const RGTextureHandle input,
			const RGTextureHandle target, const rhi::RenderTargetAction action, const uint32_t outputScale = 1, const uint32_t inputDivisor = 1)
		{
			(void)graph.AddRasterPass<SssPassData>(name,
				[&](RasterPassBuilder& builder, SssPassData& passData)
				{
					passData.input = builder.Read(graph.CreateSRV(input), rhi::PipelineAccess::SrvPixel);
					passData.baseColor = builder.Read(graph.CreateSRV(gbufferBaseColor), rhi::PipelineAccess::SrvPixel);
					passData.rm = builder.Read(graph.CreateSRV(gbufferRoughnessMetallic), rhi::PipelineAccess::SrvPixel);
					passData.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvPixel);
					passData.tileList = builder.Read(tileList, rhi::PipelineAccess::SrvNonPixel);
					passData.tileArgs = builder.Read(tileArgs, rhi::PipelineAccess::IndirectArgs);
					(void)builder.UseColorTarget(graph.CreateRTV(target), action);
				},
				[device = &_device, pipeline, viewConstantsVa = view.ViewConstants(), base, outputScale, inputDivisor](
					const RenderGraphRegistry& registry, const SssPassData& passData, rhi::CommandContext& commandContext)
				{
					sssgen::gSssCB constants{ base };
					constants.outputScale = outputScale;
					constants.inputDivisor = inputDivisor;
					constants.sssDiffuseIndex = registry.GetSrvIndex(passData.input);
					constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
					constants.rmIndex = registry.GetSrvIndex(passData.rm);
					constants.depthIndex = registry.GetSrvIndex(passData.depth);
					constants.tileListIndex = registry.GetSrvIndex(passData.tileList);
					constants.tileArgsIndex = rhi::InvalidBindlessIndex;
					commandContext.SetPipeline(pipeline);
					SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView
					UploadPassConstants(*device, commandContext, constants);
					commandContext.DrawIndirect(registry.GetBuffer(passData.tileArgs), 0, 1); // 肌のあるタイルの四角形
				});
		};

		// 分離型は核(プロファイルごとに CPU で事前積分)が要る。核が無い(表が未転送・scene 無し)なら円盤で描く。
		const bool separable{ settings.separable && kernelBufferSrv != rhi::InvalidBindlessIndex
			&& profileBufferSrv != rhi::InvalidBindlessIndex && settings.kernelTaps > 0 };
		// 半解像度(段 0): ぼかしを半解像度の中間へ(アルベドを掛けない。a = 1 = 肌)、アップサンプルで全解像度のアルベドを掛けて加算。
		// 半解像度の描画先の画素は全解像度の偶数画素を代表にする(width/2 を切り捨てる = 右・下の奇数列は最後のテクセルへ寄る)。
		const bool half{ settings.halfResolution && width >= 2 && height >= 2 };
		const uint32_t blurScale{ half ? 2u : 1u };
		rhi::TextureDesc intermediateDesc{};
		intermediateDesc.width = width / blurScale;
		intermediateDesc.height = height / blurScale;
		intermediateDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		intermediateDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		RGTextureHandle halfResult{};
		if (!separable)
		{
			if (!half)
			{
				addBlur(u8"Passes.SubsurfaceScattering", _diskPipeline, sssDiffuse, sceneColor, rhi::RenderTargetAction::Load_Store);
				return;
			}
			halfResult = graph.CreateTexture(u8"SssHalfResult", intermediateDesc);
			addBlur(u8"Passes.SubsurfaceScattering.DiskHalf", _diskHalfPipeline, sssDiffuse, halfResult, rhi::RenderTargetAction::Clear_Store, 2, 1);
		}
		else
		{
			// 横: 分離バッファ → 中間(0 でクリア。非肌は discard で 0 のまま)。縦: 中間 → シーンカラーへ加算(半解像度なら中間へ)。
			const RGTextureHandle intermediate{ graph.CreateTexture(u8"SssSeparableIntermediate", intermediateDesc) };
			addBlur(u8"Passes.SubsurfaceScattering.SeparableH", _separableHPipeline, sssDiffuse, intermediate,
				rhi::RenderTargetAction::Clear_Store, blurScale, 1);
			if (!half)
			{
				addBlur(u8"Passes.SubsurfaceScattering.SeparableV", _separableVPipeline, intermediate, sceneColor,
					rhi::RenderTargetAction::Load_Store);
				return;
			}
			halfResult = graph.CreateTexture(u8"SssHalfResult", intermediateDesc);
			addBlur(u8"Passes.SubsurfaceScattering.SeparableVHalf", _separableVHalfPipeline, intermediate, halfResult,
				rhi::RenderTargetAction::Clear_Store, 2, 2);
		}
		addBlur(u8"Passes.SubsurfaceScattering.Upsample", _upsamplePipeline, halfResult, sceneColor, rhi::RenderTargetAction::Load_Store, 1, 2);
	}
}
