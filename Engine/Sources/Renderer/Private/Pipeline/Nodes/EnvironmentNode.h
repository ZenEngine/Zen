#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/ReflectionProbeFeature.h> // ReflectionProbeHandle
#include <ZnCore/Math/Vector3.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class CascadedShadowRenderer;
	class LocalShadowRenderer;
	struct ShadowOutput;
	struct LocalShadowOutput;

	/**
	* 環境維持(AfterShadows): SDSM の CPU 深度リダクション、スカイライト(IBL)の焼き込み、ReflectionProbe の
	* one-shot キャプチャ(ライティング/シャドウ/大気のミニパイプライン)。
	*/
	class EnvironmentNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Environment")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit EnvironmentNode(const RenderPipelineBuildContext& context);
		~EnvironmentNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		/**
		* ReflectionProbe のキャプチャ: probePosition から 6 面(90°FoV)のミニパイプライン
		* (G-Buffer + ライティング。SSAO/スカイ合成/ポストは省略、遠平面はスカイキューブで補完)を積み、
		* feature の SH/プリフィルタへ焼く。one-shot(トリガ時のみ)。
		*/
		void AddReflectionProbeCapturePasses(RenderPipelineContext& ctx, ReflectionProbeHandle probeHandle,
			const Vector3f& probePosition, const ShadowOutput& mainSunShadow, const LocalShadowOutput& localShadow);

	private:
		rhi::Device& _device;

	};
}
