#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;
	class TerrainFeature;

	/** 遠景影の設定(CVar r.Shadow.Far / r.Shadow.FarDistance / r.Shadow.Far.*。他はコード既定)。 */
	struct FarShadowSettings final
	{
		float distance{ 1500.0f };           // 受光箱の半径(m)。一辺 = 2 × これ。末尾 10% でフェード
		uint32_t resolution{ 2048 };
		float normalBiasScale{ 1.0f };       // 法線オフセット = テクセルサイズ × これ(地形は滑らかなので近景 1.5 より小さめ)
		float receiverHeightMargin{ 300.0f }; // 地形より高い受光面のための余白(地形 max の上)
		float casterReach{ 8000.0f };        // キャスタ収集の水平延長の上限(太陽側)
		float slopeScaledDepthBias{ 2.5f };
		int32_t depthBias{ 32 };
	};

	/** AddPass の結果(ライティングへ)。valid=false は遠景影なし(地形なし / 無効 / 太陽が地平線下)。 */
	struct FarShadowOutput final
	{
		RGTextureHandle map{};
		Matrix44f viewProj{ Matrix44f::Identity }; // world→シャドウ clip(ortho・標準 Z)
		float texelWorldSize{ 0.0f };
		float distance{ 0.0f };                    // 受光箱の半径(末端フェードの基準)
		float normalBiasWorld{ 0.0f };             // texelWorldSize × normalBiasScale
		uint32_t resolution{ 0 };
		uint32_t nodeCount{ 0 };                   // 描いた地形ノード数(テスト・ログ)
		bool valid{ false };
	};

	/**
	* 遠景影(Docs/Design/DistantShadows.md): 地形の高さ場だけを太陽方向の正射影で描いた深度マップ 1 枚。
	* 近景 CSM(CascadedShadowRenderer)の外側 = r.Shadow.Distance 以遠の受光面がこれを引く。
	*
	* - キャスタ = 地形ノードの常駐 R16 高さテクスチャを VS が直接読む粗い格子(Passes/FarTerrainShadow.slang)。
	*   meshlet インスタンス・TerrainFeature の cut / 頂点 VB は使わない(所有も印も要らない)。
	* - 範囲 = カメラ中心の固定正方形(ShadowCascadeFit::FitFarShadow。キャスタの収集は太陽側へ延長)。
	* - 描くノードの LOD: テクセルサイズに見合う粗さ(サンプル間隔 ≥ テクセル / 2)。
	*/
	class ZNRENDERER_API FarTerrainShadowRenderer final
	{
	public:
		FarTerrainShadowRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~FarTerrainShadowRenderer();
		FarTerrainShadowRenderer(const FarTerrainShadowRenderer&) = delete;
		FarTerrainShadowRenderer& operator=(const FarTerrainShadowRenderer&) = delete;

		[[nodiscard]] FarShadowSettings& Settings() noexcept { return _settings; }

		/**
		* 遠景カスケードの深度パスを graph へ積む。lightDirection = 光の進行方向(正規化不要)。
		* 地形が無い / 箱と交わるノードが無い / 太陽が地平線下なら何も積まず valid=false。
		*/
		[[nodiscard]] FarShadowOutput AddPass(RenderGraph& graph, const TerrainFeature& terrain,
			const Vector3f& cameraPosition, const Vector3f& lightDirection);

	private:
		rhi::Device& _device;
		FarShadowSettings _settings{};
		rhi::PipelineHandle _pipeline{};
		int32_t _pipelineDepthBias{ 0 };
		float _pipelineSlopeBias{ 0.0f };
		PsoCache& _psoCache;
		ShaderLibrary& _shaders;
		void EnsurePipeline();
	};
}
