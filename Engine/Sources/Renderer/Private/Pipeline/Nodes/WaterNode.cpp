#include "WaterNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "ShadowNode.h"
#include "SkyNode.h"

#include "../../Shadow/CascadedShadowRenderer.h"
#include "../../Shadow/LocalShadowRenderer.h"
#include <ZnRenderer/OceanFeature.h>
#include <ZnRenderer/RiverFeature.h>
#include <ZnCore/Math/Frustum.h>
#include <Passes/OceanSceneCopy.CsOceanSceneCopy.g.h>

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PsoCache.h>

namespace zen
{
	namespace
	{
		// LightingPassConstants.waterFlags(SceneLighting.slang の kWaterFlag* と同値)。
		constexpr uint32_t kWaterFlagAerialPerspective{ 1u << 0 };
		constexpr uint32_t kWaterFlagHiZ{ 1u << 1 };
	}

	void WaterNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeTransparents, 10)
			.Requires<DrawListsProduct>().Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<ShadowMapsProduct>()
			.Requires<ClusterGridProduct>().Requires<SunTransmittanceProduct>().Requires<LightInputsProduct>()
			.Optional<FogVolumeProduct>().Optional<CloudShadowProduct>().Optional<PathTracerStateProduct>()
			.Optional<SkyLutsProduct>().Optional<ProbeBakeProduct>()
			.Modifies<SceneColorProduct>().ModifiesIfPresent<VelocityProduct>();
	}

	WaterNode::WaterNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
		, _hzb{ context.device, context.shaders, context.psoCache }
	{
		rhi::ComputePipelineDesc copyDesc{};
		copyDesc.computeShader = context.shaders.GetBytecode("Passes.OceanSceneCopy", "CsOceanSceneCopy");
		copyDesc.debugName = u8"OceanSceneCopyPipeline";
		_oceanSceneCopyPipeline = context.psoCache.GetOrCreate(copyDesc);
	}

	WaterNode::~WaterNode()
	{
		if (_oceanSceneColorCopy.IsValid())
		{
			_device.DestroyTexture(_oceanSceneColorCopy);
		}
		if (_oceanSceneDepthCopy.IsValid())
		{
			_device.DestroyTexture(_oceanSceneDepthCopy);
		}
	}

	void WaterNode::PrepareView(RenderFrame& ctx)
	{
		const SunTransmittanceProduct::Type& sunTransmittance{ ctx.Read<SunTransmittanceProduct>() };
		const FogVolumeProduct::Type fogVolume{ OptionalProduct<FogVolumeProduct>(ctx) };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };

		if (ctx.scene == nullptr)
		{
			return;
		}
		// 海洋: Terrain と同じ位置・同じフレームグローバル契約(FFT → 全ノード頂点生成)。
		OceanFeature& ocean{ scene->GetOceanFeature() };
		RiverFeature& river{ scene->GetRiverFeature() };
		river.SetEnabled(GCVarRiver.Get() != 0); // 0 = 帯メッシュを解放(水パスの描画リストから消える)
		const bool riverActive{ GCVarRiver.Get() != 0 && !river.IsEmpty() };
		ocean.SetDebugView(static_cast<uint32_t>((std::max)(GCVarOceanDebugView.Get(), 0)));
		river.SetFlowBakeEnabled(GCVarRiverFlowBake.Get() != 0);
		river.SetDebugView(static_cast<uint32_t>((std::max)(GCVarRiverDebugView.Get(), 0)));
		river.SetProfileFlags(static_cast<uint32_t>((std::max)(GCVarRiverProfileDisable.Get(), 0)));
		// 計測用の表面評価の無効化(r.Ocean.ProfileDisable の 256 以上 = OceanShading.slang kOceanSurfaceProfile*)。
		ocean.SetSurfaceProfileFlags((static_cast<uint32_t>((std::max)(GCVarOceanProfileDisable.Get(), 0)) >> 8) & 0xFu);
		ocean.SetResolutionOverride(static_cast<uint32_t>((std::max)(GCVarOceanResolution.Get(), 0)));
		// Off の変化点で全ノードを即解放する(凍結した海面を残さない)。On 復帰は次の UpdateLod が再取得。
		ocean.SetEnabled(GCVarOcean.Get() != 0);
		// 半透明 forward(M2)⇔ 不透明 VisBuffer の切替(変化点で全ノード再取得)。
		ocean.SetTranslucentEnabled(GCVarOceanForward.Get() != 0);
		ocean.SetSkirtEnabled(GCVarOceanSkirt.Get() != 0);
		// 川(River.md): 海と同じ forward 入力 + シーンコピー。海が無くても川だけで作る。
		const bool oceanForward{ GCVarOcean.Get() != 0 && ocean.TranslucentEnabled() && !ocean.IsEmpty() };
		if (oceanForward || riverActive)
		{
			// forward の外部入力(不透明シーンコピー/太陽/スカイ IBL)。全て永続 SRV = packet の
			// 定数確定(このあとの AddPasses のヘッダ upload)後も有効。コピーの内容は
			// AddTranslucentPass 直前の CS が同フレーム内で書く。
			{
				EnsureOceanSceneCopy(view.Width(), view.Height());
				WaterForwardInputs inputs{};
				inputs.sceneColorCopySrv = _oceanSceneColorCopySrv;
				inputs.sceneDepthCopySrv = _oceanSceneDepthCopySrv;
				const DirectionalLightFeature& dirLights{ scene->GetDirectionalLightFeature() };
				inputs.dirLightBufferSrv = dirLights.LightCount() > 0 ? dirLights.BufferSrv() : rhi::InvalidBindlessIndex;
				inputs.dirLightCount = dirLights.LightCount();
				const SkyLightFeature& sky{ scene->GetSkyLightFeature() };
				const bool skyReady{ GCVarSkyLight.Get() != 0 && sky.IsReadyForSampling() };
				inputs.prefilteredEnvSrv = skyReady ? sky.PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex;
				inputs.envBrdfLutSrv = skyReady ? sky.EnvBrdfLutSrv() : rhi::InvalidBindlessIndex;
				inputs.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
				inputs.cameraNear = view.NearPlane();
				// 正射影(エディタ軸ペイン)は SV_Position.z が線形 reverse-Z = near/depth では復元できない。
				// OrthographicReverseRh: m[10] = 1/(far-near), m[14] = far/(far-near)(ShadowCascadeFit と同式)。
				{
					const Matrix44f& p{ view.ViewToClip() };
					const float invRange{ p.GetColumn(2).GetZ() };
					if (view.IsOrthographic() && invRange != 0.0f)
					{
						const float range{ 1.0f / invRange };
						inputs.orthoFar = p.GetColumn(3).GetZ() * range;
						inputs.orthoRange = range;
					}
				}
				inputs.fogVolumeSrv = fogVolume.integratedSrv;
				inputs.fogMaxDistance = fogVolume.maxDistance;
				inputs.sunTransmittance[0] = sunTransmittance.sea.GetX();
				inputs.sunTransmittance[1] = sunTransmittance.sea.GetY();
				inputs.sunTransmittance[2] = sunTransmittance.sea.GetZ();
				if (oceanForward)
				{
					ocean.SetForwardInputs(inputs);
				}
				if (riverActive)
				{
					river.SetForwardInputs(inputs);
					river.UploadParams(); // グラフごと(ペインで forward 入力が違う)
				}
			}
		}
		if (GCVarOcean.Get() != 0)
		{
			// cut を駆動するカメラはパースペクティブ view のみ(エディタの軸ペイン=正射影は hint を
			// 更新しない。sticky なので ortho ペインが先に描かれるフレームでも前回のメインカメラで
			// cut → 頂点生成の対が同じグラフ内で保たれる)。判定は GridPass と同じ m[11]==0。
			if (!view.IsOrthographic())
			{
				ocean.SetCameraHint(view.CameraPosition());
				// メッシュの画面密度: 高さ/2 × m11(= 1/tan(fovY/2))= 1 rad あたりではなく「tan 1 あたりの px」。内部解像度で測る。
				ocean.SetScreenDensity(0.5f * static_cast<float>(view.Height()) * view.ProjectionScaleY(),
					GCVarOceanMeshPixelsPerQuad.Get());
			}
			// 頂点生成の視錐台カリング(全 view の union。正射影ペインも登録 = そのペインに映るノードは生成される)。
			ocean.AddViewFrustum(view.FrameIndex(), Frustum::FromViewProjection<DepthConvention::Reversed>(view.ViewProj()));
			ocean.SetQuality(static_cast<uint32_t>(std::clamp(GCVarOceanQuality.Get(), 0, 2)));
			ocean.UpdateLod(view.FrameIndex());
			ocean.AddPasses(graph, view.FrameIndex(), view.TimeSecondsPrecise());
		}
	}

	void WaterNode::BuildGraph(RenderFrame& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const SunTransmittanceProduct::Type& sunTransmittance{ ctx.Read<SunTransmittanceProduct>() };
		const ShadowMapsProduct::Type& shadowMaps{ ctx.Read<ShadowMapsProduct>() };
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const ClusteredLightGrid& clusterGridProduct{ ctx.Read<ClusterGridProduct>() };
		const CloudShadowMapOutput cloudShadowProduct{ OptionalProduct<CloudShadowProduct>(ctx) };
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const RGTextureHandle velocityProduct{ OptionalProduct<VelocityProduct>(ctx) };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };
		const SkyLutsProduct::Type skyLuts{ OptionalProduct<SkyLutsProduct>(ctx) };
		CascadedShadowRenderer* const shadowRenderer{ shadowMaps.csmRenderer };
		LocalShadowRenderer* const localShadowRenderer{ shadowMaps.localRenderer };

		// 水面 forward(Ocean.md): 深度 + velocity を書く準不透明。太陽の CSM/雲影とクラスタのローカルライトを
		// 遅延ライティングと同じ b2(LightingPassConstants)で受ける = 不透明と同じ照明資源(AAA の forward+)。
		if (pathTracerActive || drawLists.water.empty() || !velocityProduct.IsValid())
		{
			return;
		}
		// ---- 海洋 forward の不透明シーンコピー(屈折の背景 + 水厚)。パスの直前に CS で永続テクスチャへ。 ----
		RGTextureHandle oceanCopyColor{};
		RGTextureHandle oceanCopyDepth{};
		const bool riverActive{ ctx.scene != nullptr && GCVarRiver.Get() != 0 && !ctx.scene->GetRiverFeature().IsEmpty() };
		if (ctx.scene != nullptr && _oceanSceneColorCopy.IsValid()
			&& ((GCVarOcean.Get() != 0 && !ctx.scene->GetOceanFeature().IsEmpty()) || riverActive))
		{
			constexpr rhi::PipelineAccess kCopySteady{ rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvPixel };
			const rhi::PipelineAccess current{ _oceanCopyWritten ? kCopySteady : rhi::PipelineAccess::Undefined };
			oceanCopyColor = ctx.graph.ImportTexture(u8"OceanSceneColorCopy", _oceanSceneColorCopy,
				_device.GetTextureDesc(_oceanSceneColorCopy), current, kCopySteady);
			oceanCopyDepth = ctx.graph.ImportTexture(u8"OceanSceneDepthCopy", _oceanSceneDepthCopy,
				_device.GetTextureDesc(_oceanSceneDepthCopy), current, kCopySteady);
			_oceanCopyWritten = true;

			struct OceanSceneCopyData final
			{
				RGTextureSRV color{};
				RGTextureSRV depth{};
				RGTextureUAV dstColor{};
				RGTextureUAV dstDepth{};
			};
			const uint32_t width{ _oceanCopyWidth };
			const uint32_t height{ _oceanCopyHeight };
			rhi::Device* const device{ &_device };
			const rhi::PipelineHandle pipeline{ _oceanSceneCopyPipeline };
			(void)ctx.graph.AddComputePass<OceanSceneCopyData>(u8"OceanSceneCopy",
				[&](ComputePassBuilder& builder, OceanSceneCopyData& data)
				{
					data.color = builder.Read(ctx.graph.CreateSRV(sceneColorIn), rhi::PipelineAccess::SrvCompute);
					data.depth = builder.Read(ctx.graph.CreateSRV(sceneDepthIn), rhi::PipelineAccess::SrvCompute);
					data.dstColor = builder.Write(ctx.graph.CreateUAV(oceanCopyColor));
					data.dstDepth = builder.Write(ctx.graph.CreateUAV(oceanCopyDepth));
				},
				[device, pipeline, width, height](const RenderGraphRegistry& registry,
					const OceanSceneCopyData& data, rhi::CommandContext& commandContext)
				{
					shadergen::gOceanSceneCopyCB constants{};
					constants.colorSrv = registry.GetSrvIndex(data.color);
					constants.depthSrv = registry.GetSrvIndex(data.depth);
					constants.colorUav = registry.GetUavIndex(data.dstColor);
					constants.depthUav = registry.GetUavIndex(data.dstDepth);
					constants.width = width;
					constants.height = height;
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Dispatch((width + 7) / 8, (height + 7) / 8, 1);
				});
		}

		RenderGraph& graph{ ctx.graph };
		// ---- 水面 SSR の Hi-Z(不透明深度。水パスが深度を書く前に積む = 水面を含まない)。SsrPass と同じ Max 縮小 ----
		const uint32_t viewWidth{ ctx.view.Width() };
		const uint32_t viewHeight{ ctx.view.Height() };
		const uint32_t hzbWidth{ HzbPass::HalfDimension(viewWidth) };
		const uint32_t hzbHeight{ HzbPass::HalfDimension(viewHeight) };
		const uint16_t hzbMips{ HzbPass::ComputeLevelCount(viewWidth, viewHeight) };
		// ---- 水面 SSR の歩数予算(r.Ocean.Quality の段階をピクセル側にも通す)。品質を下げても反射だけは
		//      常に最大歩数、という状態を無くす。0 = トレースしない(IBL のみ)= 反射のコスト比較ができる ----
		const int quality{ std::clamp(GCVarOceanQuality.Get(), 0, 2) };
		const bool reflectionEnabled{ GCVarOceanReflection.Get() != 0 };
		const uint32_t ssrHiZSteps{ reflectionEnabled ? (quality >= 2 ? 48u : (quality == 1 ? 32u : 16u)) : 0u };
		const uint32_t ssrLinearSteps{ reflectionEnabled ? (quality >= 2 ? 24u : (quality == 1 ? 16u : 10u)) : 0u };
		// 計測用の要素別無効化(r.Ocean.ProfileDisable。SceneLighting.slang kWaterFlagProfile* = ビット << 8)。
		const uint32_t profileDisable{ static_cast<uint32_t>((std::max)(GCVarOceanProfileDisable.Get(), 0)) & 0xFFu };
		RGTextureHandle waterHzb{};
		// Hi-Z の読み手は水面 SSR だけ。反射 OFF で積むと読み宣言が残って graph の自動除去が効かない。
		if (reflectionEnabled && GCVarOceanHiZ.Get() != 0 && oceanCopyDepth.IsValid())
		{
			rhi::TextureDesc hzbDesc{};
			hzbDesc.width = hzbWidth;
			hzbDesc.height = hzbHeight;
			hzbDesc.format = rhi::TextureFormat::R32_Float;
			hzbDesc.numMipLevels = static_cast<uint8_t>(hzbMips);
			hzbDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			waterHzb = graph.CreateTexture(u8"WaterHzb", hzbDesc);
			_hzb.AddPassInto(graph, sceneDepthIn, viewWidth, viewHeight, waterHzb, hzbMips, SpdReduction::Max);
		}
		const RGTextureHandle apLut{ GCVarOceanAerialPerspective.Get() != 0 ? skyLuts.aerialPerspective : RGTextureHandle{} };
		const ShadowOutput& sunShadow{ shadowMaps.sun };
		const LocalShadowOutput& localShadow{ shadowMaps.local };
		const CloudShadowMapOutput cloudShadow{ cloudShadowProduct };
		const ClusteredLightGrid clusterGrid{ clusterGridProduct };
		const PointLightFeature* const pointLights{ lightInputs.pointLights };
		const SpotLightFeature* const spotLights{ lightInputs.spotLights };
		const DirectionalLightFeature* const directionalLights{ lightInputs.directionalLights };
		ShadowLightingParams shadowParams{ MakeShadowLightingParams(*shadowRenderer, *localShadowRenderer, 0u) };
		const FarShadowOutput& farShadow{ shadowMaps.farShadow };
		ApplyFarShadowLightingParams(shadowParams, farShadow); // 水面も遠景影を受ける(不透明面と同じ)
		const uint32_t skyIrradianceShSrv{ lightInputs.skyIrradianceShSrv };
		const uint32_t prefilteredEnvSrv{ lightInputs.prefilteredEnvSrv };
		const uint32_t envBrdfLutSrv{ lightInputs.envBrdfLutSrv };
		const uint32_t reflectionProbeBufferSrv{ lightInputs.reflectionProbeBufferSrv };
		const uint32_t reflectionProbeCount{ lightInputs.reflectionProbeCount };
		// 適応プローブボリューム GI(gi.bakevolume): 遅延ライティングと同じく完了時だけ供給(未ベイク / 生成ノード無し = 無効値)。
		// 水の拡散の環境光は遅延と同じ「プローブ → 空 SH → 0」(SceneLighting.EvaluateAmbientDiffuseBase)。
		const ProbeVolumeLightingParams probeParams{ MakeProbeVolumeLightingParams(OptionalProduct<ProbeBakeProduct>(ctx).volume) };

		struct WaterPassData final
		{
			RGTextureHandle output{};
			RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
			RGBufferReadAccess shadowFit{};
			RGTextureSRV farShadowMap{};
			RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
			RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
			RGTextureSRV cloudShadow{};
			RGBufferReadAccess clusterLightCount{};
			RGBufferReadAccess clusterLightIndices{};
			RGBufferReadAccess clusterProbeCount{};   // 反射プローブのクラスタ割り当て(probesValid 時)
			RGBufferReadAccess clusterProbeIndices{};
			RGTextureSRV hzb{};                       // 水面 SSR の Hi-Z(任意)
			RGTextureSRV aerialPerspective{};         // 大気パースペクティブ LUT(任意)
			Span<const DrawPacket> packets{};
		};
		const WaterPassData& pass{ graph.AddRasterPass<WaterPassData>(
			u8"Water",
			[&](RasterPassBuilder& builder, WaterPassData& passData)
			{
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColorIn), rhi::RenderTargetAction::Load_Store);
				(void)builder.UseColorTarget(graph.CreateRTV(velocityProduct), rhi::RenderTargetAction::Load_Store);
				(void)builder.UseDepthTarget(graph.CreateDSV(sceneDepthIn), rhi::DepthStencilTargetAction::Load_Store, 0.0f, /*readOnly=*/false);
				if (oceanCopyColor.IsValid())
				{
					(void)builder.Read(graph.CreateSRV(oceanCopyColor), rhi::PipelineAccess::SrvPixel);
					(void)builder.Read(graph.CreateSRV(oceanCopyDepth), rhi::PipelineAccess::SrvPixel);
				}
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					passData.shadowMaps[i] = builder.Read(graph.CreateSRV(sunShadow.maps[i]), rhi::PipelineAccess::SrvPixel);
				}
				if (sunShadow.fitBuffer.IsValid())
				{
					passData.shadowFit = builder.Read(sunShadow.fitBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (farShadow.valid) // 遠景影(地形カスケード)
				{
					passData.farShadowMap = builder.Read(graph.CreateSRV(farShadow.map), rhi::PipelineAccess::SrvPixel);
				}
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					passData.spotShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.spotMaps[i]), rhi::PipelineAccess::SrvPixel);
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						passData.pointShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.pointMaps[i]), rhi::PipelineAccess::SrvPixel);
					}
				}
				if (cloudShadow.valid)
				{
					passData.cloudShadow = builder.Read(graph.CreateSRV(cloudShadow.map), rhi::PipelineAccess::SrvPixel);
				}
				if (clusterGrid.valid)
				{
					passData.clusterLightCount = builder.Read(clusterGrid.lightCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterLightIndices = builder.Read(clusterGrid.lightIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (clusterGrid.probesValid)
				{
					passData.clusterProbeCount = builder.Read(clusterGrid.probeCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterProbeIndices = builder.Read(clusterGrid.probeIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (waterHzb.IsValid())
				{
					passData.hzb = builder.Read(graph.CreateSRV(waterHzb), rhi::PipelineAccess::SrvPixel);
				}
				if (apLut.IsValid())
				{
					passData.aerialPerspective = builder.Read(graph.CreateSRV(apLut), rhi::PipelineAccess::SrvPixel);
				}
				passData.packets = drawLists.water;
			},
			[device = &_device, pointLights, spotLights, directionalLights, cloudShadow, sunShadow, localShadow,
				shadowParams, clusterGrid, sunTransmittance = sunTransmittance.camera,
				skyIrradianceShSrv, prefilteredEnvSrv, envBrdfLutSrv, reflectionProbeBufferSrv, reflectionProbeCount, probeParams,
				hzbWidth, hzbHeight, hzbMips, viewWidth, viewHeight, ssrHiZSteps, ssrLinearSteps, profileDisable](
				const RenderGraphRegistry& registry, const WaterPassData& passData, rhi::CommandContext& commandContext)
			{
				// b2 = 遅延ライティングと同じ LightingPassConstants(水が使う項目だけ充填。他は無効 index)。
				shadergen::gLightingConstantsCB constants{};
				constants.baseColorIndex = rhi::InvalidBindlessIndex;
				constants.normalIndex = rhi::InvalidBindlessIndex;
				constants.rmIndex = rhi::InvalidBindlessIndex;
				constants.depthIndex = rhi::InvalidBindlessIndex;
				constants.ssaoIndex = rhi::InvalidBindlessIndex;
				constants.gbufferEmissiveIndex = rhi::InvalidBindlessIndex; // G-Buffer3 を読まないパス(GBufferEmissiveAoUnlit.md)
				constants.sssDiffuseUavIndex = rhi::InvalidBindlessIndex;
				constants.sssProfileBufferIndex = rhi::InvalidBindlessIndex; // プロファイルの表なし = パス定数の既定
				constants.hairShadowTileCount = 0u; // 髪の影は非対象(StrandHair.md §6.4)
				constants.hairShadowTilesIndex = rhi::InvalidBindlessIndex;
				constants.hairShadowDepthIndex = rhi::InvalidBindlessIndex;
				constants.hairShadowLayersIndex = rhi::InvalidBindlessIndex;
				// スカイ IBL + ローカル反射プローブ(遅延と同じ配列 / クラスタ割り当て。水の反射階層 = プローブ > スカイ)。
				constants.skyIrradianceShIndex = skyIrradianceShSrv;
				constants.prefilteredEnvIndex = prefilteredEnvSrv;
				constants.envBrdfLutIndex = envBrdfLutSrv;
				constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
				constants.reflectionProbeBufferIndex = reflectionProbeBufferSrv;
				constants.reflectionProbeCount = reflectionProbeCount;
				constants.clusterProbeCountIndex = passData.clusterProbeCount.IsValid()
					? registry.GetSrvIndex(passData.clusterProbeCount) : rhi::InvalidBindlessIndex;
				constants.clusterProbeIndicesIndex = passData.clusterProbeIndices.IsValid()
					? registry.GetSrvIndex(passData.clusterProbeIndices) : rhi::InvalidBindlessIndex;
				constants.maxProbesPerCluster = clusterGrid.maxProbesPerCluster;
				constants.ssrReflectionIndex = rhi::InvalidBindlessIndex;
				FillProbeVolumeLightingConstants(constants, probeParams);
				constants.directionalLightBufferIndex = directionalLights != nullptr ? directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.directionalLightCount = directionalLights != nullptr ? directionalLights->LightCount() : 0u;
				constants.sunTransmittance = sunTransmittance;
				constants.pointLightBufferIndex = pointLights != nullptr ? pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.pointLightCount = pointLights != nullptr ? pointLights->LightCount() : 0u;
				constants.spotLightBufferIndex = spotLights != nullptr ? spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.spotLightCount = spotLights != nullptr ? spotLights->LightCount() : 0u;
				constants.cloudShadowMapIndex = rhi::InvalidBindlessIndex;
				if (cloudShadow.valid && passData.cloudShadow.IsValid())
				{
					constants.cloudShadowMapIndex = registry.GetSrvIndex(passData.cloudShadow);
					constants.cloudShadowCenterWs = cloudShadow.centerWs;
					constants.cloudShadowAxisU = cloudShadow.axisU;
					constants.cloudShadowAxisV = cloudShadow.axisV;
					constants.cloudShadowInvExtentWs = 1.0f / (std::max)(cloudShadow.extentWs, 1.0e-3f);
				}
				if (clusterGrid.valid)
				{
					constants.useClusters = 1u;
					constants.clusterLightCountIndex = registry.GetSrvIndex(passData.clusterLightCount);
					constants.clusterLightIndicesIndex = registry.GetSrvIndex(passData.clusterLightIndices);
					constants.maxLightsPerCluster = clusterGrid.maxLightsPerCluster;
					constants.clusterGridX = clusterGrid.gridX;
					constants.clusterGridY = clusterGrid.gridY;
					constants.clusterGridZ = clusterGrid.gridZ;
					constants.clusterTileSizePx = clusterGrid.tileSizePx;
					constants.clusterScreenWidth = clusterGrid.screenWidth;
					constants.clusterScreenHeight = clusterGrid.screenHeight;
					constants.clusterZNear = clusterGrid.zNear;
					constants.clusterZFar = clusterGrid.zFar;
				}
				ShadowLightingSrvs shadowSrvs{};
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					shadowSrvs.cascades[i] = registry.GetSrvIndex(passData.shadowMaps[i]);
				}
				shadowSrvs.fit = passData.shadowFit.IsValid() ? registry.GetSrvIndex(passData.shadowFit) : rhi::InvalidBindlessIndex;
				shadowSrvs.farShadow = passData.farShadowMap.IsValid() ? registry.GetSrvIndex(passData.farShadowMap) : rhi::InvalidBindlessIndex;
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					shadowSrvs.spots[i] = registry.GetSrvIndex(passData.spotShadowMaps[i]);
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						shadowSrvs.points[i] = registry.GetSrvIndex(passData.pointShadowMaps[i]);
					}
				}
				FillShadowLightingConstants(constants, sunShadow, localShadow, shadowSrvs, shadowParams);
				// 水パス専用欄: Hi-Z(SSR)と大気パースペクティブ LUT(transient = ここでしか index が確定しない)。
				constants.waterFlags = 0u;
				constants.waterApLutIndex = rhi::InvalidBindlessIndex;
				constants.waterHzbIndex = rhi::InvalidBindlessIndex;
				if (passData.hzb.IsValid())
				{
					constants.waterFlags |= kWaterFlagHiZ;
					constants.waterHzbIndex = registry.GetSrvIndex(passData.hzb);
					constants.waterHzbWidth = hzbWidth;
					constants.waterHzbHeight = hzbHeight;
					constants.waterHzbMipCount = hzbMips;
				}
				if (passData.aerialPerspective.IsValid())
				{
					constants.waterFlags |= kWaterFlagAerialPerspective;
					constants.waterApLutIndex = registry.GetSrvIndex(passData.aerialPerspective);
				}
				constants.waterFlags |= profileDisable << 8;
				constants.waterScreenWidth = static_cast<float>(viewWidth);
				constants.waterScreenHeight = static_cast<float>(viewHeight);
				constants.waterSsrHiZSteps = ssrHiZSteps;
				constants.waterSsrLinearSteps = ssrLinearSteps;
				UploadPassConstants(*device, commandContext, constants); // b2(packet は b0/b1 だけを設定する)
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };
		ctx.Write<SceneColorProduct>(pass.output);
	}

	void WaterNode::EnsureOceanSceneCopy(const uint32_t width, const uint32_t height)
	{
		if (width == 0 || height == 0 || (width == _oceanCopyWidth && height == _oceanCopyHeight))
		{
			return;
		}
		if (_oceanSceneColorCopy.IsValid())
		{
			_device.DestroyTexture(_oceanSceneColorCopy);
		}
		if (_oceanSceneDepthCopy.IsValid())
		{
			_device.DestroyTexture(_oceanSceneDepthCopy);
		}
		const auto make{ [&](const rhi::TextureFormat format, const char8_t* name) {
			rhi::TextureCreateDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = name;
			return _device.CreateTexture(desc);
		} };
		_oceanSceneColorCopy = make(rhi::TextureFormat::R16G16B16A16_Float, u8"OceanSceneColorCopy");
		_oceanSceneDepthCopy = make(rhi::TextureFormat::R32_Float, u8"OceanSceneDepthCopy");
		_oceanSceneColorCopySrv = _device.GetSrvIndex(_oceanSceneColorCopy);
		_oceanSceneDepthCopySrv = _device.GetSrvIndex(_oceanSceneDepthCopy);
		_oceanCopyWidth = width;
		_oceanCopyHeight = height;
		_oceanCopyWritten = false;
	}

}
