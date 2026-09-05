#pragma once

#include "SkyAtmosphereRenderer.h"
#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class EnvironmentBackgroundPass;
	class RenderScene;
	class VolumetricCloudsPass;

	/**
	* 背景(BeforeSky): 大気散乱(LUT → 合成)/ HDR 環境マップ / チェッカーボード、雲(半解像度再構成+テンポラル)。
	* 成果 = SceneColor 差し替え、Blackboard の SkyTransmittanceLut / SkyAerialPerspectiveLut。
	*/
	class SkyNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Sky")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit SkyNode(const RenderPipelineBuildContext& context);
		~SkyNode() override;

		void BuildGraph(RenderPipelineContext& ctx) override;

		[[nodiscard]] SkyAtmosphereRenderer& Atmosphere() noexcept { return _atmosphere; }
		[[nodiscard]] VolumetricCloudsPass& Clouds() noexcept { return *_volumetricCloudsPass; }
		/** このシーンで雲を描くか(scene 設定 × feature の有無 × r.cloud.forceScene)。 */
		[[nodiscard]] bool SceneWantsVolumetricClouds(const RenderScene* scene) const;
		/** scene の雲パラメータを雲パスへ反映する(revision で差分適用)。 */
		void ApplySceneCloudParams(const RenderScene* scene);

	private:
		rhi::Device& _device;
		SkyAtmosphereRenderer _atmosphere;                                // 大気散乱(LUT ×4 → 合成)。プローブキャプチャも使う
		std::unique_ptr<VolumetricCloudsPass> _volumetricCloudsPass;       // ボリューメトリック雲(r.VolumetricClouds)
		std::unique_ptr<EnvironmentBackgroundPass> _environmentBackgroundPass; // HDR 環境マップ背景(SkyLight の equirect ソース設定時)
		bool _environmentBackground{ true };                              // 環境を背景に描くか(desc 由来)
	};
}
