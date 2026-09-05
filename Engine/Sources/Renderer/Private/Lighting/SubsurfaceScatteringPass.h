#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 肌の拡散プロファイル(Burley 正規化拡散。Shaders/Private/ZnShaders/Shading/Subsurface.slang)。
	* SSS パス(ぼかし)とライティング PS(透過項)が同じ値を使う。単位はワールド(m)。
	*/
	struct SubsurfaceProfile final
	{
		Vector3f diffusionDistanceWs{ 0.012f, 0.0042f, 0.0024f }; // 色別拡散距離 d。x が最大(半径サンプリングの基準)
		float transmissionScale{ 1.0f };   // 背面光の透過強度(0 = 透過なし)
		float thicknessScaleWs{ 0.02f };   // G-Buffer 厚み 1.0 のワールド距離(追加厚み)
		Vector3f specularLobe{ 0.75f, 1.3f, 0.85f }; // 二層鏡面: 粗さ倍率 0 / 粗さ倍率 1 / ローブ 1 の重み(0 = 単層)
		float shadowThicknessScale{ 1.0f }; // シャドウマップ深度差 → 透過厚みの倍率(0 = 幾何厚みを使わない)
	};

	/**
	* スクリーンスペース・サブサーフェス散乱(肌)。設計は Passes/SubsurfaceScattering.slang 冒頭を参照。
	*
	* 契約: ライティング PS が肌画素の拡散放射照度(アルベド乗算前)を sssDiffuse(RGBA16F UAV)へ分離して
	* 書いている(非肌 = 0)。本パスはそれを Burley 円盤カーネルでぼかし、アルベドを掛けてシーンカラーへ
	* 加算した**新しい**シーンカラー(UAV 付き RGBA16F)を返す。非肌画素はコピー。
	* CVar(r.SSS.*)は本 .cpp 側。有効/無効(r.SSS)と正射影スキップは RenderPipeline 側のゲート。
	*/
	class SubsurfaceScatteringPass final
	{
	public:
		SubsurfaceScatteringPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SubsurfaceScatteringPass();

		SubsurfaceScatteringPass(const SubsurfaceScatteringPass&) = delete;
		SubsurfaceScatteringPass& operator=(const SubsurfaceScatteringPass&) = delete;

		/** 現在の CVar 値から組んだプロファイル(毎フレーム呼んでよい。ライティング定数の充填に使う)。 */
		[[nodiscard]] static SubsurfaceProfile CurrentProfile();

		/** 拡散分離用のトランジェント(RGBA16F・UAV|SRV)をフル解像度で作る(ライティング PS の書き先)。 */
		[[nodiscard]] static RGTextureHandle CreateDiffuseTexture(RenderGraph& graph, uint32_t width, uint32_t height);

		/**
		* ぼかし+合成を 1 ディスパッチで積み、合成後のシーンカラーを返す。
		* sceneColor = ライティング出力(肌は鏡面のみ)、sssDiffuse = CreateDiffuseTexture の実体。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, const RenderView& view,
			RGTextureHandle sceneColor, RGTextureHandle sssDiffuse,
			RGTextureHandle gbufferBaseColor, RGTextureHandle gbufferRoughnessMetallic, RGTextureHandle sceneDepth,
			uint32_t temporalNoiseIndex);
		// temporalNoiseIndex: IGN の時間位相(SSAO と同じ規約 = TAA 有効時のみ frameIndex%64、無効時は 0。
		// TAA 無しで位相を回すと肌が毎フレームちらつく)。

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
	};
}
