#pragma once
#include <ZnRenderer/RendererApi.h>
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
	struct SubsurfaceProfileGpu;

	/**
	* 肌の拡散プロファイル(Burley 正規化拡散。Shaders/Private/ZnShaders/Shading/Subsurface.slang)。
	* SSS パス(ぼかし)とライティング PS(透過項)が同じ値を使う。単位はワールド(m)。
	*/
	struct SubsurfaceProfile final
	{
		Vector3f diffusionDistanceWs{ 0.003f, 0.00105f, 0.0006f }; // 色別拡散距離 d。x が最大(半径サンプリングの基準)
		float transmissionScale{ 1.0f };   // 背面光の透過強度(0 = 透過なし)
		float thicknessScaleWs{ 0.02f };   // G-Buffer 厚み 1.0 のワールド距離(追加厚み)
		Vector3f specularLobe{ 0.75f, 1.3f, 0.85f }; // 二層鏡面: 粗さ倍率 0 / 粗さ倍率 1 / ローブ 1 の重み(0 = 単層)
		float shadowThicknessScale{ 1.0f }; // シャドウマップ深度差 → 透過厚みの倍率(0 = 幾何厚みを使わない)
	};

	/**
	* ぼかしの方式と量(品質段 r.SSS.Quality と個別の CVar から決まる。Docs/Design/SubsurfaceScattering.md §8.8)。
	*/
	struct SubsurfaceBlurSettings final
	{
		bool separable{ false };        // true = 分離型(横 → 縦)/ false = 円盤(Burley)
		uint32_t maxSamples{ 24 };      // 円盤: サンプル数の上限(中心込み)
		float samplesPerPixel{ 0.0f };  // 円盤: 適応サンプル(半径 1 画素あたりのサンプル数。0 = 常に上限)
		uint32_t kernelBase{ 0 };       // 分離型: 枠の中での核の先頭
		uint32_t kernelTaps{ 0 };       // 分離型: 片側のタップ数
		float followSurface{ 1.0f };    // 分離型: 深度差のあるサンプルを中心値へ寄せる強さ
		uint32_t thicknessTaps{ 1 };    // 透過の厚み(シャドウ深度差)のタップ数(§8.7。ライティングが使う)
		bool halfResolution{ false };   // ぼかしを半解像度で行い、全解像度でアルベドを掛けながらアップサンプルする(段 0)
	};

	/**
	* スクリーンスペース・サブサーフェス散乱(肌)。設計は Passes/SubsurfaceScattering.slang 冒頭を参照。
	*
	* 契約: ライティング PS が肌画素の拡散放射照度(アルベド乗算前)を sssDiffuse(RGBA16F UAV)へ分離して
	* 書いている(非肌 = 0)。本パスはそれをぼかし、アルベドを掛けてシーンカラーへ**加算**する(全画面 PS・加算ブレンド。
	* 非肌は discard = シーンカラーのコピーも新しい実体も作らない)。
	* ぼかしの品質と方式の CVar(r.SSS.*)は本 .cpp 側(見た目の値はプロファイル資産が持つ)。有効/無効(r.SSS)と正射影スキップは RenderPipeline 側のゲート。
	*/
	class ZNRENDERER_API SubsurfaceScatteringPass final
	{
	public:
		SubsurfaceScatteringPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~SubsurfaceScatteringPass();

		SubsurfaceScatteringPass(const SubsurfaceScatteringPass&) = delete;
		SubsurfaceScatteringPass& operator=(const SubsurfaceScatteringPass&) = delete;

		/** 既定のプロファイル(プロファイル資産を割り当てていない材質の値。ライティング定数の充填に使う)。 */
		[[nodiscard]] static SubsurfaceProfile DefaultProfile();
		/** DefaultProfile を表の 1 要素の形にしたもの(表の枠 0 へ置く値)。 */
		[[nodiscard]] static SubsurfaceProfileGpu DefaultProfileGpu();
		/** 半径の裾切り(r.SSS.MaxRadiusU。円盤のサンプルと分離型の核が同じ値を使う)。 */
		[[nodiscard]] static float CurrentMaxRadiusU();
		/** 環境光の透過の強さ(r.SSS.AmbientTransmission。ライティング定数へ入れる)。 */
		[[nodiscard]] static float CurrentAmbientTransmission();

		/**
		* 現在の CVar 値から方式と量を決める(純関数 ResolveBlurSettings に CVar を渡すだけ)。
		* temporalAccumulation = そのビューのそのフレームで時間方向の蓄積が実際に走るか(円盤のノイズを収束させる段があるか)。
		*/
		[[nodiscard]] static SubsurfaceBlurSettings CurrentBlurSettings(bool temporalAccumulation);

		/**
		* 品質段から方式と量を決める(§8.8。テストから CVar 無しで確かめる純関数)。
		* quality: 0 / 1 = 分離型(片側 5 / 8)、2 / 3 = 円盤(上限 24 / 48)。範囲外は丸める。
		* method: -1 = 段に従う(ただし時間方向の蓄積が走らないなら段 2・3 でも分離型へ落とす)/ 0 = 円盤 / 1 = 分離型。
		* samplesOverride: 0 = 段の値 / >0 = 円盤のサンプル数の上限を上書き。
		*/
		[[nodiscard]] static SubsurfaceBlurSettings ResolveBlurSettings(int32_t quality, int32_t method, int32_t samplesOverride,
			float samplesPerPixel, float followSurface, bool temporalAccumulation) noexcept;

		/** 拡散分離用のトランジェント(RGBA16F・UAV|SRV)をフル解像度で作る(ライティング PS の書き先)。 */
		[[nodiscard]] static RGTextureHandle CreateDiffuseTexture(RenderGraph& graph, uint32_t width, uint32_t height);

		/**
		* ぼかし+合成を積む。sceneColor(ライティング出力。肌は鏡面のみ)へ**加算で描き込む**(実体は変わらない)。
		* sssDiffuse = CreateDiffuseTexture の実体。
		* temporalNoiseIndex: IGN の時間位相(TemporalNoiseIndex(view)。蓄積が走らないフレームは 0)。
		* profileBufferSrv / kernelBufferSrv: プロファイルの表と分離型の核の SRV(SubsurfaceProfileBuffer。無効 = 表なし =
		* 既定のプロファイル。核が無ければ分離型は選べず円盤で描く)。
		*/
		void AddPass(RenderGraph& graph, const RenderView& view,
			RGTextureHandle sceneColor, RGTextureHandle sssDiffuse,
			RGTextureHandle gbufferBaseColor, RGTextureHandle gbufferRoughnessMetallic, RGTextureHandle sceneDepth,
			uint32_t temporalNoiseIndex, uint32_t profileBufferSrv, uint32_t kernelBufferSrv,
			const SubsurfaceBlurSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _tilesClearPipeline{}; // 肌のあるタイルの一覧(間接描画の引数を空にする → 一覧を作る)
		rhi::PipelineHandle _tilesPipeline{};
		rhi::PipelineHandle _diskPipeline{};
		rhi::PipelineHandle _diskHalfPipeline{};       // 半解像度(アルベドを掛けない中間へ)
		rhi::PipelineHandle _separableVHalfPipeline{};
		rhi::PipelineHandle _upsamplePipeline{};       // 半解像度の中間 → 全解像度のシーンカラーへ加算
		rhi::PipelineHandle _separableHPipeline{};
		rhi::PipelineHandle _separableVPipeline{};
	};
}
