#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** 円形遮蔽物 AO の呼び出しごとの設定(調整値は r.SSAO.Occluder.* の CVar をパスが読む)。 */
	struct CircularOccluderAoSettings final
	{
		int32_t qualityLevel{ 1 }; // 0: Low(8 標本)/ 1: Medium(12)/ 2: High(16)/ 3: Ultra(32)

		/** 乱数の時間位相(0..63)。テンポラル蓄積が走るフレームだけ RenderPipeline が回す(それ以外は 0 = 固定の模様)。 */
		uint32_t temporalNoiseIndex{ 0 };
	};

	/**
	* SSAO の 2 つ目の手法(r.SSAO.Method 1): 画面空間の近傍を円形の遮蔽物の集まりで近似し、半球のレイ 16 本を引いて遮蔽率を出す。
	* CORTAO Reference Implementation v1.0.3 の移植(シェーダ = ZnShaders/PostProcess/SsaoCircularOccluder.slang、同フォルダの CORTAO.tps)。
	*
	* <see cref="AddPasses"/> が CS のパス群を graph へ積む:
	*   1. プリパス: 線形深度 + 粗い法線を 32 bit に詰めた MIP 列(R32_Float に置いたビット列。最大 8 段)
	*   2. メイン: 遮蔽率(標本数は qualityLevel。遮蔽 LUT = SsaoOccluderRayTable を引く)
	*   3. フィルタ(r.SSAO.Occluder.Filter 1 / 2): 深度と法線を見る疎なぼかし。0 のときは積まずメインが最終の値を書く
	*
	* 入力と出力の契約は SSAOPass(GTAO)と同じ: 入力は G-Buffer 深度(D32, reverse-Z)と法線(RG16F oct・ワールド空間)、
	* 出力は R8_Uint の AO term(可視率 × 255。255 = 遮蔽なし)。雑音は後段のテンポラル蓄積(TAA など)が均す前提。
	*/
	class ZNRENDERER_API CircularOccluderAoPass final // エクスポートは単体テスト(RendererTests)用
	{
	public:
		CircularOccluderAoPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~CircularOccluderAoPass();

		CircularOccluderAoPass(const CircularOccluderAoPass&) = delete;
		CircularOccluderAoPass& operator=(const CircularOccluderAoPass&) = delete;

		/**
		* パス群を graph へ積み、最終 AO term(R8_Uint)のハンドルを返す。`view` は寸法と透視の view/projection 行列が設定済みであること
		* (正射影は呼び側が積まない)。
		*/
		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const RenderView& view,
			RGTextureHandle sceneDepth, RGTextureHandle gbufferNormal, const CircularOccluderAoSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _prepassPipeline{};
		rhi::PipelineHandle _mainPipelines[4]{};   // インデックス = qualityLevel
		rhi::PipelineHandle _filterPipelines[2]{}; // 0 = 5 タップ / 1 = 13 タップ

		// 遮蔽 LUT(CPU の定数)の GPU 側。初回の AddPasses でステージングから写す。
		rhi::BufferHandle _rayTable{};
		rhi::BufferHandle _rayTableStaging{};
		rhi::PipelineAccess _rayTableAccess{ rhi::PipelineAccess::Undefined };
		bool _rayTableUploaded{ false };
	};
}
