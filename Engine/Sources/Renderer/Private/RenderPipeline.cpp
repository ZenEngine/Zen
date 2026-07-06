#include <ZnRenderer/RenderPipeline.h>
#include "AutoExposurePass.h"
#include "DebugDrawPass.h"
#include "DebugViewPass.h"
#include "FxaaPass.h"
#include "GizmoPass.h"
#include "GridPass.h"
#include "ShadowRenderer.h"
#include "TaaPass.h"
#include "VelocityPass.h"
#include "HistoryDebugPass.h"
#include "ClusteredLightCulling.h"
#include "SSAOPass.h"
#include "TonemapPass.h"
#include "VolumetricCloudsPass.h"
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>
// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは各 .g.h の static_assert が保証)。
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <Passes/DebugLightingSpheres.PsDebugLightingSpheres.g.h>
#include <ZnShaders/SkyAtmosphere/SkyTransmittanceLut.CsSkyTransmittanceLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyMultiScatteringLut.CsSkyMultiScatteringLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyViewLut.CsSkyViewLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyAerialPerspectiveLut.CsSkyAerialPerspectiveLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyRayMarching.PsSkyRayMarching.g.h>
#include <array>
#include <cstdint>
#include <cstring>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	// バッファ可視化(DebugViewPass)。エディタの Output Log からも IPC 経由で実行できる。
	// 値はロックフリー読みなので毎フレーム Render() が参照する。
	// 注意: 静的 CVar は「モジュールに 1 実体」が前提。Renderer が静的 Lib として複数モジュールへ
	// リンクされると実体が重複して設定が反映されなくなる(Debug=DLL 化で回避。ModuleApiName 参照)。
	static CVarInt GCVarDebugView(u8"r.DebugView", 0,
		u8"バッファ可視化: 0=None 1=Albedo 2=Normal 3=Roughness 4=Metallic 5=Depth 6=SSAO 7=SceneColorHDR");

	// エディタ床グリッド。lighting/sky の後・tonemap の前に Y=0 平面へ合成する(GridPass)。
	static CVarInt GCVarGrid(u8"r.Grid", 1, u8"エディタ床グリッド表示: 0=Off 1=On");

	// 自動露出(ヒストグラム + EV100 + 時間適応)。0 でマニュアル露出(Tonemap Settings の exposure)。
	static CVarInt GCVarAutoExposure(u8"r.AutoExposure", 1, u8"自動露出: 0=Manual 1=Histogram");

	// スカイライト(Procedural IBL)。0 で環境光を定数フォールバックへ(A/B 比較・切り分け用)。
	static CVarInt GCVarSkyLight(u8"r.SkyLight", 1, u8"スカイライト(空からのIBL): 0=Off 1=On");

	// CSM(太陽=先頭 DirectionalLight のシャドウ)。0 で旧挙動(シャドウ無し)。
	static CVarInt GCVarShadow(u8"r.Shadow", 1, u8"太陽のカスケードシャドウ: 0=Off 1=On");
	static CVarFloat GCVarShadowDistance(u8"r.Shadow.Distance", 60.0f, u8"シャドウの最大距離(m)。以遠はフェード");
	static CVarInt GCVarShadowVisualize(u8"r.Shadow.Visualize", 0,
		u8"カスケード可視化(色分けティント 0=赤 1=緑 2=青 3=黄): 0=Off 1=On");
	static CVarInt GCVarShadowSdsm(u8"r.Shadow.SDSM", 1,
		u8"SDSM(深度リダクションでカスケードを可視深度へタイトフィット): 0=Off 1=On");

	// ライティング参照スフィア(IBL 応答の可視化)。カメラ前に球を並べ、プローブ(未キャプチャ時はスカイ)の
	// IBL を Diffuse / Specular で見せる。0=Off / 1=鏡面のみ / 2=Diffuse+Specular / 3=roughness グラデ列。
	static CVarInt GCVarDebugLightingSpheres(u8"r.DebugLightingSpheres", 0,
		u8"ライティング参照スフィア: 0=Off 1=鏡面 2=Diffuse+Specular 3=roughnessグラデ列");

	// トランスフォームギズモのテストハーネス(Entity/選択と未結合の暫定トグル。結合層が入ったら
	// TransformGizmo::SetVisible は選択有無で駆動され、この CVar は撤去する)。
	static CVarInt GCVarGizmoTest(u8"r.GizmoTest", 0, u8"移動ギズモのテスト表示(選択結合前の暫定): 0=Off 1=On");

	// FXAA(FXAA3 CONSOLE + G3D パッチ、Filament 移植)。トーンマップ後の LDR へ掛ける。
	static CVarInt GCVarFxaa(u8"r.Fxaa", 1, u8"FXAA: 0=Off 1=On(r.TAA=1 のときは自動スキップ)");

	// TAA(テンポラル AA)。ON でジッタ+履歴蓄積(FXAA は自動スキップ)。0 で完全に旧挙動。
	static CVarInt GCVarTaa(u8"r.TAA", 1, u8"テンポラル AA: 0=Off 1=On");

	// 履歴バッファ基盤(HistoryTexture + prevViewProj)の検証パス。Off ならパスも履歴確保も発生しない。
	static CVarInt GCVarHistoryDebug(u8"r.HistoryDebug", 0,
		u8"履歴バッファ検証: 0=Off 1=Accumulate(残像) 2=ReprojectedAccumulate(再投影蓄積)");

	// ボリューメトリック雲(Nubis 系 Vertical Profile・段階1 = フル解像度レイマーチ)。
	static CVarInt GCVarVolumetricClouds(u8"r.VolumetricClouds", 1,
		u8"ボリューメトリック雲: 0=Off 1=On 2=DimensionalProfile可視化 3=NoiseComposite可視化 4=Density可視化");

	// Clustered Deferred(froxel ライトカリング)。0 でポイントライトを全画素ブルート(A/B・切り分け用)。
	// 反射プローブのキューブキャプチャは常にブルート(少数ライト・低解像度)。
	static CVarInt GCVarClusteredLighting(u8"r.Lighting.Clustered", 1,
		u8"Clustered Deferred のポイントライトカリング: 0=Off(全画素ブルート) 1=On(froxel リスト)");

	RenderPipeline::RenderPipeline(rhi::Device& device, ShaderLibrary& shaders)
		: _device{ device }
	{
		// フルスクリーンのライティング PSO。深度テスト無し・単一カラー(HDR シーンカラーと同形式)。
		// ライトバッファはここでは持たない(PointLightFeature / DirectionalLightFeature が所有)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("Passes.DeferredLighting", "VsDeferredLighting");
		desc.pixelShader = shaders.GetBytecode("Passes.DeferredLighting", "PsDeferredLighting");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.debugName = u8"DeferredLightingPipeline";
		_pipeline = device.CreateGraphicsPipeline(desc);

		// SSAO(XeGTAO)。G-Buffer 深度+法線から AO term を計算し、ライティングの環境光へ乗算する。
		_ssaoPass = std::make_unique<SSAOPass>(device, shaders);

		// Clustered Deferred のライトカリング(froxel 構築 + ポイントライトカリングの CS 2 パス)。
		_clusteredLightCulling = std::make_unique<ClusteredLightCulling>(device, shaders);

		// 自動露出(ヒストグラム + EV100)。トーンマップの露出を GPU 常駐値で毎フレーム更新する。
		_autoExposurePass = std::make_unique<AutoExposurePass>(device, shaders);

		// トーンマップ(GT + sRGB OETF)。HDR シーンカラーを最終段で LDR へ変換する。
		_tonemapPass = std::make_unique<TonemapPass>(device, shaders);

		// FXAA(Filament 移植)。トーンマップ後の LDR(α = luma)へ掛ける。
		_fxaaPass = std::make_unique<FxaaPass>(device, shaders);

		// ライティング参照スフィア(r.DebugLightingSpheres)。HDR シーンカラーへ上書き合成(HUD=常に手前)。
		{
			rhi::GraphicsPipelineDesc sphereDesc{};
			sphereDesc.vertexShader = shaders.GetBytecode("Passes.DebugLightingSpheres", "VsDebugLightingSpheres");
			sphereDesc.pixelShader = shaders.GetBytecode("Passes.DebugLightingSpheres", "PsDebugLightingSpheres");
			sphereDesc.topology = rhi::PrimitiveTopology::TriangleList;
			sphereDesc.raster.cullMode = rhi::CullMode::None;
			sphereDesc.depthStencil.depthTestEnable = false;
			sphereDesc.depthStencil.depthWriteEnable = false;
			sphereDesc.numColorTargets = 1;
			sphereDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
			sphereDesc.depthFormat = rhi::TextureFormat::Undefined;
			sphereDesc.debugName = u8"DebugLightingSpheresPipeline";
			_debugLightingSpheresPipeline = device.CreateGraphicsPipeline(sphereDesc);
		}

		// バッファ可視化(r.DebugView)。有効時はトーンマップの代わりに選択バッファを表示する。
		_debugViewPass = std::make_unique<DebugViewPass>(device, shaders);

		// CSM(r.Shadow)。太陽のカスケード深度パス群を生成し、ライティングが ShadowOutput を読む。
		_shadowRenderer = std::make_unique<ShadowRenderer>(device, shaders);

		// TAA(r.TAA)。velocity(動的メッシュ)+ resolve(履歴蓄積)。
		_velocityPass = std::make_unique<VelocityPass>(device, shaders);
		_taaPass = std::make_unique<TaaPass>(device, shaders);

		// エディタ床グリッド(r.Grid)。フルスクリーンで Y=0 平面へ合成する。
		_gridPass = std::make_unique<GridPass>(device, shaders);

		// デバッグ描画フラッシュ。DebugDrawQueue のライン群を LineList で LDR へ乗せる。
		_debugDrawPass = std::make_unique<DebugDrawPass>(device, shaders);

		// トランスフォームギズモ(TransformGizmo のハンドル描画 + インタラクション駆動)。
		_gizmoPass = std::make_unique<GizmoPass>(device, shaders);

		// 履歴バッファ検証(r.HistoryDebug)。テンポラル基盤(HistoryTexture/prevViewProj)の動作確認用。
		_historyDebugPass = std::make_unique<HistoryDebugPass>(device, shaders);

		// ボリューメトリック雲(r.VolumetricClouds)。ノイズは初回フレームに一度だけ焼く。
		_volumetricCloudsPass = std::make_unique<VolumetricCloudsPass>(device, shaders);
	}

	RenderPipeline::~RenderPipeline()
	{
		if (_debugLightingSpheresPipeline.IsValid()) { _device.DestroyPipeline(_debugLightingSpheresPipeline); }
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
	}

	bool RenderPipeline::IsTaaEnabled() const
	{
		return GCVarTaa.Get() != 0;
	}

	// Deferred: G-Buffer(MeshFeature が MRT へ書く)→ フルスクリーンのライティングパスで合成する。
	RGTextureHandle RenderPipeline::Render(RenderGraph& graph, const RenderScene* scene, RenderView& view)
	{
		const uint32_t width{ view.Width() };
		const uint32_t height{ view.Height() };

		// HDR シーンカラー(リニア)。ライティング/スカイはここへ書き、最終段のトーンマップで LDR 化する。
		// TODO: R11G11B10_Float(帯域=RGBA8)への切り替えを検証する(α不要か・暗部バンディング・プリエクスポージャ要否)。
		rhi::TextureDesc colorDesc{};
		colorDesc.width = width;
		colorDesc.height = height;
		colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle viewportColor{ graph.CreateTexture(u8"SceneColorHdr", colorDesc) };

		// G-Buffer 3 枚: baseColor / 法線(octahedral RG16F) / roughness・metallic(RG8)。
		auto makeGBuffer = [&](const char8_t* name, rhi::TextureFormat format) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = format;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		const RGTextureHandle gBaseColor{ makeGBuffer(u8"GBufferBaseColor", rhi::TextureFormat::B8G8R8A8_Unorm) };
		const RGTextureHandle gNormal{ makeGBuffer(u8"GBufferNormal", rhi::TextureFormat::R16G16_Float) };
		const RGTextureHandle gRm{ makeGBuffer(u8"GBufferRoughnessMetallic", rhi::TextureFormat::R8G8_Unorm) };

		// 深度(reverse-Z: クリア値 0)。ライティングで SRV として読むので ShaderResource も付ける。
		rhi::TextureDesc depthDesc{};
		depthDesc.width = width;
		depthDesc.height = height;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		depthDesc.clearDepth = 0.0f;
		const RGTextureHandle viewportDepth{ graph.CreateTexture(u8"ViewportDepth", depthDesc) };

		// 各 feature が view へ DrawPacket を提出(O3DE RPI 流の collect。GPU upload は伴わない)。
		if (scene != nullptr)
		{
			for (IRenderFeature* feature : scene->Features())
			{
				feature->CollectDrawPackets(view);
			}
		}
		view.SortDrawPackets();

		// draw list を graph 所有のフレームメモリへコピー(外部寿命に依存しない=暗黙 lifetime を排除)。
		const Span<const DrawPacket> collected{ view.GetDrawPackets() };
		const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
		if (!collected.empty())
		{
			std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
		}

		// ---- CSM: 太陽(先頭 DirectionalLight)のカスケード深度パス群。r.Shadow=0/ライト無しは count=0
		//      (ライティング側で shadow=1 に落ちる=旧挙動)。packet は G-Buffer 用の複製を再利用する。 ----
		ShadowOutput sunShadow{};
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			GpuDirectionalLight sun{};
			if (scene->GetDirectionalLightFeature().TryGetFirstLight(sun))
			{
				_shadowRenderer->Settings().distance = GCVarShadowDistance.Get();
				_shadowRenderer->Settings().sdsm = GCVarShadowSdsm.Get() != 0;
				sunShadow = _shadowRenderer->AddPasses(graph, view,
					Vector3f{ sun.direction[0], sun.direction[1], sun.direction[2] },
					Span<const DrawPacket>{ packets.data(), packets.size() });
			}
		}

		// ---- G-Buffer パス: MRT 3 枚 + 深度をクリアしてバインドし、メッシュ packet を Execute。 ----
		struct GBufferPassData
		{
			RGTextureHandle baseColor{};
			RGTextureHandle normal{};
			RGTextureHandle rm{};
			RGTextureHandle depth{};
			Span<const DrawPacket> packets{};
		};
		const GBufferPassData& gbuffer{ graph.AddRasterPass<GBufferPassData>(
			u8"GBuffer",
			[&](RenderGraphBuilder& builder, GBufferPassData& passData)
			{
				passData.baseColor = builder.UseColorTarget(gBaseColor, rhi::RenderTargetAction::Clear_Store);
				passData.normal = builder.UseColorTarget(gNormal, rhi::RenderTargetAction::Clear_Store);
				passData.rm = builder.UseColorTarget(gRm, rhi::RenderTargetAction::Clear_Store);
				passData.depth = builder.UseDepthTarget(viewportDepth, rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[](const RenderGraphRegistry& /*registry*/, const GBufferPassData& passData, rhi::CommandContext& commandContext)
			{
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };

		// ---- SDSM: 今フレームの深度を min/max リダクションして readback リングへ(結果は
		//      MaxFramesInFlight 遅延で次回以降のカスケードフィットに使う)。 ----
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			_shadowRenderer->AddDepthReducePasses(graph, gbuffer.depth, view); // リソースは ViewId ごと(複数ビュー安全)
		}

		// ---- スカイライト: 環境 BRDF LUT を永続テクスチャへ初回のみ焼く(以後のフレームは no-op)。 ----
		if (scene != nullptr)
		{
			scene->GetSkyLightFeature().AddPasses(graph);

			// ---- ReflectionProbe: ready ラッチ(1 フレーム遅延)+ one-shot キャプチャトリガ。 ----
			// キャプチャ位置は ReflectionProbeComponent の配置/移動で binder が積む(RequestCapture)。
			ReflectionProbeFeature& reflectionProbeFeature{ scene->GetReflectionProbeFeature() };
			reflectionProbeFeature.UpdateReady();
			if (reflectionProbeFeature.HasPendingCapture())
			{
				const Vector3f capturePosition{ reflectionProbeFeature.ConsumePendingCapture() };
				reflectionProbeFeature.SetLastCapturePosition(capturePosition);
				AddReflectionProbeCapturePasses(graph, scene, capturePosition);
			}
		}

		// ---- SSAO(XeGTAO): 深度+法線から AO term(R8_Uint、255 = 遮蔽なし)を計算する。 ----
		// TAA 有効時はノイズ位相を回してフレーム間で異なるサンプルを取らせる(TAA 蓄積で平滑化)。
		_ssaoPass->Settings().temporalNoiseIndex =
			(GCVarTaa.Get() != 0) ? static_cast<uint32_t>(view.FrameIndex() % 64) : 0u;
		const RGTextureHandle ssaoTerm{ _ssaoPass->AddPasses(graph, view, gbuffer.depth, gbuffer.normal) };

		// ---- ライティングパス: G-Buffer + 深度を読み、ライトを累積して viewportColor へ書く。 ----
		// ライトは scene が所有する種別ごとの feature(保持型)の GPU バッファを pull する(scene 無しは件数 0)。
		const PointLightFeature* pointLights{ scene != nullptr ? &scene->GetPointLightFeature() : nullptr };
		const SpotLightFeature* spotLights{ scene != nullptr ? &scene->GetSpotLightFeature() : nullptr };
		const DirectionalLightFeature* directionalLights{ scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr };
		const rhi::PipelineHandle lightingPipeline{ _pipeline };
		const rhi::GpuVirtualAddress viewConstantsVa{ view.ViewConstants() };
		// スカイライト(IBL)。キャプチャ翌フレームから有効(未キャプチャ/準備前は invalid = シェーダ側で定数環境光へ)。
		const SkyLightFeature* skyLight{ scene != nullptr ? &scene->GetSkyLightFeature() : nullptr };
		const bool skyLightReady{ skyLight != nullptr && GCVarSkyLight.Get() != 0 && skyLight->IsReadyForSampling() };
		// ReflectionProbe が焼けていればスカイ IBL を**置換**する(MVP: 単一プローブ・ブレンド無し。
		// EnvBRDF LUT はシーン非依存なので SkyLight のものを共用)。
		const ReflectionProbeFeature* reflectionProbe{ scene != nullptr ? &scene->GetReflectionProbeFeature() : nullptr };
		const bool probeReady{ reflectionProbe != nullptr && reflectionProbe->IsReadyForSampling() };
		const uint32_t skyIrradianceShSrv{ probeReady ? reflectionProbe->IrradianceShSrv()
			: (skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex) };
		const uint32_t prefilteredEnvSrv{ probeReady ? reflectionProbe->PrefilteredCubemapSrv()
			: (skyLightReady ? skyLight->PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex) };
		const uint32_t envBrdfLutSrv{ (probeReady || skyLightReady) && skyLight != nullptr
			? skyLight->EnvBrdfLutSrv() : rhi::InvalidBindlessIndex };
		// ---- Clustered Deferred: froxel を構築しポイントライトをカリング(r.Lighting.Clustered)。
		//      scene 有り & ポイントライト有り & CVar ON のみ。無効時はライティングがブルートへフォールバック。 ----
		ClusteredLightGrid clusterGrid{};
		if (scene != nullptr && GCVarClusteredLighting.Get() != 0)
		{
			clusterGrid = _clusteredLightCulling->AddPasses(graph, view, *scene);
		}

		struct LightingPassData
		{
			RGTextureHandle baseColor{};
			RGTextureHandle normal{};
			RGTextureHandle rm{};
			RGTextureHandle depth{};
			RGTextureHandle ssao{};
			RGTextureHandle shadowMaps[ShadowOutput::kCascadeCount]{};
			RGTextureHandle output{};
			RGBufferHandle clusterLightCount{};   // Clustered: per-cluster ライト件数(valid 時のみ Read)
			RGBufferHandle clusterLightIndices{}; // Clustered: per-cluster ライトインデックス
		};
		const float shadowNormalBiasScale{ _shadowRenderer->Settings().normalBiasScale };
		const float shadowDistance{ _shadowRenderer->Settings().distance };
		const float shadowInvResolution{ 1.0f / static_cast<float>(_shadowRenderer->Settings().resolution) };
		const uint32_t shadowDebugCascades{ GCVarShadowVisualize.Get() != 0 ? 1u : 0u };
		const LightingPassData& lighting{ graph.AddRasterPass<LightingPassData>(
			u8"Passes.DeferredLighting",
			[&](RenderGraphBuilder& builder, LightingPassData& passData)
			{
				passData.baseColor = builder.Read(gbuffer.baseColor, rhi::PipelineAccess::SrvPixel);
				passData.normal = builder.Read(gbuffer.normal, rhi::PipelineAccess::SrvPixel);
				passData.rm = builder.Read(gbuffer.rm, rhi::PipelineAccess::SrvPixel);
				passData.depth = builder.Read(gbuffer.depth, rhi::PipelineAccess::SrvPixel);
				passData.ssao = builder.Read(ssaoTerm, rhi::PipelineAccess::SrvPixel);
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					passData.shadowMaps[i] = builder.Read(sunShadow.maps[i], rhi::PipelineAccess::SrvPixel);
				}
				if (clusterGrid.valid)
				{
					passData.clusterLightCount = builder.Read(clusterGrid.lightCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterLightIndices = builder.Read(clusterGrid.lightIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				passData.output = builder.UseColorTarget(viewportColor, rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, lightingPipeline, pointLights, spotLights, directionalLights, viewConstantsVa,
				skyIrradianceShSrv, prefilteredEnvSrv, envBrdfLutSrv,
				sunShadow, shadowNormalBiasScale, shadowDistance, shadowInvResolution, shadowDebugCascades, clusterGrid](
				const RenderGraphRegistry& registry, const LightingPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。DeferredLighting.slang の LightingPassConstants の生成ミラー。
				shadergen::gLightingConstantsCB constants{};
				constants.baseColorIndex = device->GetSrvIndex(registry.GetTexture(passData.baseColor));
				constants.normalIndex = device->GetSrvIndex(registry.GetTexture(passData.normal));
				constants.rmIndex = device->GetSrvIndex(registry.GetTexture(passData.rm));
				constants.depthIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
				constants.ssaoIndex = device->GetSrvIndex(registry.GetTexture(passData.ssao));
				constants.directionalLightBufferIndex = directionalLights != nullptr ? directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.directionalLightCount = directionalLights != nullptr ? directionalLights->LightCount() : 0u;
				constants.pointLightBufferIndex = pointLights != nullptr ? pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.pointLightCount = pointLights != nullptr ? pointLights->LightCount() : 0u;
				constants.spotLightBufferIndex = spotLights != nullptr ? spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.spotLightCount = spotLights != nullptr ? spotLights->LightCount() : 0u;
				constants.skyIrradianceShIndex = skyIrradianceShSrv;
				constants.prefilteredEnvIndex = prefilteredEnvSrv;
				constants.envBrdfLutIndex = envBrdfLutSrv;
				constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
				// ---- Clustered(valid のときのみ useClusters=1。無効時は 0 のまま=ポイントライトは全画素ブルート)。 ----
				if (clusterGrid.valid)
				{
					constants.useClusters = 1u;
					constants.clusterLightCountIndex = device->GetSrvIndex(registry.GetBuffer(passData.clusterLightCount));
					constants.clusterLightIndicesIndex = device->GetSrvIndex(registry.GetBuffer(passData.clusterLightIndices));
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
				// ---- CSM(count==0 は全フィールド 0 のまま=シェーダ側でシャドウ無効)。 ----
				if (sunShadow.count > 0)
				{
					constants.shadowMatrix0 = sunShadow.cascades[0].viewProj;
					constants.shadowMatrix1 = sunShadow.cascades[1].viewProj;
					constants.shadowMatrix2 = sunShadow.cascades[2].viewProj;
					constants.shadowMatrix3 = sunShadow.cascades[3].viewProj;
					constants.shadowTexelSizes = Vector4f{
						sunShadow.cascades[0].texelWorldSize, sunShadow.cascades[1].texelWorldSize,
						sunShadow.cascades[2].texelWorldSize, sunShadow.cascades[3].texelWorldSize };
					constants.shadowMapIndex0 = device->GetSrvIndex(registry.GetTexture(passData.shadowMaps[0]));
					constants.shadowMapIndex1 = device->GetSrvIndex(registry.GetTexture(passData.shadowMaps[1]));
					constants.shadowMapIndex2 = device->GetSrvIndex(registry.GetTexture(passData.shadowMaps[2]));
					constants.shadowMapIndex3 = device->GetSrvIndex(registry.GetTexture(passData.shadowMaps[3]));
					constants.shadowCascadeCount = sunShadow.count;
					constants.shadowNormalBiasScale = shadowNormalBiasScale;
					constants.shadowDistance = shadowDistance;
					constants.shadowInvResolution = shadowInvResolution;
					constants.shadowDebugCascades = shadowDebugCascades; // r.Shadow.Visualize
				}
				commandContext.SetPipeline(lightingPipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		// ---- スカイ大気散乱: LUT 生成(CS ×4)→ HDR シーンカラーへフルスクリーン合成。未設定ならスキップ。 ----
		RGTextureHandle sceneColor{ lighting.output };
		// 深度の「現在の」ハンドル。VelocityPass の UseDepthTarget が version を進めるため、
		// それ以降の深度 Read(DebugView/Grid/DebugDraw/HistoryDebug)は必ずこれを使う。
		RGTextureHandle sceneDepth{ gbuffer.depth };
		if (scene != nullptr && scene->GetSkyAtmosphereFeature().IsActive())
		{
			sceneColor = AddSkyAtmospherePasses(graph, scene->GetSkyAtmosphereFeature(), directionalLights,
				GCVarSkyLight.Get() != 0 ? &scene->GetSkyLightFeature() : nullptr, view, gbuffer.depth, sceneColor);
		}

		// ---- ボリューメトリック雲(r.VolumetricClouds): スカイの上へ premultiplied alpha で合成。 ----
		// 単位系(km/惑星半径)と太陽はスカイと共有する(スカイ非アクティブ時は既定パラメータ)。
		const int32_t volumetricCloudsMode{ GCVarVolumetricClouds.Get() };
		if (volumetricCloudsMode != 0)
		{
			const SkyAtmosphereParams defaultSkyParams{};
			const SkyAtmosphereParams& skyParams{ scene != nullptr
				? scene->GetSkyAtmosphereFeature().Parameters() : defaultSkyParams };
			// 1=通常、2〜4=密度パイプラインの段階可視化(白黒)。
			const uint32_t cloudDebugMode{ volumetricCloudsMode >= 2 ? static_cast<uint32_t>(volumetricCloudsMode) : 0u };
			sceneColor = _volumetricCloudsPass->AddPasses(graph, skyParams, directionalLights, view,
				gbuffer.depth, sceneColor, cloudDebugMode);
		}

		// ---- TAA(r.TAA): 雲合成後の HDR へ履歴を蓄積(トーンマップ前=線形色で蓄積が正道)。 ----
		// velocity は動的メッシュのみ描き、静的ピクセルは resolve 内のカメラ再投影がカバーする。
		// ジッタの注入と PerView(prevViewProj/jitter)は ViewportRenderer の責務(ここは消費のみ)。
		if (GCVarTaa.Get() != 0)
		{
			const MeshFeature* meshes{ scene != nullptr ? &scene->GetMeshFeature() : nullptr };
			const VelocityOutput velocityOut{ _velocityPass->AddPass(graph, sceneDepth, meshes, view) };
			sceneDepth = velocityOut.depth; // UseDepthTarget(write 扱い)で version が進む
			sceneColor = _taaPass->AddPass(graph, sceneColor, sceneDepth, velocityOut.velocity, view);
		}

		// ---- ライティング参照スフィア(r.DebugLightingSpheres): カメラ前に IBL 応答の球を並べる。 ----
		// IBL(プローブ優先・無ければスカイ)を Diffuse / Specular で可視化する HUD。球ごとに 1 draw。
		const int32_t lightingSpheresMode{ GCVarDebugLightingSpheres.Get() };
		if (lightingSpheresMode != 0 && scene != nullptr && (probeReady || skyLightReady))
		{
			// カメラ基底(viewToWorld の列)。translation=col3、右/上=col0/col1、前方=-col2(RH: forward=-Z)。
			const Matrix44f viewToWorld{ view.WorldToView().InverseFast() };
			float m[16];
			std::memcpy(m, &viewToWorld, sizeof(m));
			const Vector3f camPos{ m[12], m[13], m[14] };
			const Vector3f camRight{ m[0], m[1], m[2] };
			const Vector3f camUp{ m[4], m[5], m[6] };
			const Vector3f camForward{ -m[8], -m[9], -m[10] };

			// 球 1 個の記述(ワールド中心 + シェーディング種別)。execute ラムダ捕捉のため trivially-destructible に保つ
			// (RenderGraph の制約)ので std::array 固定長で運ぶ。
			struct DebugSphere { Vector3f center; float radius; uint32_t mode; float roughness; float metallic; };
			constexpr float kDist{ 3.0f };    // カメラ前方の距離(固定=画面上サイズ一定)
			constexpr float kRadius{ 0.4f };
			constexpr float kSpacing{ 1.0f }; // 横並び間隔
			constexpr float kRowY{ -0.7f };   // やや下
			constexpr uint32_t kMaxSpheres{ 6 };

			// モード別レイアウト(mode: 0=Diffuse, 1=Specular)。{mode, roughness, metallic}
			struct SphereSpec { uint32_t mode; float roughness; float metallic; };
			std::array<SphereSpec, kMaxSpheres> specs{};
			uint32_t count{ 0 };
			switch (lightingSpheresMode)
			{
			case 1: // 鏡面のみ
				specs[count++] = { 1u, 0.0f, 1.0f };
				break;
			case 2: // Diffuse + Specular(鏡面)
				specs[count++] = { 0u, 0.0f, 0.0f };
				specs[count++] = { 1u, 0.05f, 1.0f };
				break;
			default: // 3 以上: Diffuse + roughness グラデ列(金属)
				specs[count++] = { 0u, 0.0f, 0.0f };
				specs[count++] = { 1u, 0.0f, 1.0f };
				specs[count++] = { 1u, 0.25f, 1.0f };
				specs[count++] = { 1u, 0.5f, 1.0f };
				specs[count++] = { 1u, 0.75f, 1.0f };
				specs[count++] = { 1u, 1.0f, 1.0f };
				break;
			}

			std::array<DebugSphere, kMaxSpheres> spheres{};
			for (uint32_t i{ 0 }; i < count; ++i)
			{
				const float xOffset{ (static_cast<float>(i) - static_cast<float>(count - 1) * 0.5f) * kSpacing };
				const Vector3f center{ camPos + camForward * kDist + camRight * xOffset + camUp * kRowY };
				spheres[i] = { center, kRadius, specs[i].mode, specs[i].roughness, specs[i].metallic };
			}

			const uint32_t irradianceShSrv{ skyIrradianceShSrv };
			const uint32_t prefEnvSrv{ prefilteredEnvSrv };
			const uint32_t brdfLutSrv{ envBrdfLutSrv };
			const uint32_t mipCount{ SkyLightFeature::kPrefilteredMipCount };

			struct SpheresPassData { RGTextureHandle output{}; };
			const SpheresPassData& spherePass{ graph.AddRasterPass<SpheresPassData>(
				u8"DebugLightingSpheres",
				[&](RenderGraphBuilder& builder, SpheresPassData& passData)
				{
					passData.output = builder.UseColorTarget(sceneColor, rhi::RenderTargetAction::Load_Store);
				},
				[device = &_device, pipeline = _debugLightingSpheresPipeline, viewConstantsVa = view.ViewConstants(),
					spheres, count, irradianceShSrv, prefEnvSrv, brdfLutSrv, mipCount](
					const RenderGraphRegistry&, const SpheresPassData&, rhi::CommandContext& commandContext)
				{
					commandContext.SetPipeline(pipeline);
					commandContext.SetViewConstants(viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
					for (uint32_t i{ 0 }; i < count; ++i)
					{
						const DebugSphere& s{ spheres[i] };
						shadergen::gDebugLightingSpheresCB constants{};
						constants.irradianceShIndex = irradianceShSrv;
						constants.prefilteredEnvIndex = prefEnvSrv;
						constants.envBrdfLutIndex = brdfLutSrv;
						constants.prefilteredMipCount = mipCount;
						constants.mode = s.mode;
						constants.roughness = s.roughness;
						constants.metallic = s.metallic;
						constants.sphereCenterRadius = Vector4f{ s.center.GetX(), s.center.GetY(), s.center.GetZ(), s.radius };
						UploadPassConstants(*device, commandContext, constants);
						commandContext.Draw(3, 1, 0, 0);
					}
				}) };
			sceneColor = spherePass.output;
		}

		// ---- バッファ可視化(r.DebugView): 有効時は選択バッファの表示で置き換える。 ----
		// 寄与しないパス(ライティング/スカイ/トーンマップ等)は RenderGraph の参照カウントで自動カリングされる。
		const int32_t debugViewValue{ GCVarDebugView.Get() };
		if (debugViewValue > static_cast<int32_t>(DebugViewMode::None) && debugViewValue < static_cast<int32_t>(DebugViewMode::Count))
		{
			// 深度線形化用の near は射影行列(PerspectiveInfiniteReverseRh)の列3 z 成分(列優先: 要素14)。
			float viewToClipM[16];
			std::memcpy(viewToClipM, &view.ViewToClip(), sizeof(viewToClipM));
			const float nearPlane{ viewToClipM[14] };

			DebugViewInputs inputs{};
			inputs.albedo = gbuffer.baseColor;
			inputs.normal = gbuffer.normal;
			inputs.rm = gbuffer.rm;
			inputs.depth = sceneDepth;
			inputs.ssao = ssaoTerm;
			inputs.sceneColorHdr = sceneColor;
			return _debugViewPass->AddPass(graph, inputs, width, height,
				static_cast<DebugViewMode>(debugViewValue), _tonemapPass->Settings().exposure, nearPlane);
		}

		// ---- 自動露出(r.AutoExposure): HDR シーンカラーから露出を GPU 上で計測・適応する。 ----
		// 無効時はパスを積まない(= コストゼロ。トーンマップはマニュアル露出へフォールバック)。
		RGBufferHandle autoExposureState{};
		if (GCVarAutoExposure.Get() != 0)
		{
			autoExposureState = _autoExposurePass->AddPasses(graph, sceneColor, width, height);
		}

		// ---- トーンマップ(GT + sRGB OETF): HDR → LDR。α に知覚 luma(FXAA 入力)。 ----
		RGTextureHandle ldrColor{ _tonemapPass->AddPass(graph, sceneColor, width, height, autoExposureState) };

		// ---- FXAA(r.Fxaa): LDR + α luma へ掛ける。グリッド等のエディタ描画は AA 後に乗せて鮮明に保つ。 ----
		if (GCVarFxaa.Get() != 0 && GCVarTaa.Get() == 0) // TAA 有効時は二重 AA を避けてスキップ
		{
			ldrColor = _fxaaPass->AddPass(graph, ldrColor, width, height);
		}

		// ---- エディタ床グリッド(r.Grid): tonemap 後の LDR へ Y=0 平面のグリッドを深度テスト付きで
		//      合成する。HDR 段だと exposure×トーンマップで線が飽和するため、あえてここで乗せる。 ----
		if (GCVarGrid.Get() != 0)
		{
			ldrColor = _gridPass->AddPass(graph, ldrColor, sceneDepth, view);
		}

		// ---- デバッグ描画(DebugDrawQueue): ライン群を LDR へ乗せる。キューが空なら no-op。 ----
		// CVar は持たない(積まれた線分の有無がそのままトグル)。深度テストは線分ごとに PS で手動。
		ldrColor = _debugDrawPass->AddPass(graph, ldrColor, sceneDepth, view);

		// ---- トランスフォームギズモ: Update(ホバー/ドラッグ解決)+ ハンドル描画を LDR の最前面へ。 ----
		// 表示は暫定で r.GizmoTest(選択結合層が入ったら選択有無で SetVisible する)。
		TransformGizmo::Get().SetVisible(GCVarGizmoTest.Get() != 0);
		ldrColor = _gizmoPass->AddPass(graph, ldrColor, view);

		// ---- 履歴バッファ検証(r.HistoryDebug): LDR へテンポラル蓄積を適用する(基盤の動作確認用)。 ----
		// mode 1 = 残像(prev が前フレームである証明)、mode 2 = 再投影蓄積(prevViewProj の証明)。
		const int32_t historyDebugMode{ GCVarHistoryDebug.Get() };
		if (historyDebugMode != 0)
		{
			ldrColor = _historyDebugPass->AddPass(graph, view, ldrColor, sceneDepth, historyDebugMode);
		}

		return ldrColor;
	}

	// ReflectionProbe のキャプチャ: probePosition から 6 面(90° FoV・128²)のミニパイプライン
	// (G-Buffer + ライティングのみ。SSAO/スカイ合成/雲/ポストは省略)を実行し、面ごとに
	// プローブのソースキューブへ書き込む(遠平面はスカイキューブで補完)。最後に SH/プリフィルタを焼く。
	void RenderPipeline::AddReflectionProbeCapturePasses(RenderGraph& graph, const RenderScene* scene, const Vector3f& probePosition)
	{
		ReflectionProbeFeature& probe{ scene->GetReflectionProbeFeature() };
		constexpr uint32_t kFaceSize{ ReflectionProbeFeature::kCubemapSize };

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

		// 面ごとの視点基底。キューブ規約(CubeFaceDirection: +X,-X,+Y,-Y,+Z,-Z、v 下向き)と一致させる
		// (right × up = forward の右手直交。uAxis = right、vAxis = -up)。
		struct FaceBasis final
		{
			Vector3f right;
			Vector3f up;
			Vector3f forward;
		};
		static const FaceBasis kFaces[6]{
			{ { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f }, { 1.0f, 0.0f, 0.0f } },   // +X
			{ { 0.0f, 0.0f, 1.0f },  { 0.0f, 1.0f, 0.0f }, { -1.0f, 0.0f, 0.0f } },  // -X
			{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, -1.0f }, { 0.0f, 1.0f, 0.0f } },  // +Y
			{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 0.0f, 1.0f },  { 0.0f, -1.0f, 0.0f } }, // -Y
			{ { 1.0f, 0.0f, 0.0f },  { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, 1.0f } },  // +Z
			{ { -1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f },  { 0.0f, 0.0f, -1.0f } }, // -Z
		};

		constexpr float kHalfPi{ 1.5707963267948966f };
		const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(kHalfPi, 1.0f, 0.1f) };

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
			perView.viewProj = faceView.ViewProj();
			perView.invViewProj = faceView.ViewProj().InverseFast();
			std::memcpy(&perView.cameraWorldPos, &probePosition, sizeof(perView.cameraWorldPos));
			perView.prevViewProj = perView.viewProj;
			perView.prevInvViewProj = perView.invViewProj;
			perView.frameIndex = 0;
			const rhi::TransientAllocation viewConstants{ _device.AllocateTransient(sizeof(perView), 256) };
			std::memcpy(viewConstants.cpuAddress, &perView, sizeof(perView));
			faceView.SetViewConstants(viewConstants.gpuAddress);

			// collect(カリング無し)→ graph 所有メモリへコピー(faceView はループローカルで寿命が短い)。
			for (IRenderFeature* feature : scene->Features())
			{
				feature->CollectDrawPackets(faceView);
			}
			faceView.SortDrawPackets();
			const Span<const DrawPacket> collected{ faceView.GetDrawPackets() };
			const Span<DrawPacket> packets{ graph.AllocateFrameArray<DrawPacket>(collected.size()) };
			if (!collected.empty())
			{
				std::memcpy(packets.data(), collected.data(), collected.size() * sizeof(DrawPacket));
			}

			// ---- 面の G-Buffer(トランジェント 128²)。 ----
			const auto makeFaceTexture = [&](const char8_t* name, rhi::TextureFormat format) -> RGTextureHandle
			{
				rhi::TextureDesc desc{};
				desc.width = kFaceSize;
				desc.height = kFaceSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				return graph.CreateTexture(name, desc);
			};
			const RGTextureHandle faceBaseColor{ makeFaceTexture(u8"ProbeFaceBaseColor", rhi::TextureFormat::B8G8R8A8_Unorm) };
			const RGTextureHandle faceNormal{ makeFaceTexture(u8"ProbeFaceNormal", rhi::TextureFormat::R16G16_Float) };
			const RGTextureHandle faceRm{ makeFaceTexture(u8"ProbeFaceRoughnessMetallic", rhi::TextureFormat::R8G8_Unorm) };
			const RGTextureHandle faceLit{ makeFaceTexture(u8"ProbeFaceLit", rhi::TextureFormat::R16G16B16A16_Float) };

			rhi::TextureDesc faceDepthDesc{};
			faceDepthDesc.width = kFaceSize;
			faceDepthDesc.height = kFaceSize;
			faceDepthDesc.format = rhi::TextureFormat::D32_Float;
			faceDepthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
			faceDepthDesc.clearDepth = 0.0f;
			const RGTextureHandle faceDepth{ graph.CreateTexture(u8"ProbeFaceDepth", faceDepthDesc) };

			struct ProbeGBufferPassData
			{
				RGTextureHandle baseColor{};
				RGTextureHandle normal{};
				RGTextureHandle rm{};
				RGTextureHandle depth{};
				Span<const DrawPacket> packets{};
			};
			const ProbeGBufferPassData& faceGBuffer{ graph.AddRasterPass<ProbeGBufferPassData>(
				u8"ProbeFaceGBuffer",
				[&](RenderGraphBuilder& builder, ProbeGBufferPassData& passData)
				{
					passData.baseColor = builder.UseColorTarget(faceBaseColor, rhi::RenderTargetAction::Clear_Store);
					passData.normal = builder.UseColorTarget(faceNormal, rhi::RenderTargetAction::Clear_Store);
					passData.rm = builder.UseColorTarget(faceRm, rhi::RenderTargetAction::Clear_Store);
					passData.depth = builder.UseDepthTarget(faceDepth, rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
					passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
				},
				[](const RenderGraphRegistry& /*registry*/, const ProbeGBufferPassData& passData, rhi::CommandContext& commandContext)
				{
					for (const DrawPacket& packet : passData.packets)
					{
						packet.Execute(commandContext);
					}
				}) };

			// ---- 面のライティング(SSAO 無し=無効 index。シェーダ側で遮蔽なし扱い)。 ----
			struct ProbeLightingPassData
			{
				RGTextureHandle baseColor{};
				RGTextureHandle normal{};
				RGTextureHandle rm{};
				RGTextureHandle depth{};
				RGTextureHandle output{};
			};
			const ProbeLightingPassData& faceLighting{ graph.AddRasterPass<ProbeLightingPassData>(
				u8"ProbeFaceLighting",
				[&](RenderGraphBuilder& builder, ProbeLightingPassData& passData)
				{
					passData.baseColor = builder.Read(faceGBuffer.baseColor, rhi::PipelineAccess::SrvPixel);
					passData.normal = builder.Read(faceGBuffer.normal, rhi::PipelineAccess::SrvPixel);
					passData.rm = builder.Read(faceGBuffer.rm, rhi::PipelineAccess::SrvPixel);
					passData.depth = builder.Read(faceGBuffer.depth, rhi::PipelineAccess::SrvPixel);
					passData.output = builder.UseColorTarget(faceLit, rhi::RenderTargetAction::Clear_Store);
				},
				[device = &_device, lightingPipeline = _pipeline, pointLights, spotLights, directionalLights,
					viewConstantsVa = viewConstants.gpuAddress, captureShSrv, capturePrefilteredSrv, captureEnvBrdfSrv](
					const RenderGraphRegistry& registry, const ProbeLightingPassData& passData, rhi::CommandContext& commandContext)
				{
					shadergen::gLightingConstantsCB constants{};
					constants.baseColorIndex = device->GetSrvIndex(registry.GetTexture(passData.baseColor));
					constants.normalIndex = device->GetSrvIndex(registry.GetTexture(passData.normal));
					constants.rmIndex = device->GetSrvIndex(registry.GetTexture(passData.rm));
					constants.depthIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
					constants.ssaoIndex = rhi::InvalidBindlessIndex;
					constants.directionalLightBufferIndex = directionalLights->BufferSrv();
					constants.directionalLightCount = directionalLights->LightCount();
					constants.pointLightBufferIndex = pointLights->BufferSrv();
					constants.pointLightCount = pointLights->LightCount();
					constants.spotLightBufferIndex = spotLights->BufferSrv();
					constants.spotLightCount = spotLights->LightCount();
					constants.skyIrradianceShIndex = captureShSrv;
					constants.prefilteredEnvIndex = capturePrefilteredSrv;
					constants.envBrdfLutIndex = captureEnvBrdfSrv;
					constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
					commandContext.SetPipeline(lightingPipeline);
					commandContext.SetViewConstants(viewConstantsVa);
					UploadPassConstants(*device, commandContext, constants);
					commandContext.Draw(3, 1, 0, 0);
				}) };

			// ---- 面をプローブキューブへ(遠平面はスカイ補完)。 ----
			sourceCube = probe.AddFaceCopyPass(graph, face, faceLighting.output, faceGBuffer.depth, skyCubeSrv, sourceCube);
		}

		probe.FinishCapture(graph, sourceCube);
	}

	RGTextureHandle RenderPipeline::AddSkyAtmospherePasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
		const DirectionalLightFeature* directionalLights, SkyLightFeature* skyLight, RenderView& view,
		RGTextureHandle sceneDepth, RGTextureHandle sceneColor)
	{
		const SkyAtmosphereParams& params{ sky.Parameters() };

		// ---- GPU 定数(SkyAtmosphereCommon.slang の SkyAtmosphereConstants の生成ミラー)を組み立てる。
		//      各パスの execute で XxxPassConstants(b2)へネストして upload する。 ----
		shadergen::SkyAtmosphereConstants atmosphere{};

		// world(Y-up・任意単位)→ スカイ空間(惑星中心原点・Z-up・km)。
		// X+90° 回転(Y_w→Z_sky, Z_w→-Y_sky)+ 一様スケール km + Z 平行移動(world Y=0 が地表)。
		const float km{ params.kilometersPerWorldUnit };
		const Matrix44f skyFromWorld{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ km, km, km },
			Quaternion::FromRotationX(0.5f * Math::Pi),
			Vector3f{ 0.0f, 0.0f, params.bottomRadiusKm }) };
		const Matrix44f skyInvViewProj{ skyFromWorld * view.ViewProj().InverseFast() };
		// 列 0..3 は連続配置(.g.h の offsetof static_assert が保証)なので行列を丸ごと memcpy できる。
		static_assert(sizeof(Matrix44f) == 4 * sizeof(Vector4f));
		std::memcpy(&atmosphere.skyInvViewProjCol0, &skyInvViewProj, sizeof(Matrix44f));

		// カメラ位置は view 行列の逆の平行移動列(列優先: 要素 12..14)から取り、スカイ空間へ変換する。
		const Matrix44f worldFromView{ view.WorldToView().InverseFast() };
		float worldFromViewM[16];
		std::memcpy(worldFromViewM, &worldFromView, sizeof(worldFromViewM));
		atmosphere.cameraPosKm = Vector3f{
			worldFromViewM[12] * km,
			-worldFromViewM[14] * km,
			worldFromViewM[13] * km + params.bottomRadiusKm };

		// 太陽方向とイルミナンス。既定はシーン先頭の DirectionalLight に連動する(方向 = 進行方向の逆、
		// イルミナンス = 色 × 強度)。シーンライティングと空が1つのノブで整合する。
		// ライトが無い/連動オフならコンポーネント由来の値を使う。
		float sunWorld[3]{ params.sunDirection[0], params.sunDirection[1], params.sunDirection[2] };
		float sunIlluminance[3]{ params.sunIlluminance[0], params.sunIlluminance[1], params.sunIlluminance[2] };
		if (params.useDirectionalLightAsSun && directionalLights != nullptr)
		{
			GpuDirectionalLight light{};
			if (directionalLights->TryGetFirstLight(light))
			{
				sunWorld[0] = -light.direction[0];
				sunWorld[1] = -light.direction[1];
				sunWorld[2] = -light.direction[2];
				sunIlluminance[0] = light.color[0] * light.intensity;
				sunIlluminance[1] = light.color[1] * light.intensity;
				sunIlluminance[2] = light.color[2] * light.intensity;
			}
		}
		// スカイ空間へは回転のみ適用する(長さは binder/ライト側で正規化済み)。
		atmosphere.sunDirection = Vector3f{ sunWorld[0], -sunWorld[2], sunWorld[1] };

		const auto toVector3 = [](const float (&v)[3]) { return Vector3f{ v[0], v[1], v[2] }; };
		atmosphere.rayleighScattering = toVector3(params.rayleighScattering);
		atmosphere.mieScattering = toVector3(params.mieScattering);
		atmosphere.mieExtinction = toVector3(params.mieExtinction);
		float mieAbsorption[3];
		for (int i{ 0 }; i < 3; ++i)
		{
			const float absorption{ params.mieExtinction[i] - params.mieScattering[i] };
			mieAbsorption[i] = absorption > 0.0f ? absorption : 0.0f;
		}
		atmosphere.mieAbsorption = toVector3(mieAbsorption);
		atmosphere.absorptionExtinction = toVector3(params.absorptionExtinction);
		atmosphere.groundAlbedo = toVector3(params.groundAlbedo);
		atmosphere.sunIlluminance = toVector3(sunIlluminance);

		atmosphere.rayleighDensityExpScale = -1.0f / params.rayleighScaleHeightKm;
		atmosphere.mieDensityExpScale = -1.0f / params.mieScaleHeightKm;
		atmosphere.miePhaseG = params.miePhaseG;
		atmosphere.bottomRadiusKm = params.bottomRadiusKm;
		atmosphere.topRadiusKm = params.topRadiusKm;
		atmosphere.multipleScatteringFactor = params.multipleScatteringFactor;

		// オゾン層の 2 区間線形密度(地球: 高度 25km まで線形増加 → 以降線形減少。Bruneton の layer 定義)。
		atmosphere.absorptionDensity0LayerWidth = 25.0f;
		atmosphere.absorptionDensity0ConstantTerm = -2.0f / 3.0f;
		atmosphere.absorptionDensity0LinearTerm = 1.0f / 15.0f;
		atmosphere.absorptionDensity1ConstantTerm = 8.0f / 3.0f;
		atmosphere.absorptionDensity1LinearTerm = -1.0f / 15.0f;

		atmosphere.rayMarchMinMaxSpp = Vector2f{ params.rayMarchMinSpp, params.rayMarchMaxSpp };
		atmosphere.screenResolution = Vector2f{ static_cast<float>(view.Width()), static_cast<float>(view.Height()) };
		atmosphere.transmittanceLutSize = Vector2f{
			static_cast<float>(SkyAtmosphereFeature::kTransmittanceLutWidth),
			static_cast<float>(SkyAtmosphereFeature::kTransmittanceLutHeight) };
		atmosphere.skyViewLutSize = Vector2f{
			static_cast<float>(SkyAtmosphereFeature::kSkyViewLutWidth),
			static_cast<float>(SkyAtmosphereFeature::kSkyViewLutHeight) };
		atmosphere.multiScatteringLutRes = static_cast<float>(SkyAtmosphereFeature::kMultiScatteringLutRes);

		// ---- LUT(トランジェント・毎フレーム再生成)。すべて RGBA16F、CS 書き込み → 後段で SRV。 ----
		const auto makeLut = [&](const char8_t* name, uint32_t width, uint32_t height) -> RGTextureHandle
		{
			rhi::TextureDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return graph.CreateTexture(name, desc);
		};
		const RGTextureHandle transmittanceLut{ makeLut(u8"SkyTransmittanceLut",
			SkyAtmosphereFeature::kTransmittanceLutWidth, SkyAtmosphereFeature::kTransmittanceLutHeight) };
		const RGTextureHandle multiScatteringLut{ makeLut(u8"SkyMultiScatteringLut",
			SkyAtmosphereFeature::kMultiScatteringLutRes, SkyAtmosphereFeature::kMultiScatteringLutRes) };
		const RGTextureHandle skyViewLut{ makeLut(u8"SkyViewLut",
			SkyAtmosphereFeature::kSkyViewLutWidth, SkyAtmosphereFeature::kSkyViewLutHeight) };

		rhi::TextureDesc apDesc{};
		apDesc.width = SkyAtmosphereFeature::kAerialPerspectiveResolution;
		apDesc.height = SkyAtmosphereFeature::kAerialPerspectiveResolution;
		apDesc.depthOrArraySize = static_cast<uint16_t>(SkyAtmosphereFeature::kAerialPerspectiveResolution);
		apDesc.dimension = rhi::TextureDimension::Texture3D;
		apDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		apDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle aerialPerspectiveLut{ graph.CreateTexture(u8"SkyAerialPerspectiveLut", apDesc) };

		struct SkyLutPassData
		{
			RGTextureHandle output{};
			RGTextureHandle transmittance{};
			RGTextureHandle multiScattering{};
		};

		// ---- 透過率 LUT(8x8 スレッドグループ)。 ----
		const SkyLutPassData& transmittancePass{ graph.AddComputePass<SkyLutPassData>(
			u8"SkyTransmittanceLut",
			[&](RenderGraphBuilder& builder, SkyLutPassData& passData)
			{
				passData.output = builder.Write(transmittanceLut, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = sky.TransmittanceLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyTransmittanceLut.slang の SkyTransmittanceLutPassConstants の生成ミラー。
				shadergen::gSkyTransmittanceConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.output));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(SkyAtmosphereFeature::kTransmittanceLutWidth + 7) / 8,
					(SkyAtmosphereFeature::kTransmittanceLutHeight + 7) / 8, 1);
			}) };

		// ---- 多重散乱 LUT(1 テクセル = 1 グループ、Z 64 方向を groupshared で合算)。 ----
		const SkyLutPassData& multiScatteringPass{ graph.AddComputePass<SkyLutPassData>(
			u8"SkyMultiScatteringLut",
			[&](RenderGraphBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(transmittancePass.output, rhi::PipelineAccess::SrvCompute);
				passData.output = builder.Write(multiScatteringLut, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = sky.MultiScatteringLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyMultiScatteringLut.slang の SkyMultiScatteringLutPassConstants の生成ミラー。
				shadergen::gSkyMultiScatteringConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = device->GetSrvIndex(registry.GetTexture(passData.transmittance));
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.output));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					SkyAtmosphereFeature::kMultiScatteringLutRes,
					SkyAtmosphereFeature::kMultiScatteringLutRes, 1);
			}) };

		// ---- SkyView LUT(8x8 スレッドグループ)。 ----
		const SkyLutPassData& skyViewPass{ graph.AddComputePass<SkyLutPassData>(
			u8"SkyViewLut",
			[&](RenderGraphBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(transmittancePass.output, rhi::PipelineAccess::SrvCompute);
				passData.multiScattering = builder.Read(multiScatteringPass.output, rhi::PipelineAccess::SrvCompute);
				passData.output = builder.Write(skyViewLut, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = sky.SkyViewLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyViewLut.slang の SkyViewLutPassConstants の生成ミラー。
				shadergen::gSkyViewConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = device->GetSrvIndex(registry.GetTexture(passData.transmittance));
				constants.multiScatteringLutIndex = device->GetSrvIndex(registry.GetTexture(passData.multiScattering));
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.output));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Dispatch(
					(SkyAtmosphereFeature::kSkyViewLutWidth + 7) / 8,
					(SkyAtmosphereFeature::kSkyViewLutHeight + 7) / 8, 1);
			}) };

		// ---- Procedural SkyLight: SkyView LUT からキューブへ展開して IBL(SH9/プリフィルタ)を毎フレーム焼く。
		//      太陽方向・大気変化に自動追従(UE の Real-Time Capture 相当)。 ----
		if (skyLight != nullptr)
		{
			skyLight->CaptureFromSkyView(graph, skyViewPass.output,
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&atmosphere), sizeof(atmosphere) });
		}

		// ---- エアリアルパースペクティブ 3D LUT(4x4x4 スレッドグループ、32^3)。 ----
		const SkyLutPassData& aerialPerspectivePass{ graph.AddComputePass<SkyLutPassData>(
			u8"SkyAerialPerspectiveLut",
			[&](RenderGraphBuilder& builder, SkyLutPassData& passData)
			{
				passData.transmittance = builder.Read(transmittancePass.output, rhi::PipelineAccess::SrvCompute);
				passData.multiScattering = builder.Read(multiScatteringPass.output, rhi::PipelineAccess::SrvCompute);
				passData.output = builder.Write(aerialPerspectiveLut, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = sky.AerialPerspectiveLutPipeline(), atmosphere](
				const RenderGraphRegistry& registry, const SkyLutPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyAerialPerspectiveLut.slang の SkyAerialPerspectiveLutPassConstants の生成ミラー。
				shadergen::gSkyAerialPerspectiveConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = device->GetSrvIndex(registry.GetTexture(passData.transmittance));
				constants.multiScatteringLutIndex = device->GetSrvIndex(registry.GetTexture(passData.multiScattering));
				constants.outputUavIndex = device->GetUavIndex(registry.GetTexture(passData.output));
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				constexpr uint32_t groups{ SkyAtmosphereFeature::kAerialPerspectiveResolution / 4 };
				commandContext.Dispatch(groups, groups, groups);
			}) };

		// ---- スカイ合成: 深度 + LUT 群を読み、lit color へ premultiplied alpha でブレンドする。 ----
		uint32_t skyFlags{ 0 };
		if (params.fastSky) { skyFlags |= kSkyFlagFastSky; }
		if (params.fastAerialPerspective) { skyFlags |= kSkyFlagFastAerialPerspective; }
		if (params.renderSunDisk) { skyFlags |= kSkyFlagRenderSunDisk; }

		struct SkyRayMarchPassData
		{
			RGTextureHandle transmittance{};
			RGTextureHandle multiScattering{};
			RGTextureHandle skyView{};
			RGTextureHandle aerialPerspective{};
			RGTextureHandle depth{};
			RGTextureHandle output{};
		};
		const SkyRayMarchPassData& skyPass{ graph.AddRasterPass<SkyRayMarchPassData>(
			u8"SkyRayMarching",
			[&](RenderGraphBuilder& builder, SkyRayMarchPassData& passData)
			{
				passData.transmittance = builder.Read(transmittancePass.output, rhi::PipelineAccess::SrvPixel);
				passData.multiScattering = builder.Read(multiScatteringPass.output, rhi::PipelineAccess::SrvPixel);
				passData.skyView = builder.Read(skyViewPass.output, rhi::PipelineAccess::SrvPixel);
				passData.aerialPerspective = builder.Read(aerialPerspectivePass.output, rhi::PipelineAccess::SrvPixel);
				passData.depth = builder.Read(sceneDepth, rhi::PipelineAccess::SrvPixel);
				passData.output = builder.UseColorTarget(sceneColor, rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = sky.RayMarchingPipeline(), atmosphere, skyFlags](
				const RenderGraphRegistry& registry, const SkyRayMarchPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。SkyRayMarching.slang の SkyRayMarchingPassConstants の生成ミラー。
				shadergen::gSkyRayMarchingConstantsCB constants{};
				constants.atmosphere = atmosphere;
				constants.transmittanceLutIndex = device->GetSrvIndex(registry.GetTexture(passData.transmittance));
				constants.multiScatteringLutIndex = device->GetSrvIndex(registry.GetTexture(passData.multiScattering));
				constants.skyViewLutIndex = device->GetSrvIndex(registry.GetTexture(passData.skyView));
				constants.aerialPerspectiveLutIndex = device->GetSrvIndex(registry.GetTexture(passData.aerialPerspective));
				constants.depthTextureIndex = device->GetSrvIndex(registry.GetTexture(passData.depth));
				constants.flags = skyFlags;
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		return skyPass.output;
	}
}
