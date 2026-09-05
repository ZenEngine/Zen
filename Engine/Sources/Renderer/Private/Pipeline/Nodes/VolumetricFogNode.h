#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class VolumetricFogPass;

	/**
	* Volumetric Fog(AfterSky。スカイ/雲の後・水の前): froxel へ注入 → 散乱(CSM+雲影+クラスタライト)→ 時間再投影 →
	* 積分 → 合成。積分済みボリュームは永続(view 状態)で水パスも読む。
	*/
	class VolumetricFogNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"VolumetricFog")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit VolumetricFogNode(const RenderPipelineBuildContext& context);
		~VolumetricFogNode() override;

		/** 永続の積分済みボリューム(view 状態)の確保。frame.fogIntegratedSrv を確定する(水パスが Collect 前に読む)。 */
		void PrepareView(RenderPipelineContext& ctx) override;
		void BuildGraph(RenderPipelineContext& ctx) override;

	private:
		rhi::Device& _device;
		std::unique_ptr<VolumetricFogPass> _volumetricFogPass; // froxel(注入/散乱+再投影/積分/合成。VolumetricFog.md)
	};
}
