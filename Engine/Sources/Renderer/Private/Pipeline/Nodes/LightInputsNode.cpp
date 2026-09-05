#include "LightInputsNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "SkyNode.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <cstdint>

namespace zen
{
	void LightInputsNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeLighting, 30).After(u8"Environment").Produces<LightInputsProduct>();
	}

	LightInputsNode::LightInputsNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{

	}

	LightInputsNode::~LightInputsNode()
	{

	}

	void LightInputsNode::BuildGraph(RenderPipelineContext& ctx)
	{
		LightInputsProduct::Type lightInputs{};

		const RenderScene* const scene{ ctx.scene };

		// ---- ライティングパス: G-Buffer + 深度を読み、ライトを累積して viewportColor へ書く。 ----
		// ライトは scene が所有する種別ごとの feature(保持型)の GPU バッファを pull する(scene 無しは件数 0)。
		const PointLightFeature* pointLights{ scene != nullptr ? &scene->GetPointLightFeature() : nullptr };
		const SpotLightFeature* spotLights{ scene != nullptr ? &scene->GetSpotLightFeature() : nullptr };
		const DirectionalLightFeature* directionalLights{ scene != nullptr ? &scene->GetDirectionalLightFeature() : nullptr };
		// スカイライト(IBL)。キャプチャ翌フレームから有効(未キャプチャ/準備前は invalid = シェーダ側で定数環境光へ)。
		const SkyLightFeature* skyLight{ scene != nullptr ? &scene->GetSkyLightFeature() : nullptr };
		const bool skyLightReady{ skyLight != nullptr && GCVarSkyLight.Get() != 0 && skyLight->IsReadyForSampling() };
		// ローカル反射プローブ(複数・Sphere/Box 影響形状)。スカイを**基底レイヤー**に、ライティング側が
		// サイズ降順のペインターズ合成(ネスト対応)で上書きする(旧: 単一プローブでスカイ置換、は廃止)。
		// EnvBRDF LUT はシーン非依存なので SkyLight のものを共用。
		const ReflectionProbeFeature* reflectionProbe{ scene != nullptr ? &scene->GetReflectionProbeFeature() : nullptr };
		const bool probeReady{ reflectionProbe != nullptr && reflectionProbe->AnyReady() };
		const uint32_t skyOnlyShSrv{ skyLightReady ? skyLight->IrradianceShSrv() : rhi::InvalidBindlessIndex };
		const uint32_t skyIrradianceShSrv{ skyOnlyShSrv };
		const uint32_t prefilteredEnvSrv{ skyLightReady ? skyLight->PrefilteredCubemapSrv() : rhi::InvalidBindlessIndex };
		const uint32_t envBrdfLutSrv{ (probeReady || skyLightReady) && skyLight != nullptr
			? skyLight->EnvBrdfLutSrv() : rhi::InvalidBindlessIndex };

		// 成果(ライティング/PT/スカイ/雲/デバッグ球が読む)。
		lightInputs.pointLights = pointLights;
		lightInputs.spotLights = spotLights;
		lightInputs.directionalLights = directionalLights;
		lightInputs.skyLight = skyLight;
		lightInputs.skyLightReady = skyLightReady;
		lightInputs.probeReady = probeReady;
		lightInputs.skyOnlyShSrv = skyOnlyShSrv;
		lightInputs.skyIrradianceShSrv = skyIrradianceShSrv;
		lightInputs.prefilteredEnvSrv = prefilteredEnvSrv;
		lightInputs.envBrdfLutSrv = envBrdfLutSrv;
		lightInputs.reflectionProbeBufferSrv = probeReady ? reflectionProbe->ProbeBufferSrv() : rhi::InvalidBindlessIndex;
		lightInputs.reflectionProbeCount = probeReady ? reflectionProbe->ProbeCount() : 0;
		ctx.Write<LightInputsProduct>(lightInputs);
	}

}
