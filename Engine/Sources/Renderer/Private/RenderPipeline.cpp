#include <ZnRenderer/RenderPipeline.h>
#include "AutoExposurePass.h"
#include "DebugViewPass.h"
#include "GridPass.h"
#include "SSAOPass.h"
#include "TonemapPass.h"
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/GpuSkyAtmosphere.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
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
#include <ZnShaders/SkyAtmosphere/SkyTransmittanceLut.CsSkyTransmittanceLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyMultiScatteringLut.CsSkyMultiScatteringLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyViewLut.CsSkyViewLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyAerialPerspectiveLut.CsSkyAerialPerspectiveLut.g.h>
#include <ZnShaders/SkyAtmosphere/SkyRayMarching.PsSkyRayMarching.g.h>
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

		// 自動露出(ヒストグラム + EV100)。トーンマップの露出を GPU 常駐値で毎フレーム更新する。
		_autoExposurePass = std::make_unique<AutoExposurePass>(device, shaders);

		// トーンマップ(GT + sRGB OETF)。HDR シーンカラーを最終段で LDR へ変換する。
		_tonemapPass = std::make_unique<TonemapPass>(device, shaders);

		// バッファ可視化(r.DebugView)。有効時はトーンマップの代わりに選択バッファを表示する。
		_debugViewPass = std::make_unique<DebugViewPass>(device, shaders);

		// エディタ床グリッド(r.Grid)。フルスクリーンで Y=0 平面へ合成する。
		_gridPass = std::make_unique<GridPass>(device, shaders);
	}

	RenderPipeline::~RenderPipeline()
	{
		if (_pipeline.IsValid()) { _device.DestroyPipeline(_pipeline); }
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

		// ---- スカイライト: 環境 BRDF LUT を永続テクスチャへ初回のみ焼く(以後のフレームは no-op)。 ----
		if (scene != nullptr)
		{
			scene->GetSkyLightFeature().AddPasses(graph);
		}

		// ---- SSAO(XeGTAO): 深度+法線から AO term(R8_Uint、255 = 遮蔽なし)を計算する。 ----
		const RGTextureHandle ssaoTerm{ _ssaoPass->AddPasses(graph, view, gbuffer.depth, gbuffer.normal) };

		// ---- ライティングパス: G-Buffer + 深度を読み、ライトを累積して viewportColor へ書く。 ----
		// ライトは scene が所有する種別ごとの feature(保持型)の GPU バッファを pull する(scene 無しは件数 0)。
		const PointLightFeature* pointLights{ scene != nullptr ? &scene->GetPointLightFeature() : nullptr };
		const DirectionalLightFeature* directionalLights{ scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr };
		const rhi::PipelineHandle lightingPipeline{ _pipeline };
		const rhi::GpuVirtualAddress viewConstantsVa{ view.ViewConstants() };
		// スカイライト(IBL)。キャプチャ翌フレームから有効(未キャプチャ/準備前は invalid = シェーダ側で定数環境光へ)。
		const SkyLightFeature* skyLight{ scene != nullptr ? &scene->GetSkyLightFeature() : nullptr };
		const bool skyLightReady{ skyLight != nullptr && skyLight->IsReadyForSampling() };
		const uint32_t skyIrradianceShSrv{ skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex };
		const uint32_t prefilteredEnvSrv{ skyLightReady ? skyLight->PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex };
		const uint32_t envBrdfLutSrv{ skyLightReady ? skyLight->EnvBrdfLutSrv() : rhi::InvalidBindlessIndex };
		struct LightingPassData
		{
			RGTextureHandle baseColor{};
			RGTextureHandle normal{};
			RGTextureHandle rm{};
			RGTextureHandle depth{};
			RGTextureHandle ssao{};
			RGTextureHandle output{};
		};
		const LightingPassData& lighting{ graph.AddRasterPass<LightingPassData>(
			u8"Passes.DeferredLighting",
			[&](RenderGraphBuilder& builder, LightingPassData& passData)
			{
				passData.baseColor = builder.Read(gbuffer.baseColor, rhi::PipelineAccess::SrvPixel);
				passData.normal = builder.Read(gbuffer.normal, rhi::PipelineAccess::SrvPixel);
				passData.rm = builder.Read(gbuffer.rm, rhi::PipelineAccess::SrvPixel);
				passData.depth = builder.Read(gbuffer.depth, rhi::PipelineAccess::SrvPixel);
				passData.ssao = builder.Read(ssaoTerm, rhi::PipelineAccess::SrvPixel);
				passData.output = builder.UseColorTarget(viewportColor, rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, lightingPipeline, pointLights, directionalLights, viewConstantsVa,
				skyIrradianceShSrv, prefilteredEnvSrv, envBrdfLutSrv](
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
				constants.skyIrradianceShIndex = skyIrradianceShSrv;
				constants.prefilteredEnvIndex = prefilteredEnvSrv;
				constants.envBrdfLutIndex = envBrdfLutSrv;
				constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
				commandContext.SetPipeline(lightingPipeline);
				commandContext.SetViewConstants(viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		// ---- スカイ大気散乱: LUT 生成(CS ×4)→ HDR シーンカラーへフルスクリーン合成。未設定ならスキップ。 ----
		RGTextureHandle sceneColor{ lighting.output };
		if (scene != nullptr && scene->GetSkyAtmosphereFeature().IsActive())
		{
			sceneColor = AddSkyAtmospherePasses(graph, scene->GetSkyAtmosphereFeature(), directionalLights, view, gbuffer.depth, sceneColor);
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
			inputs.depth = gbuffer.depth;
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

		// ---- トーンマップ(GT + sRGB OETF): HDR → LDR。 ----
		RGTextureHandle ldrColor{ _tonemapPass->AddPass(graph, sceneColor, width, height, autoExposureState) };

		// ---- エディタ床グリッド(r.Grid): tonemap 後の LDR へ Y=0 平面のグリッドを深度テスト付きで
		//      合成する。HDR 段だと exposure×トーンマップで線が飽和するため、あえてここで乗せる。 ----
		if (GCVarGrid.Get() != 0)
		{
			ldrColor = _gridPass->AddPass(graph, ldrColor, gbuffer.depth, view);
		}

		return ldrColor;
	}

	RGTextureHandle RenderPipeline::AddSkyAtmospherePasses(RenderGraph& graph, const SkyAtmosphereFeature& sky,
		const DirectionalLightFeature* directionalLights, RenderView& view,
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
