#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include "DebugSpheresNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "RayTracingNode.h"
#include "SkyNode.h"

#include "../../RayTracing/GiProbeVolume.h"
#include <Passes/DebugLightingSpheres.PsDebugLightingSpheres.g.h>

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Math/Vector3.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/LightUnits.h>   // ExposureFromEv100 / PhysicalEv100ToMeasurement
#include <ZnRenderer/RenderViewState.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogDebugSpheres, Info, All);
	}

	void DebugSpheresNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::AfterTransparents, 0)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<LightInputsProduct>().Requires<ProbeBakeProduct>()
			.Optional<PathTracerStateProduct>().Modifies<SceneColorProduct>();
	}

	DebugSpheresNode::DebugSpheresNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		rhi::GraphicsPipelineDesc sphereDesc{};
		sphereDesc.vertexShader = context.shaders.GetBytecode("Passes.DebugLightingSpheres", "VsDebugLightingSpheres");
		sphereDesc.pixelShader = context.shaders.GetBytecode("Passes.DebugLightingSpheres", "PsDebugLightingSpheres");
		sphereDesc.topology = rhi::PrimitiveTopology::TriangleList;
		sphereDesc.raster.cullMode = rhi::CullMode::None;
		sphereDesc.depthStencil.depthTestEnable = false;
		sphereDesc.depthStencil.depthWriteEnable = false;
		sphereDesc.numColorTargets = 1;
		sphereDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		sphereDesc.depthFormat = rhi::TextureFormat::Undefined;
		sphereDesc.debugName = u8"DebugLightingSpheresPipeline";
		_debugLightingSpheresPipeline = context.psoCache.GetOrCreate(sphereDesc);
	}

	DebugSpheresNode::~DebugSpheresNode()
	{

	}

	void DebugSpheresNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };
		GiProbeVolume* const probeVolume{ OptionalProduct<ProbeBakeProduct>(ctx).volume };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		RGTextureHandle sceneColor{ sceneColorIn };
		const RGTextureHandle sceneDepth{ sceneDepthIn };
		const bool skyLightReady{ lightInputs.skyLightReady };
		const uint32_t skyIrradianceShSrv{ lightInputs.skyIrradianceShSrv };
		const uint32_t prefilteredEnvSrv{ lightInputs.prefilteredEnvSrv };
		const uint32_t envBrdfLutSrv{ lightInputs.envBrdfLutSrv };

		// ---- プローブ格子のデバッグ球(r.GI.ShowProbes): 焼かれた SH がそのまま見える。 ----
		// HDR ラスタなので TAA より前(TAA/Bloom 出力は RTV 無し)。遮蔽は深度 SRV の手動比較。
		if (GCVarGiShowProbes.Get() != 0)
		{
			if (!pathTracerActive && probeVolume != nullptr && _device.SupportsRayTracing())
			{
				// 無効マーカーを表示基準で描くための露出。**パスは積まない**(自動露出は後段の
				// PostProcess が積む。ここで ResolveExposure を呼ぶと適応が 1 フレームに 2 回進む)ので、
				// 常駐の状態バッファを直接読む = 1 フレーム前の値。Manual view はその設定値を渡す。
				const ExposureParams& exposureSettings{ PostProcessOf(view).Get<ExposureParams>() };
				const float manualExposure{ exposureSettings.mode == ExposureMode::Manual
					? ExposureFromEv100(PhysicalEv100ToMeasurement(exposureSettings.manualEV100)) : 1.0f };
				const uint32_t exposureStateSrv{ ctx.state.autoExposure.exposure.IsValid()
					? _device.GetSrvIndex(ctx.state.autoExposure.exposure) : rhi::InvalidBindlessIndex };
				sceneColor = probeVolume->AddDebugSpheresPass(graph, sceneColor, sceneDepth, view,
					exposureStateSrv, manualExposure);
			}
			else if (!_showProbesSkipLogged)
			{
				// この view ではノードの前提が揃っていない。黙って描かないと原因が追えないので 1 回だけ出す。
				_showProbesSkipLogged = true;
				ZEN_LOG(LogDebugSpheres, Warning,
					u8"[GI] r.GI.ShowProbes: この view では描けません(パストレーサ={Pt} ボリューム={Volume}"
					u8" レイトレ対応={Rt})",
					pathTracerActive ? 1 : 0, probeVolume != nullptr ? 1 : 0,
					_device.SupportsRayTracing() ? 1 : 0);
			}
		}

		// ---- ライティング参照スフィア(r.DebugLightingSpheres): カメラ前に IBL 応答の球を並べる。 ----
		// ※ TAA より前に置くこと: TAA/Bloom の出力はコンピュート出力(RenderTarget 用途なし=RTV 無し)なので
		//   ここでラスタのカラーターゲットにはできない(後段に置くと BeginRendering の RTV アサートで落ちる)。
		// IBL(プローブ優先・無ければスカイ)を Diffuse / Specular で可視化する HUD。球ごとに 1 draw。
		// IBL 参照球はスカイ IBL の応答を可視化する(ローカルプローブは位置依存になったため対象外)。
		const int32_t lightingSpheresMode{ GCVarDebugLightingSpheres.Get() };
		if (!pathTracerActive && lightingSpheresMode != 0 && scene != nullptr && skyLightReady)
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
				[&](RasterPassBuilder& builder, SpheresPassData& passData)
				{
					passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
				},
				[device = &_device, pipeline = _debugLightingSpheresPipeline, viewConstantsVa = view.ViewConstants(),
					spheres, count, irradianceShSrv, prefEnvSrv, brdfLutSrv, mipCount](
					const RenderGraphRegistry&, const SpheresPassData&, rhi::CommandContext& commandContext)
				{
					commandContext.SetPipeline(pipeline);
					SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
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
		ctx.Write<SceneColorProduct>(sceneColor);
	}

}
