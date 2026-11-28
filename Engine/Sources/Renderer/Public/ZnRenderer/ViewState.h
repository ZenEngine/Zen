#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/PostProcess/PostProcessSnapshot.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>

namespace zen
{
	/**
	* view(安定 ViewportId)単位の GPU 常駐状態 = テンポラル履歴と適応状態の所有者。
	* パイプライン(パス構成)から分離することで:
	*  - パイプラインの再生成/構成替えで履歴(TAA 蓄積・露出適応など)を失わない
	*  - パスは stateless に近づく(AddPass が状態参照を受け取り Import/更新するだけ)
	*
	* 生成/所有は RenderSystem(GetOrCreateViewState。key = ViewportId raw)。viewport 生成時に
	* 明示生成し(初回フレームから状態が存在する)、閉鎖時に DestroyViewState で破棄する。
	* 前フレームの視点行列(previous matrix)は ViewportContext::ViewHistory が持つ(視点の時系列記述で
	* あって GPU リソースではないため)。カメラカット等の細粒度 invalidation フラグは、
	* 消費者(呼び出し側)が出来た時に足す — 投機 API は持たない。
	*/
	class ZNRENDERER_API ViewState final
	{
	public:
		explicit ViewState(rhi::Device& device);
		~ViewState();

		ViewState(const ViewState&) = delete;
		ViewState& operator=(const ViewState&) = delete;

		/**
		* 前フレームの視点行列(テンポラルリプロジェクション用。RenderViewport が描いた後に更新する)。
		* 有効なのは valid かつ epoch が今フレームの入力(ViewFramePacket::historyEpoch)と同じときだけ
		* (カメラカット・リサイズ・シーン差し替えで世代が進む = 前の行列は使わない)。無効なら現在値で代用する。
		*/
		struct ViewMatrixHistory final
		{
			Matrix44f prevViewProj{ Matrix44f::Identity };    // unjittered(TAA ジッタは含めない)
			Matrix44f prevInvViewProj{ Matrix44f::Identity }; // 同上
			float prevJitterX{ 0.0f };                        // 前フレームの TAA ジッタ(NDC 単位)
			float prevJitterY{ 0.0f };
			uint32_t epoch{ 0 };                              // この行列を保存したときの履歴の世代
			bool valid{ false };
		};
		ViewMatrixHistory viewMatrices{};

		//--- テンポラル履歴(HistoryTexture が物理 2 枚+パリティ+リサイズ時の無効化を管理)。 ---
		HistoryTexture taaHistory;             // TAA 蓄積(TaaPass / TemporalAntiAliasingPass の色)
		HistoryTexture taaAccumulationHistory; // TAA の蓄積カウンタ(R8。TemporalAntiAliasingPass。色と同じ key で import する)
		HistoryTexture cloudsHistory;          // 雲の再投影蓄積(VolumetricCloudsPass)
		HistoryTexture cloudsDistanceHistory;  // 雲の画素ごと代表距離(km, R16F。再投影/遮蔽判定用)
		HistoryTexture historyDebugHistory;    // 履歴基盤の検証用(HistoryDebugPass。r.HistoryDebug)
		HistoryTexture ssrColorHistory;        // 前フレーム最終 HDR(SSR resolve の色ソース)
		HistoryTexture ssrHistory;             // SSR テンポラル蓄積
		HistoryTexture ssrMomentsHistory;      // SSR denoiser(r.SSR.Denoiser 1)の {分散, 標本数}(RG16F。RenderPipeline.md §2-1-m)
		HistoryTexture ssrSurfaceHistory;      // 同・前フレームの {法線 xyz, 粗さ}(RGBA16F)
		HistoryTexture ssrDepthHistory;        // 同・前フレームの深度(R32F)
		HistoryTexture reflectionsHistory;     // RT 反射(r.Reflections.Mode 3)のテンポラル蓄積(モードごとに履歴を混ぜない)
		HistoryTexture visBufferHzbHistory;    // 前フレーム Hi-Z(VisBuffer 二相オクルージョン)
		HistoryTexture fogHistory;             // Volumetric Fog の froxel 散乱(3D。時間再投影の履歴)
		HistoryTexture dofFarHistory;          // DOF far 層の時間蓄積(DepthOfFieldPass)
		HistoryTexture dofNearHistory;         // DOF near 層の時間蓄積

		//--- 自動露出の適応状態(GPU 常駐 { exposure, ev100, magic } + CPU 側の適応タイマ)。 ---
		//    バッファの desc/生成は AutoExposurePass(知識はパス)、所有と寿命はここ。
		struct AutoExposureState final
		{
			rhi::BufferHandle exposure{};
			/** 前回の適応で使った時刻(秒。負 = まだ無い)。適応の経過時間 = この差(AutoExposurePass::AddPasses の timeSeconds)。 */
			double lastTimeSeconds{ -1.0 };
			uint32_t epoch{ 0 }; // 最後に適応を初期化した履歴世代(TemporalHistoryKey::epoch)
			/**
			* 次のフレームは適応をやり直す(初回 / カメラカット)。AutoExposurePass が 1 回だけ消費する。
			* バッファを作り直すのではなくフラグで伝える — 破棄して再確保すると、解放直後の 12B が
			* 次の確保で再利用されやすく、捨てたいはずの前シーンの状態を読み戻す確率が最大化するため。
			*/
			bool resetAdaptation{ true };
		};
		AutoExposureState autoExposure{};

		/**
		* 履歴世代が変わっていたら露出適応をやり直す(状態バッファを破棄 = 次の AutoExposurePass が初期化から
		* 始める)。カメラカット・シーン差し替えで前シーンの露出へ引きずられないための、色履歴と同じ世代判定。
		*/
		void ResetAutoExposureIfEpochChanged(uint32_t epoch);

		/**
		* マテリアルの Exposure ノードが状態バッファ(前フレームの確定値)を読んでよいか(Docs/Design/MaterialObjectContext.md O4)。
		* 適応のやり直し待ち(初回・カメラカット)や履歴世代が変わった最初のフレームは false = 呼び出し側は Manual の値を使う。
		* ResetAutoExposureIfEpochChanged はマテリアルより後の Exposure ノードで呼ばれるので、世代は自分で比べる。
		*/
		[[nodiscard]] bool AutoExposureStateUsableFor(const uint32_t epoch) const noexcept
		{
			return autoExposure.exposure.IsValid() && !autoExposure.resetAdaptation && autoExposure.epoch == epoch;
		}

		/**
		* 植生の風を**このビューの履歴画像を描いたとき**に使った時刻(動きベクトルの前時刻。Docs/Design/GameTime.md §4.2)。
		* シーンで 1 つ持つと、同じシーンを複数のビューで描いたとき 2 つ目以降の前時刻が今の時刻になり(動き 0)、
		* 描画を飛ばしたビューでは履歴画像と食い違う。世代(TemporalEpoch)が変わったら無効 = 前時刻 = 今の時刻。
		*/
		struct FoliageWindHistory final
		{
			float time{ 0.0f };
			uint32_t epoch{ 0 };
			bool valid{ false };
		};
		FoliageWindHistory foliageWind{};

		//--- VisBuffer occlusion 判定集計の readback リング(256B×4。viewport.occlusiondebug)。 ---
		struct OcclusionProbeState final
		{
			rhi::BufferHandle readback{};
			uint64_t frame{ 0 };
		};
		OcclusionProbeState occlusionProbe{};

		//--- GPU ピッキング(エディタの view だけ)。要求と readback リングの持ち主。バッファの作り方と読み方は PickingPass。 ---
		struct PickingState final
		{
			/** readback リング 1 スロット(提出フレームを記録し、MaxFramesInFlight 後に読む)。 */
			struct InFlightSlot final
			{
				uint64_t frameIndex{ 0 };
				bool armed{ false };
			};
			bool hasRequest{ false }; // 未処理の要求(最後の要求が勝つ)。次にこの view を描くときに PickingPass が消費する
			uint32_t requestX{ 0 };   // **出力解像度**のピクセル座標(マウス)。内部解像度へは描くときに写す
			uint32_t requestY{ 0 };
			rhi::BufferHandle readback{}; // 4B × MaxFramesInFlight(Readback ヒープ。最初の要求で PickingPass が作る)
			InFlightSlot inFlight[rhi::MaxFramesInFlight]{};
		};
		PickingState picking{};

		/**
		* インスタンスごとの可視性(主ビューの GPU カリングの結果を数フレーム遅れで読み戻したもの)。作り方と読み方は
		* MeshletInstanceVisibilityPass。使い手はテクスチャストリーミングの見積もり(TextureStreamer::AccumulateView へ
		* occludedByInstanceIndex を渡す)。
		*/
		struct InstanceVisibilityState final
		{
			/** readback リング 1 スロット(提出フレームと、そのときのビット列の語数を記録し、MaxFramesInFlight 後に読む)。 */
			struct InFlightSlot final
			{
				uint64_t frameIndex{ 0 };
				uint32_t wordCount{ 0 };
				bool armed{ false };
			};
			rhi::BufferHandle readback{}; // uint × capacityWords × MaxFramesInFlight(Readback ヒープ)
			uint32_t capacityWords{ 0 };
			InFlightSlot inFlight[rhi::MaxFramesInFlight]{};
			/**
			* bit = MeshHandle の index(MeshHandle::toIndex)。立っている = メッシュレットの経路に載っていて、視錐台・LOD・遮蔽の
			* カリングの後に 1 クラスタも描かれなかった。空 = 情報なし(全部見えている扱い)。
			*/
			std::vector<uint64_t> occludedByInstanceIndex{};
			uint64_t resolvedFrame{ 0 }; // 最後に展開したフレーム
		};
		InstanceVisibilityState instanceVisibility{};

		/**
		* 水面 forward(海 / 川)の不透明シーンコピー(屈折の背景 + 水厚)。永続 = SRV が安定して packet 定数に載る。
		* 確保 / リサイズと書き込みは WaterRenderer(知識はそちら)、所有と寿命はここ(view ごと = 解像度が view で違う)。
		*/
		struct OceanSceneCopyState final
		{
			rhi::TextureHandle color{};   // R16G16B16A16_Float
			rhi::TextureHandle depth{};   // R32_Float
			uint32_t colorSrv{ 0xFFFFFFFFu };
			uint32_t depthSrv{ 0xFFFFFFFFu };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			bool written{ false };        // 1 回でも書いた(import 時の前状態を決める)
		};
		OceanSceneCopyState oceanSceneCopy{};

		//--- ポストプロセス(Docs/Design/PostProcessRegistry.md §5)。 ---
		// view の基底(Override 付きの Params)はここに置かない: 真実は view の持ち主の値で、毎フレームの入力
		// (PostProcessFramePacket)として届く。描画側が持つのは解決結果だけ。
		/** 解決結果(既定値 → 基底 → Volume → カメラ → runtime 層)。ViewportRenderer が毎フレーム組み、RenderView がこれを指す。描画中は不変。 */
		PostProcessSnapshot postProcess{};

	private:
		rhi::Device& _device;
	};
}
