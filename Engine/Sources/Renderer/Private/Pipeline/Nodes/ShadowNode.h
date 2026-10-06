#pragma once

#include <ZnRenderer/Pipeline/IRenderPipelineNode.h>
#include <ZnRenderer/Pipeline/RenderPhase.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class CascadedShadowRenderer;
	class FarTerrainShadowRenderer;
	class LocalShadowRenderer;
	class MeshletShadowPass;

	/**
	* シャドウ(BeforeShadows。G-Buffer の**後**: 真 SDSM が今フレームのシーン深度でフィットするため):
	* CSM + ローカルライトシャドウ。成果 = Internal().sunShadow / localShadow。CSM/ローカルのレンダラは
	* ライティング/フォグ/水/プローブキャプチャがシャドウ定数の充填に参照する(Csm()/Local())。
	*/
	class ShadowNode final : public IRenderPipelineNode
	{
	public:
		ZEN_RENDER_PIPELINE_NODE(u8"Shadow")
		static void Describe(RenderPipelineNodeDeclarationBuilder& builder);
		explicit ShadowNode(const RenderPipelineBuildContext& context);
		~ShadowNode() override;

		void BuildGraph(RenderFrame& ctx) override;
		[[nodiscard]] CascadedShadowRenderer& Csm() noexcept { return *_shadowRenderer; }
		[[nodiscard]] LocalShadowRenderer& Local() noexcept { return *_localShadowRenderer; }
		[[nodiscard]] MeshletShadowPass& MeshletShadow() noexcept { return *_meshletShadowPass; }

	private:
		rhi::Device& _device;
		std::unique_ptr<FarTerrainShadowRenderer> _farShadowRenderer; // 遠景影(地形カスケード。r.Shadow.Far)
		std::unique_ptr<CascadedShadowRenderer> _shadowRenderer; // CSM+SDSM(r.Shadow / r.Shadow.Distance。太陽=先頭 DirectionalLight)
		std::unique_ptr<LocalShadowRenderer> _localShadowRenderer; // スポット/ポイントのシャドウ
		std::unique_ptr<MeshletShadowPass> _meshletShadowPass;     // メッシュレットシャドウラスタ(r.Shadow.Meshlet)
	};
}
