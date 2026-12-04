#include "PipelineSteps.h"
#include "PipelineCommon.h"
#include "FrameBlackboardTypes.h"

#include "../Shadow/CascadedShadowRenderer.h"
#include "../Shadow/LocalShadowRenderer.h"
#include "../RayTracing/GiProbeVolume.h"
#include "../GBuffer/GBufferPass.h"
#include "../Sky/VolumetricCloudsPass.h"
#include "../Sky/SkyAtmosphereRenderer.h"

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
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <cstring>
#include <algorithm>
#include <iterator>

namespace zen
{
	namespace
	{
		/**
		* ReflectionProbe のキャプチャ: probePosition から 6 面(90°FoV)のミニパイプライン
		* (G-Buffer + ライティング。SSAO/スカイ合成/ポストは省略、遠平面はスカイキューブで補完)を積み、
		* feature の SH/プリフィルタへ焼く。one-shot(トリガ時のみ)。
		*/
		void AddReflectionProbeCapturePasses(RenderFrame& frame, rhi::Device& rhiDevice, rhi::PipelineHandle lightingPipeline,
			ReflectionProbeHandle probeHandle, const Vector3f& probePosition, const ShadowOutput& mainSunShadow,
			const LocalShadowOutput& localShadow);
	}

	void AddEnvironmentCapture(RenderFrame& frame, rhi::Device& rhiDevice, const rhi::PipelineHandle lightingPipeline)
	{
		const FrameGBuffer& gbufferProduct{ frame.blackboard.Get<FrameGBuffer>() };
		const FrameShadowMaps& shadowMaps{ frame.blackboard.Get<FrameShadowMaps>() };
		CascadedShadowRenderer* const shadowRenderer{ shadowMaps.csmRenderer };

		RenderGraph& graph{ frame.graph };
		const RenderScene* const scene{ frame.scene };
		RenderView& view{ frame.view };
		const GBufferOutput& gbuffer{ gbufferProduct.textures };

		// ---- SDSM: 今フレームの深度を min/max リダクションして readback リングへ(結果は
		//      MaxFramesInFlight 遅延で次回以降のカスケードフィットに使う)。真 SDSM(GPU フィット)が
		//      走ったフレームは不要(同フレームでリダクション済み。minMax の二重 import も避ける)。 ----
		if (scene != nullptr && GCVarShadow.Get() != 0 && !shadowMaps.sun.gpuFit && !shadowMaps.sun.clipmap)
		{
			shadowRenderer->AddDepthReducePasses(graph, gbuffer.depth, view); // リソースは ViewId ごと(複数ビュー安全)
		}

		// ---- スカイライト: 環境 BRDF LUT を永続テクスチャへ初回のみ焼く(以後のフレームは no-op)。 ----
		if (scene != nullptr)
		{
			scene->GetSkyLightFeature().AddPasses(graph, frame.frameIndex);

			// ---- ReflectionProbe: ready ラッチ + GPU リスト更新 + キャプチャ FIFO(1 フレーム 1 個)。 ----
			// キャプチャ要求は ReflectionProbeComponent の配置/移動で binder が積む。
			ReflectionProbeFeature& reflectionProbeFeature{ scene->GetReflectionProbeFeature() };
			// ready ラッチ/GPU レコードもキャプチャ FIFO も **scene の状態**なので、device のフレーム番号で
			// 1 フレーム 1 回に絞る(view ごとに走ると viewport の枚数だけ FIFO が進み、1 フレーム 1 個の
			// 契約が崩れる)。
			// @TODO 代表ビュー: キャプチャ内ライティングは「たまたま最初に描かれた view」のカスケード影を
			//       借りている(下の AddReflectionProbeCapturePasses の shadowMaps)。事実上の代表ビューが
			//       暗黙に決まっている状態で、現時点では明示していない。シーンに代表ビュー(通常はメイン
			//       カメラ)を持たせ、そこから影入力を取るのが本来の形。
			reflectionProbeFeature.UpdateReady(frame.frameIndex);
			ReflectionProbeHandle captureHandle{};
			Vector3f capturePosition{};
			if (reflectionProbeFeature.TryBeginPendingCapture(frame.frameIndex, captureHandle, capturePosition))
			{
				AddReflectionProbeCapturePasses(frame, rhiDevice, lightingPipeline, captureHandle, capturePosition, shadowMaps.sun, shadowMaps.local);
			}
		}
	}

	namespace
	{
		void AddReflectionProbeCapturePasses(RenderFrame& frame, rhi::Device& rhiDevice, const rhi::PipelineHandle lightingPipeline,
			ReflectionProbeHandle probeHandle, const Vector3f& probePosition, const ShadowOutput& mainSunShadow, const LocalShadowOutput& localShadow)
		{
			const FrameSunTransmittance& sunTransmittance{ frame.blackboard.Get<FrameSunTransmittance>() };
			const FrameShadowMaps& shadowMaps{ frame.blackboard.Get<FrameShadowMaps>() };
			// GI ボリュームは scene のデータ。
			GiProbeVolume* const probeVolume{ frame.scene != nullptr ? &frame.scene->GetGiProbeVolume() : nullptr };
			CascadedShadowRenderer* const shadowRenderer{ shadowMaps.csmRenderer };
			LocalShadowRenderer* const localShadowRenderer{ shadowMaps.localRenderer };

			RenderGraph& graph{ frame.graph };
			const RenderScene* const scene{ frame.scene };
			if (shadowRenderer == nullptr || localShadowRenderer == nullptr || probeVolume == nullptr)
			{
				return;
			}
			// キャプチャ内ライティングもシーンと同じ影・GI を見る(無影だと屋内プローブに太陽光が焼き込まれ、
			// SH/鏡面の両方が明るく漏れる)。CSM はメインビューのカスケード(可視レンジ内のプローブは正しく影が
			// 付く。レンジ外は距離フェードで lit)。メインが正射影のときはカスケードの距離軸がキャプチャの透視
			// 深度と一致しないので太陽影だけ外す。ローカルライト影(ライト固有)と GI ボリュームはそのまま。
			ShadowOutput sunShadow{ mainSunShadow };
			if (sunShadow.orthoRange > 0.0f)
			{
				sunShadow.count = 0;
			}
			const ShadowLightingParams shadowParams{ MakeShadowLightingParams(*shadowRenderer, *localShadowRenderer, 0u) };
			const ProbeVolumeLightingParams probeParams{ MakeProbeVolumeLightingParams(probeVolume) };

			ReflectionProbeFeature& probe{ scene->GetReflectionProbeFeature() };
			const uint32_t kFaceSize{ probe.CubemapSize() }; // r.ReflectionProbe.Resolution(可変)

			RGTextureHandle sourceCube{ probe.BeginCapture(graph) };

			// キャプチャ内ライティングの入力(前フレームまでの安定状態を使う)。
			const SkyLightFeature& skyLight{ scene->GetSkyLightFeature() };
			const uint32_t skyCubeSrv{ skyLight.IsCaptured() ? skyLight.SourceCubemapSrv() : rhi::InvalidBindlessIndex };
			const bool skyReady{ skyLight.IsReadyForSampling() };
			const uint32_t captureShSrv{ skyReady ? skyLight.IrradianceShSrv() : rhi::InvalidBindlessIndex };
			const uint32_t capturePrefilteredSrv{ skyReady ? skyLight.PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex };
			const uint32_t captureEnvBrdfSrv{ skyReady ? skyLight.EnvBrdfLutSrv() : rhi::InvalidBindlessIndex };
			const PointLightFeature* pointLights{ &scene->GetPointLightFeature() };
			const SpotLightFeature* spotLights{ &scene->GetSpotLightFeature() };
			const DirectionalLightFeature* directionalLights{ &scene->GetDirectionalLightFeature() };

			// 面ごとの視点基底。**通常カメラと同じ右手系**(right × up = back = -forward。CameraState::ViewMatrix
			// と同じ向き)にする。D3D キューブ面(CubeFaceDirection)は「内側から見て左右反転」で格納する規約
			// (+X 面の u は -Z 向き)なので、面画像→キューブの書き込み(CsProbeFaceCopy)で x を反転して合わせる。
			// 以前は right を反転した左手系(det=-1)で直接一致させていたが、鏡映ビューは画面上の巻き順を
			// 反転させ、G-Buffer PSO(Back カリング・front face はインスタンスの行列式だけで決める)が
			// 表面を全部カリングして裏面と空だけが焼かれていた。
			struct FaceBasis final
			{
				Vector3f right;
				Vector3f up;
				Vector3f forward;
			};
			static const FaceBasis kFaces[6]{
				{ { 0.0f, 0.0f, 1.0f },  { 0.0f, 1.0f, 0.0f },  { 1.0f, 0.0f, 0.0f } },  // +X
				{ { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f },  { -1.0f, 0.0f, 0.0f } }, // -X
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },  // +Y
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },  { 0.0f, -1.0f, 0.0f } }, // -Y
				{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, 1.0f } },  // +Z
				{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, -1.0f } }, // -Z
			};

			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(Math::HalfPi, 1.0f, 0.1f) };

			for (uint32_t face{ 0 }; face < 6; ++face)
			{
				const FaceBasis& basis{ kFaces[face] };

				// world→view(列優先・列ベクトル。行 = right/up/back、平行移動 = -dot(axis, eye))。
				const Vector3f back{ -basis.forward.GetX(), -basis.forward.GetY(), -basis.forward.GetZ() };
				const auto dot3 = [](const Vector3f& a, const Vector3f& b)
				{
					return a.GetX() * b.GetX() + a.GetY() * b.GetY() + a.GetZ() * b.GetZ();
				};
				float m[16]{};
				m[0] = basis.right.GetX(); m[4] = basis.right.GetY(); m[8] = basis.right.GetZ();  m[12] = -dot3(basis.right, probePosition);
				m[1] = basis.up.GetX();    m[5] = basis.up.GetY();    m[9] = basis.up.GetZ();     m[13] = -dot3(basis.up, probePosition);
				m[2] = back.GetX();        m[6] = back.GetY();        m[10] = back.GetZ();        m[14] = -dot3(back, probePosition);
				m[15] = 1.0f;
				Matrix44f worldToView{};
				std::memcpy(&worldToView, m, sizeof(m));

				RenderView faceView{};
				faceView.SetDimensions(kFaceSize, kFaceSize);
				faceView.SetViewTransforms(worldToView, viewToClip);

				// per-view 定数(transient)。テンポラル系は使わないので prev は現在値。
				shadergen::gViewParamsCB perView{};
				perView.viewProj = faceView.GetViewProj();
				perView.invViewProj = faceView.GetViewProj().InverseFast();
				std::memcpy(&perView.cameraWorldPos, &probePosition, sizeof(perView.cameraWorldPos));
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj; // ジッタなし view は同値
				perView.frameIndex = 0;
				const rhi::TransientAllocation viewConstants{ rhiDevice.AllocateTransient(sizeof(perView), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(perView));
				faceView.SetViewConstants(viewConstants.gpuAddress);

				// collect(カリング無し)→ graph 所有メモリへコピー(faceView はループローカルで寿命が短い)。
				// faceView は既定マスク = GBuffer のみ(明示設定なしで従来動作)。
				for (IRenderFeature* feature : scene->Features())
				{
					feature->CollectDrawPackets(faceView);
				}
				faceView.SortDrawList(DrawListTags::GBuffer);
				const Span<const DrawPacket> collected{ faceView.GetDrawList(DrawListTags::GBuffer) };
				const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
				if (!collected.empty())
				{
					std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
				}

				// ---- 面の G-Buffer(トランジェント 128²)。 ----
				const auto makeFaceTexture = [&](const char8_t* name, rhi::TextureFormat format, const bool srgb = false) -> RGTextureHandle
				{
					rhi::TextureDesc desc{};
					desc.width = kFaceSize;
					desc.height = kFaceSize;
					desc.format = format;
					desc.srgb = srgb;
					desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
					return graph.CreateTexture(name, desc);
				};
				const RGTextureHandle faceBaseColor{ makeFaceTexture(u8"ProbeFaceBaseColor", kGBufferBaseColorFormat, kGBufferBaseColorSrgb) };
				const RGTextureHandle faceNormal{ makeFaceTexture(u8"ProbeFaceNormal", kGBufferNormalFormat) };
				const RGTextureHandle faceRm{ makeFaceTexture(u8"ProbeFaceRoughnessMetallic", kGBufferRoughnessMetallicFormat) };
				// G-Buffer3(エミッシブ + マテリアル AO)。G-Buffer PSO は 4 枚を要求する(GBufferEmissiveAoUnlit.md)。
				RGTextureHandle faceEmissive{};
				{
					rhi::TextureDesc desc{};
					desc.width = kFaceSize;
					desc.height = kFaceSize;
					desc.format = kGBufferEmissiveFormat;
					desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
					std::copy(std::begin(kGBufferEmissiveClearColor), std::end(kGBufferEmissiveClearColor), desc.clearColor);
					faceEmissive = graph.CreateTexture(u8"ProbeFaceEmissive", desc);
				}
				const RGTextureHandle faceLit{ makeFaceTexture(u8"ProbeFaceLit", rhi::TextureFormat::R16G16B16A16_Float) };

				rhi::TextureDesc faceDepthDesc{};
				faceDepthDesc.width = kFaceSize;
				faceDepthDesc.height = kFaceSize;
				faceDepthDesc.format = kGBufferDepthFormat;
				faceDepthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
				faceDepthDesc.clearDepth = 0.0f;
				const RGTextureHandle faceDepth{ graph.CreateTexture(u8"ProbeFaceDepth", faceDepthDesc) };

				struct ProbeGBufferPassData
				{
					RGTextureHandle baseColor{};
					RGTextureHandle normal{};
					RGTextureHandle rm{};
					RGTextureHandle emissive{};
					RGTextureHandle depth{};
					Span<const DrawPacket> packets{};
				};
				const ProbeGBufferPassData& faceGBuffer{ graph.AddRasterPass<ProbeGBufferPassData>(
					u8"ProbeFaceGBuffer",
					[&](RasterPassBuilder& builder, ProbeGBufferPassData& passData)
					{
						passData.baseColor = builder.UseColorTarget(graph.CreateRTV(faceBaseColor), rhi::RenderTargetAction::Clear_Store);
						passData.normal = builder.UseColorTarget(graph.CreateRTV(faceNormal), rhi::RenderTargetAction::Clear_Store);
						passData.rm = builder.UseColorTarget(graph.CreateRTV(faceRm), rhi::RenderTargetAction::Clear_Store);
						passData.emissive = builder.UseColorTarget(graph.CreateRTV(faceEmissive), rhi::RenderTargetAction::Clear_Store, GBufferEmissiveClearLinearColor());
						passData.depth = builder.UseDepthTarget(graph.CreateDSV(faceDepth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
						passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
					},
					[](const RenderGraphRegistry& /*registry*/, const ProbeGBufferPassData& passData, rhi::CommandContext& commandContext)
					{
						for (const DrawPacket& packet : passData.packets)
						{
							packet.Execute(commandContext);
						}
					}) };

				// ---- 面のライティング(SSAO 無し=無効 index。シェーダ側で遮蔽なし扱い。影・GI はシーンと共有)。 ----
				struct ProbeLightingPassData
				{
					RGTextureSRV baseColor{};
					RGTextureSRV normal{};
					RGTextureSRV rm{};
					RGTextureSRV emissive{};
					RGTextureSRV depth{};
					RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
					RGBufferReadAccess shadowFit{};
					RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
					RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
					RGTextureHandle output{};
				};
				const ProbeLightingPassData& faceLighting{ graph.AddRasterPass<ProbeLightingPassData>(
					u8"ProbeFaceLighting",
					[&](RasterPassBuilder& builder, ProbeLightingPassData& passData)
					{
						passData.baseColor = builder.Read(graph.CreateSRV(faceGBuffer.baseColor));
						passData.normal = builder.Read(graph.CreateSRV(faceGBuffer.normal));
						passData.rm = builder.Read(graph.CreateSRV(faceGBuffer.rm));
						passData.emissive = builder.Read(graph.CreateSRV(faceGBuffer.emissive));
						passData.depth = builder.Read(graph.CreateSRV(faceGBuffer.depth));
						for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
						{
							passData.shadowMaps[i] = builder.Read(graph.CreateSRV(sunShadow.maps[i]));
						}
						if (sunShadow.count > 0 && sunShadow.fitBuffer.IsValid())
						{
							passData.shadowFit = builder.Read(sunShadow.fitBuffer, rhi::PipelineAccess::SrvPixel);
						}
						for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
						{
							passData.spotShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.spotMaps[i]));
						}
						if (localShadow.pointEnabled)
						{
							for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
							{
								passData.pointShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.pointMaps[i]));
							}
						}
						passData.output = builder.UseColorTarget(graph.CreateRTV(faceLit), rhi::RenderTargetAction::Clear_Store);
					},
					[device = &rhiDevice, lightingPipeline = lightingPipeline, pointLights, spotLights, directionalLights,
						viewConstantsVa = viewConstants.gpuAddress, captureShSrv, capturePrefilteredSrv, captureEnvBrdfSrv, sunTransmittance = sunTransmittance.camera,
						sunShadow, localShadow, shadowParams, probeParams](
						const RenderGraphRegistry& registry, const ProbeLightingPassData& passData, rhi::CommandContext& commandContext)
					{
						shadergen::gLightingConstantsCB constants{};
						constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
						constants.normalIndex = registry.GetSrvIndex(passData.normal);
						constants.rmIndex = registry.GetSrvIndex(passData.rm);
						constants.gbufferEmissiveIndex = registry.GetSrvIndex(passData.emissive); // 発光体はプローブにも映る
						constants.depthIndex = registry.GetSrvIndex(passData.depth);
						constants.ssaoIndex = rhi::InvalidBindlessIndex;
						constants.cloudShadowMapIndex = rhi::InvalidBindlessIndex; // ゼロ初期化 = 有効 index 0 なので明示
						constants.sssDiffuseUavIndex = rhi::InvalidBindlessIndex;  // キャプチャは SSS 分離なし(肌も通常ライティング)
						constants.sssProfileBufferIndex = rhi::InvalidBindlessIndex; // プロファイルの表なし = パス定数の既定
						constants.hairShadowTileCount = 0u; // 髪の影は非対象(StrandHair.md §6.4)
						constants.hairShadowTilesIndex = rhi::InvalidBindlessIndex;
						constants.hairShadowDepthIndex = rhi::InvalidBindlessIndex;
						constants.hairShadowLayersIndex = rhi::InvalidBindlessIndex;
						// ---- 影(CSM + ローカル)と GI ボリューム: メインのライティングと同じ充填。 ----
						ShadowLightingSrvs shadowSrvs{};
						for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
						{
							shadowSrvs.cascades[i] = registry.GetSrvIndex(passData.shadowMaps[i]);
						}
						shadowSrvs.fit = passData.shadowFit.IsValid() ? registry.GetSrvIndex(passData.shadowFit) : rhi::InvalidBindlessIndex;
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
						FillProbeVolumeLightingConstants(constants, probeParams);
						constants.directionalLightBufferIndex = directionalLights->BufferSrv();
						constants.directionalLightCount = directionalLights->LightCount();
						constants.sunTransmittance = sunTransmittance;
						constants.pointLightBufferIndex = pointLights->BufferSrv();
						constants.pointLightCount = pointLights->LightCount();
						constants.spotLightBufferIndex = spotLights->BufferSrv();
						constants.spotLightCount = spotLights->LightCount();
						constants.skyIrradianceShIndex = captureShSrv;
						constants.prefilteredEnvIndex = capturePrefilteredSrv;
						constants.envBrdfLutIndex = captureEnvBrdfSrv;
						constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
						// キャプチャ内ライティングはローカルプローブ/SSR を見ない(自己参照とスクリーン依存を避ける)。
						constants.reflectionProbeBufferIndex = rhi::InvalidBindlessIndex;
						constants.reflectionProbeCount = 0;
						constants.ssrReflectionIndex = rhi::InvalidBindlessIndex;
						commandContext.SetPipeline(lightingPipeline);
						SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Draw(3, 1, 0, 0);
					}) };

				// ---- 面をプローブキューブへ(遠平面はスカイ補完)。 ----
				sourceCube = probe.AddFaceCopyPass(graph, face, faceLighting.output, faceGBuffer.depth, skyCubeSrv, sourceCube);
			}

			probe.FinishCapture(graph, sourceCube, probeHandle);
		}
	}
}
