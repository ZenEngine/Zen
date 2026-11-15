#pragma once

#include "../../Sky/SkyAtmosphereRenderer.h"
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class EnvironmentBackgroundPass;
	class RenderScene;
	class VolumetricCloudsPass;

	/**
	* 背景(BeforeSky): 大気散乱(LUT → 合成)/ HDR 環境マップ / チェッカーボード、雲(半解像度再構成+テンポラル)。
	* 結果 = FrameSceneColor::color の差し替えと、大気散乱 LUT(AddPasses の戻り値)。
	*/
	class SkyRenderer final
	{
	public:
		explicit SkyRenderer(const RenderPipelineBuildContext& context);
		~SkyRenderer();

		/**
		* 雲影マップ → CloudShadowMapOutput(雲を描くシーン・ビューだけ。シャドウの後・ライティングの前)。
		*/
		void AddCloudShadowMap(RenderFrame& ctx);
		/**
		* 空(大気散乱 / HDR 環境マップ / スタジオ背景)と雲を FrameSceneColor::color へ合成する。
		* 戻り値 = 大気散乱 LUT(水が大気減光に使う。スカイ非アクティブ・正射影は無効 = 透過率 1)。
		*/
		[[nodiscard]] FrameSkyLuts AddPasses(RenderFrame& ctx);

		[[nodiscard]] SkyAtmosphereRenderer& Atmosphere() noexcept { return _atmosphere; }
		[[nodiscard]] VolumetricCloudsPass& Clouds() noexcept { return *_volumetricCloudsPass; }
		/** このシーンで雲を描くか(scene 設定 × feature の有無 × r.VolumetricClouds.ForceScene)。 */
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
