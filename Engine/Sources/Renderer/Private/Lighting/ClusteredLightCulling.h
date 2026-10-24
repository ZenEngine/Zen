#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class RenderScene;
	class PsoCache;
	class ShaderLibrary;

	/**
	* クラスタのライトグリッド(ライティングパスが consume する結果)。<see cref="valid"/>=false のとき
	* 呼び出し側はブルートフォース経路へフォールバックする(scene 無し / ポイントライト 0 / 無効化)。
	* バッファはライティングパスが SRV で読む(<see cref="lightCountBuffer"/> / <see cref="lightIndicesBuffer"/>)。
	*/
	struct ClusteredLightGrid final
	{
		RGBufferHandle lightCountBuffer{};   // per-cluster ライト件数(uint/cluster)
		RGBufferHandle lightIndicesBuffer{}; // per-cluster ライトインデックス(uint、cluster*maxLightsPerCluster ストライド)
		// ローカル反射プローブのクラスタ割り当て(probesValid のときのみ有効。順序 = プローブ配列順
		// = サイズ降順を保存 = ライティングのペインターズ合成がそのまま成立)。
		RGBufferHandle probeCountBuffer{};
		RGBufferHandle probeIndicesBuffer{};
		uint32_t maxProbesPerCluster{ 0 };
		bool probesValid{ false };
		uint32_t gridX{ 0 };
		uint32_t gridY{ 0 };
		uint32_t gridZ{ 0 };
		uint32_t tileSizePx{ 0 };
		uint32_t maxLightsPerCluster{ 0 };
		uint32_t screenWidth{ 0 };
		uint32_t screenHeight{ 0 };
		float zNear{ 0.0f };
		float zFar{ 0.0f };
		bool valid{ false };
	};

	/**
	* Clustered Deferred のライトカリング(コンピュート 2 パス。SSAOPass と同型)。
	*   CsBuildClusters: 画面タイル×指数 Z スライスの froxel を view 空間 AABB として構築する。
	*   CsCullLights   : 各 froxel に重なるポイントライトを集め、per-cluster のライトリストへ書く。
	* 結果(<see cref="ClusteredLightGrid"/>)をライティングパス(DeferredLighting.slang, useClusters=1)が消費する。
	* froxel は幾何非依存なので深度プリパスに依存しない(アクティブクラスタ限定=フェーズ2)。
	* PSO はコンストラクタで一度だけ作り、<see cref="AddPasses"/> が graph へパスを積む。
	*/
	class ClusteredLightCulling final
	{
	public:
		ClusteredLightCulling(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~ClusteredLightCulling();

		ClusteredLightCulling(const ClusteredLightCulling&) = delete;
		ClusteredLightCulling& operator=(const ClusteredLightCulling&) = delete;

		/**
		* クラスタ構築+ライトカリングのパス群を graph へ積み、ライトグリッドを返す。
		* `view` は寸法・view/projection 行列・near が設定済みであること。ポイントライトが 0 なら valid=false。
		*/
		[[nodiscard]] ClusteredLightGrid AddPasses(RenderGraph& graph, const RenderView& view, const RenderScene& scene);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _buildPipeline{};
		rhi::PipelineHandle _cullPipeline{};
	};
}
