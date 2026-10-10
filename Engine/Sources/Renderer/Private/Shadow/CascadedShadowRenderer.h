#pragma once
#include "ShadowDrawSupport.h" // ShadowPipelineSet
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include "../VisBuffer/MeshletCullPass.h"
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <memory>

namespace zen
{
	class HzbPass;
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	struct CascadeFitParams;
	struct MeshletShadowContext;

	/** CSM の設定(CVar からは r.Shadow / r.Shadow.Distance / r.Shadow.SDSM。他はコード既定)。 */
	struct ShadowSettings final
	{
		float distance{ 60.0f };        // シャドウが届く最大距離(m)。以遠はライティング側でフェード
		uint32_t resolution{ 2048 };    // カスケード 1 枚の解像度
		float splitLambda{ 0.8f };      // 分割スキームの log/uniform ブレンド(1=log 寄り)
		float slopeScaledDepthBias{ 2.5f };
		int32_t depthBias{ 32 };
		float normalBiasScale{ 1.5f };  // 法線オフセット = カスケードのワールドテクセルサイズ × これ
		float casterMargin{ 30.0f };    // ライト後方へ near を引く距離(視錐台外のキャスターを拾う。パンケーキング併用)
		bool sdsm{ true };              // SDSM: 深度リダクションで分割レンジを可視深度へタイトフィット
	};

	/** 1 カスケードの出力(ライティングパスへ渡す)。 */
	struct ShadowCascade final
	{
		Matrix44f viewProj{ Matrix44f::Identity }; // world→シャドウ clip(標準 Z: 近=0)
		float texelWorldSize{ 0.0f };              // ワールド空間のテクセルサイズ(法線オフセットバイアス用)
	};

	/** AddPasses の結果。count==0 はシャドウ無し(ライト無し/無効)。 */
	struct ShadowOutput final
	{
		static constexpr uint32_t kCascadeCount{ 4 };
		RGTextureHandle maps[kCascadeCount]{};
		ShadowCascade cascades[kCascadeCount]{};
		float splits[kCascadeCount]{};  // 各カスケードの far 分割距離(ビュー深度)。シェーダの選択に使う
		float rangeNear{ 0.0f };        // カスケード 0 の near 分割(SDSM の可視レンジ下端。ディザ帯域の基準)
		float nearPlane{ 0.0f };        // カメラ near(reverse-Z 深度のビュー深度線形化用。透視)
		// 正射影ビュー: ビュー距離 = orthoFar - depth × orthoRange(orthoRange > 0 で有効。0 = 透視)。
		float orthoFar{ 0.0f };
		float orthoRange{ 0.0f };
		uint32_t count{ 0 };
		// 真 SDSM(GPU フィット)。有効時 cascades/splits の CPU 値は**未充填**(行列/texel/分割の真実は
		// フィットバッファ。ライティングは shadowFitSrv 経由で読むこと)。
		bool gpuFit{ false };
		RGBufferHandle fitBuffer{}; // 256B × kCascadeCount + ヒステリシス状態(ShadowCascadeFit.slang)
	};

	/**
	* CSM(カスケードシャドウマップ)。太陽(先頭 DirectionalLight)専用。
	*
	* - **安定化フィット**: カスケードはビュー錐台スライスのバウンディングスフィアに合わせ、ライト空間で
	*   テクセルグリッドへスナップする(カメラ回転・移動でシャドウ縁がちらつかない)。
	* - 分割は practical split scheme(log/uniform を splitLambda でブレンド)。
	* - シャドウマップは**標準 Z**(ortho は深度線形で reverse-Z の利得が無く、バイアスを正の慣習に保つ)。
	* - パンケーキング: PSO の depthClipEnable=false で near 手前のキャスターを潰して拾う。
	* - 描画は G-Buffer 用に収集済みの DrawPacket を複製し、PSO(depth-only)と b1(カスケード viewProj)
	*   だけ差し替えて再実行する(ShadowDepth.slang の push 定数レイアウトが MeshGBuffer と一致している前提)。
	*/
	class ZNRENDERER_API CascadedShadowRenderer final
	{
	public:
		CascadedShadowRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~CascadedShadowRenderer();

		CascadedShadowRenderer(const CascadedShadowRenderer&) = delete;
		CascadedShadowRenderer& operator=(const CascadedShadowRenderer&) = delete;

		[[nodiscard]] ShadowSettings& Settings() noexcept { return _settings; }

		/**
		* カスケードを計算し、深度パス群(カスケード毎 1 パス)を graph へ積む。
		* lightDirection = 光の進行方向(正規化不要)。packets = メインビューで収集済みの DrawPacket
		* (graph 所有メモリ)。パケットが空でもカスケード行列は返す(全面 lit になるだけ)。
		* meshlet != nullptr でメッシュレット GPU 駆動の追記描画(カスケード毎に ortho LOD カリング →
		* 同一パス内 DispatchMeshIndirect。レガシー提出は MeshletShadowSkip 側が抜いている前提)。
		*/
		/**
		* gpuFitSceneDepth 有効かつ sdsm=true なら**真 SDSM(GPU フィット・遅延ゼロ)**: 今フレームの
		* シーン深度をその場で min/max リダクション → フィット CS がカスケード行列一式を GPU バッファへ
		* 書き、カリング/ラスタ/ライティングはバッファから読む(CPU readback なし = レンジ急変に同フレーム
		* 追従)。呼び出し側はシーン深度確定後(G-Buffer 後)に呼ぶこと。無効ハンドルなら従来の
		* CPU フィット(readback 3 フレーム遅延+ガードカスケード)。
		*/
		[[nodiscard]] ShadowOutput AddPasses(RenderGraph& graph, const RenderView& mainView,
			const Vector3f& lightDirection, Span<const DrawPacket> packets,
			const MeshletShadowContext* meshlet = nullptr,
			RGTextureHandle gpuFitSceneDepth = {});

		/**
		* SDSM の深度リダクション(min/max CS → readback リングへコピー)を積む。G-Buffer の後に呼ぶ。
		* 結果は MaxFramesInFlight 遅延で以後の AddPasses が分割レンジに使う(sdsm=false なら no-op)。
		*/
		void AddDepthReducePasses(RenderGraph& graph, RGTextureHandle sceneDepth, const RenderView& view);

		/** 受光面再投影 HZB 一式(occlusionReproject 時にカスケードループ前へ 1 回だけ積む)。 */
		struct ReceiverHzbSet final
		{
			RGTextureHandle hzb[ShadowOutput::kCascadeCount]{};
			uint32_t hzbDim{ 0 };     // HZB mip0 の一辺(= HalfDimension(散布格子))
			uint16_t hzbLevels{ 0 };
			bool valid{ false };
		};

		/**
		* シーン深度→カスケード空間の受光面 HZB(Max)を積む(クリア→散布→float 変換→カスケード毎 SPD)。
		* SPD は _cascadeHzbPasses を再利用する(再投影モードでは二相 HZB を作らない = 空いている)。
		* 公開はテスト用(通常は AddPasses が内部で呼ぶ)。
		*/
		[[nodiscard]] ReceiverHzbSet AddReceiverHzbPasses(RenderGraph& graph,
			const MeshletShadowContext& meshlet, uint32_t cascadeCount, const Matrix44f* cascadeViewProj,
			RGBufferHandle cascadeFit = {});
		// cascadeFit が有効(GPU フィット SDSM)なら cascadeViewProj は使わず(null 可)、カスケード行列をフィットバッファから読む。

	private:
		/** SDSM リソース(初回使用時に遅延生成。パイプライン = 1 viewport 専属なので単一)。 */
		struct SdsmViewState final
		{
			rhi::BufferHandle minMax{};   // GPU 側の結果(uint×2 = minBits/maxBits)
			rhi::BufferHandle readback{}; // リング(8B × MaxFramesInFlight)。frameIndex % N のスロットへ書く
			// レンジのヒステリシス(拡大=即時、縮小=10%/frame)。カーテン通過等でレンジが急変しても
			// カスケードが 1 フレームで跳ばない(揺り戻しの「崩れ」防止)。
			float smoothedMin{ 0.0f };
			float smoothedMax{ 0.0f };
			bool rangeValid{ false };
			// readback リングの各スロットを書いたフレーム番号(+1。0 = 未書き込み)。GPU フィットへ切り替えた
			// フレームはリダクションを積まないので、スロットが「今フレーム-N の結果」である保証を stamp で取る。
			uint64_t slotFrameStamp[rhi::MaxFramesInFlight]{};
		};

		[[nodiscard]] SdsmViewState& GetOrCreateSdsmState();

		/**
		* 真 SDSM: シーン深度の min/max リダクション(readback なし)→ フィット CS を積み、import 済みの
		* フィットバッファを返す。バッファは永続(ヒステリシス状態が +1024 に居座る)。
		*/
		[[nodiscard]] RGBufferHandle AddGpuFitPasses(RenderGraph& graph, RGTextureHandle sceneDepth,
			const RenderView& mainView, const CascadeFitParams& fitParams);

		/** readback リングから可視深度レンジ(view 距離)を読む。未確定/無効なら false。 */
		[[nodiscard]] bool TryReadVisibleRange(uint64_t frameIndex, const CascadeFitParams& fitParams,
			float& outMinDistance, float& outMaxDistance) const;

		rhi::Device& _device;
		ShadowPipelineSet _pipelines{};          // depth-only(CSM カスケード)。面の扱い 3 種(ShadowDrawSupport.h)
		ShadowSettings _settings{};

		// ---- SDSM(深度 min/max リダクション + readback リング)。 ----
		rhi::PipelineHandle _reduceInitPipeline{};
		rhi::PipelineHandle _reducePipeline{};
		SdsmViewState _sdsmState{}; // 単一(パイプライン = 1 viewport 専属)。バッファは初回使用時に遅延生成

		// ---- 真 SDSM(GPU フィット): フィット CS + 永続フィットバッファ(256B×4 + ヒステリシス状態)。
		//      レガシー packet の b1 root CBV はこのバッファの cascade ブロックを直指しする。 ----
		rhi::PipelineHandle _fitPipeline{};
		rhi::BufferHandle _fitBuffer{};                                 // 初回使用時に遅延生成
		rhi::PipelineAccess _fitBufferAccess{ rhi::PipelineAccess::Undefined }; // import 用の前フレーム最終状態

		// ---- メッシュレットシャドウの二相オクルージョン(カスケード別の履歴 HZB + 前フレーム viewProj)。
		//      SDSM/テクセルスナップでカスケード行列は毎フレーム動くため、前フレームの行列を対で保存して
		//      リプロジェクションする。 ----
		struct PrevCascadeState final
		{
			Matrix44f prevViewProj{ Matrix44f::Identity };
			bool valid{ false };
		};

		/** カスケード 1 枚ぶんのメッシュレット GPU 駆動状態(カリング結果+二相オクルージョンの履歴)。 */
		struct CascadeMeshletState final
		{
			MeshletCullOutputs cull{};
			HistoryTextureHandles hzb{};
			uint16_t hzbLevels{ 0 };
			uint32_t hzbDim{ 0 };
			PrevCascadeState* prevState{ nullptr };
			bool occlusionActive{ false };
		};

		/** カスケードのカリングパラメータ構築(fit/受光面再投影の分岐込み。履歴二相は呼び出し側が追加)。 */
		[[nodiscard]] MeshletCullViewParams BuildCascadeCullView(const MeshletShadowContext& meshlet,
			uint32_t cascade, const ShadowCascade& cascadeData, RGBufferHandle fitBuffer,
			const ReceiverHzbSet* receivers) const;

		/**
		* カスケードのライト空間カリング(ortho LOD = シャドウテクセル基準・コーン無効)を積む。
		* meshlet->occlusionEnabled なら前フレームの自カスケード HZB(Max・標準 Z)で二相の相1を張る
		* (SDSM/スナップで行列は毎フレーム動く = 前フレーム行列を対で保存して再投影)。
		* receivers(受光面再投影 HZB)有効時はそれで単相カリング(履歴/二相なし)。
		*/
		[[nodiscard]] CascadeMeshletState AddCascadeMeshletCull(RenderGraph& graph, const RenderView& mainView,
			const MeshletShadowContext* meshlet, uint32_t cascade, const ShadowCascade& cascadeData,
			RGBufferHandle fitBuffer, const ReceiverHzbSet* receivers = nullptr);

		/**
		* 二相オクルージョンの後段: 今フレームのシャドウ深度から HZB(Max)を履歴 cur へ生成し
		* (import した cur は**必ず**書く契約)、相1で退避したクラスタを再判定 → 復活分を追記描画する
		* (render-once)。最後に前フレーム行列を保存する。
		*/
		void AddCascadeMeshletPhase2(RenderGraph& graph, const MeshletShadowContext* meshlet,
			uint32_t cascade, const ShadowCascade& cascadeData, RGTextureHandle shadowDepth,
			CascadeMeshletState& state);
		// カスケード別(パイプライン = 1 viewport 専属なので index = cascade)。履歴は初回使用時に遅延生成。
		std::unique_ptr<HistoryTexture> _shadowHzbHistories[ShadowOutput::kCascadeCount]{};
		PrevCascadeState _prevCascadeStates[ShadowOutput::kCascadeCount]{};
		// カスケード毎の HZB 生成(Max 縮小)。SpdPass が atomic バッファを所有し同一グラフ内で
		// 二重 import できないため、同時使用ぶんの別実体を持つ(RenderPipeline の _phase1HzbPass と同理由)。
		// 受光面再投影(occlusionReproject)の SPD もこれを再利用(モード排他 = 同一グラフで重ならない)。
		std::unique_ptr<HzbPass> _cascadeHzbPasses[ShadowOutput::kCascadeCount]{};

		// ---- 受光面再投影 HZB(r.Shadow.Meshlet.Occlusion 2)のコンピュート(clear/scatter/convert)。 ----
		rhi::PipelineHandle _receiverClearPipeline{};
		rhi::PipelineHandle _receiverScatterPipeline{};
		rhi::PipelineHandle _receiverConvertPipeline{};
	};
}
