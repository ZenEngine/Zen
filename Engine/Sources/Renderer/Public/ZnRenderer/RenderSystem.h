#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MaterialCollectionBuffer.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderTerrainSystem.h>
#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/VideoMemoryRenderScaleLimit.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/SamplerCache.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnCore/Strings/String.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class RenderScene;
	class TaskSystem;

	/**
	* レンダラのグローバルサービス(device 寿命で1個)。**device と、シーン非依存の共有資源の所有者**:
	* - <see cref="rhi::Device"/>       : RHI デバイス(生成は合成ルート=EngineLoop、所有をここへ移譲)
	* - <see cref="GpuUploadManager"/>  : GpuOnly リソースへのバッチ転送(staging。Retire/Flush はループが駆動)
	* - <see cref="ShaderLibrary"/>     : コンパイル済みシェーダの供給元
	* - <see cref="MaterialSystem"/>    : 共有 GpuMaterial レコードバッファ(materialId で bindless 引き)
	* - <see cref="RenderPipeline"/>    : 1 view を描くパス構成(現状 Deferred 固定)とライティング PSO
	* 「device 寿命で1個」の不変条件を所有で構造化する(O3DE の RHISystem/RPISystem が device を所有するのと同型)。
	* シーンの中身(mesh/light の features)は <see cref="RenderScene"/> が持つ。
	* ループ(EngineLoop)は本クラスを1つ持つだけでよく、device は GetDevice() で引く。
	* **破棄順**: 本クラスは全 GPU リソース所有者(scene/ResourceManager 等)より後に破棄すること(device が死ぬ)。
	*/
	class ZNRENDERER_API RenderSystem final
	{
	public:
		explicit RenderSystem(std::unique_ptr<rhi::Device> device);
		~RenderSystem(); // out-of-line(unique_ptr<Device> の完全型は .cpp 側)

		RenderSystem(const RenderSystem&) = delete;
		RenderSystem& operator=(const RenderSystem&) = delete;

		[[nodiscard]] rhi::Device& GetDevice() const noexcept { return *_device; }

		[[nodiscard]] GpuUploadManager& GetUploads() noexcept { return _uploads; }
		[[nodiscard]] ShaderLibrary& GetShaderLibrary() noexcept { return _shaders; }
		[[nodiscard]] const ShaderLibrary& GetShaderLibrary() const noexcept { return _shaders; }
		[[nodiscard]] MaterialSystem& GetMaterialSystem() noexcept { return _materials; }
		[[nodiscard]] const MaterialSystem& GetMaterialSystem() const noexcept { return _materials; }
		/** Material Parameter Collection の値バッファ(全シーン共有・固定容量。MaterialParameterCollection.md)。 */
		[[nodiscard]] MaterialCollectionBuffer& GetMaterialCollectionBuffer() noexcept { return _materialCollections; }
		/** 動的サンプラの共有キャッシュ(マテリアルのテクスチャ参照へ詰めるサンプラ index の供給元)。 */
		[[nodiscard]] SamplerCache& GetSamplerCache() noexcept { return _samplers; }
		[[nodiscard]] MaterialShaderCache& GetMaterialShaderCache() noexcept { return _materialShaders; }
		[[nodiscard]] PsoCache& GetPsoCache() noexcept { return _psoCache; }
		/** レイトレのヒット面の焼き(全シーン共有。paramOffset 単位。RtSurfaceBake.md)。 */
		[[nodiscard]] RtSurfaceBakeCache& GetRtSurfaceBakeCache() noexcept { return _rtSurfaceBake; }
		[[nodiscard]] RenderTextureSystem& GetRenderTextureSystem() noexcept { return _renderTextures; }
		[[nodiscard]] RenderMeshSystem& GetRenderMeshSystem() noexcept { return _renderMeshes; }
		[[nodiscard]] RenderTerrainSystem& GetRenderTerrainSystem() noexcept { return _renderTerrains; }

		/**
		* 描画側のシーン共通の全件処理を fork-join で分けるときの TaskSystem(非所有。EngineLoop が注入。null = 逐次)。
		* 今はテクスチャストリーミングの見積もり(TextureStreamer::AccumulateView)へ渡す。シーンごとの feature
		* (MeshFeature の DrawPacket 収集など)は従来どおり World の描画添付ごとに注入する。
		*/
		void SetTaskSystem(TaskSystem* taskSystem) noexcept { _renderTextures.GetStreamer().SetTaskSystem(taskSystem); }

		/**
		* viewport 毎の RenderPipeline(O3DE の per-view パイプライン同型)。PSO 実体は PsoCache で
		* 共有されるため、複製されるのは薄いパスオブジェクトと per-view 永続リソース
		* (TAA/Hi-Z 履歴・readback リング)だけ。後者がパイプライン所有になることで、
		* ビューポート閉鎖 = DestroyViewportPipeline で確実に解放される(旧: ViewId map が残存)。
		* key は ViewportId の raw 値(Renderer を Engine 層に依存させないため素の uint64)。
		* desc は**初回生成時のみ**使う(生成済みならそのまま返す。構成を変えるには一度 Destroy する)。
		* 生成済みでも外部アップスケーラの登録世代が進んでいれば(プラグインの登録/解除・有効化 CVar の変化。
		* TemporalUpscaler.h)、GPU を待ってからその実体だけを作り直す。
		*/
		[[nodiscard]] RenderPipeline& GetOrCreateViewportPipeline(
			uint64_t viewportId, const RenderPipelineDesc& desc = {});

		/** 生成済みならそのパイプライン、未生成なら nullptr(pick 転送など描画外の参照用)。 */
		[[nodiscard]] RenderPipeline* FindViewportPipeline(uint64_t viewportId) noexcept;

		/**
		* 外部アップスケーラの登録世代が進んでから実体を作り直していないパイプラインを、今の登録で作り直す(返値 = 作り直した数)。
		* プラグインの解除の後(unload 前)に呼ぶ(古い DLL のコードを指す実体を残さない)。
		* 呼び側は GPU がそれらの資源を使い終えていることを保証すること(WaitIdle)。
		*/
		uint32_t RefreshTemporalUpscalers();

		/**
		* viewport 毎の ViewState(テンポラル履歴・露出適応の所有者。UE FSceneViewState 同形)。
		* パイプラインと**別キー管理**: パイプラインを作り直しても履歴は失わない。viewport 生成時に
		* 明示生成し(GetOrCreateViewportPipeline と対で呼ぶ)、閉鎖時は DestroyViewState で破棄する。
		*/
		[[nodiscard]] ViewState& GetOrCreateViewState(uint64_t viewportId);
		[[nodiscard]] ViewState* FindViewState(uint64_t viewportId) noexcept;

		/** ビューポート閉鎖時に呼ぶ(履歴 GPU 実体は rhi の遅延解放に乗る)。未生成なら no-op。 */
		void DestroyViewState(uint64_t viewportId);

		/**
		* ビューポート閉鎖時に呼ぶ(per-view 永続リソースを解放する)。未生成なら no-op。
		* 履歴テクスチャ等の GPU 実体を即時破棄するため、呼び出し側は該当 viewport の in-flight フレームが
		* 完了していること(WaitIdle か MaxFramesInFlight 経過)を保証すること。
		*/
		void DestroyViewportPipeline(uint64_t viewportId);

		/**
		* dev 用の既定(fallback)マテリアルを登録する(**一時的**: 将来レベル/ワールドのロードに置き換える)。
		* 中立グレー(GpuMaterial 既定 baseColor=0.8)+ albedo テクスチャでレコードを合成し、
		* MaterialSystem へ登録 → fallback 宣言 → Upload まで行う。登録したレコードを返す
		* (呼び側=結線層が ResMaterial として ResourceManager へ所有登録する用)。
		* 本物のマテリアルは cook-on-resolve(エディタ→RegisterAssetPath)経路のみで、ここでは合成 fallback だけを扱う。
		* アセットのロード/所有(ResourceManager)は Engine 側の関心なので**ここではやらない**(Renderer は Engine を知らない)。
		*/
		GpuMaterial RegisterDevFallbackMaterial(uint32_t albedoSrvIndex);

		//--- 描画フレームの括り(Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-3 の 1) ---
		//
		// 「描画フレーム」は RenderSystem が所有する: RHI のフレーム進行(Device::BeginFrame/EndFrame =
		// transient リング・フレーム末フェンス)、アップロードページの回収、**描画フレーム番号**をここで進める。
		// フレーム駆動側(EngineLoop)は Device を直接進めない。
		//
		// 番号は 2 系統ある:
		//  - **sim フレーム番号**(EngineLoop の tick 数。TickInfo::frameNumber・自動化の --*-frame)
		//  - **描画フレーム番号**(<see cref="RenderFrameIndex"/>。view.FrameIndex・履歴パリティ・readback リングの
		//    スロット・binder の BeginFrame)。描画しなかった tick では進まない = sim と 1:1 とは限らない。
		// 描画へ渡る値は同期点で ViewFramePacket に写したコピーで、描画中に GT のカウンタを読む経路は無い。

		/**
		* 描画フレームを開く(Device::BeginFrame + アップロードページ回収 + 完了したピック結果の回収)。
		* **位置は暫定で tick の先頭**(EngineLoop)。sim と描画を重ねる段では同期点の先頭へ移す — その前提は、
		* 同期点より前にゲーム側が GPU 作業を直接発行する経路(地形の編集セッション/侵食ベイクの即時実行・
		* 読み戻し)がバリア経由になること(今はそれらがこの括りの内側で走ることに依存している)。
		*/
		void BeginRenderFrame();

		/** BeginRenderFrame と EndRenderFrame の間か(描画を 1 度も発行しなかった tick の後始末判定用)。 */
		[[nodiscard]] bool IsInRenderFrame() const noexcept { return _inRenderFrame; }

		/**
		* ビデオメモリ予算から決まる内部解像度比の上限(1 = 制限なし。BeginRenderFrame で更新)。
		* 結線層は r.RenderScale をこれでクランプする(r.RenderScale.VramLimit / r.RenderScale.VramLimitMin)。
		*/
		[[nodiscard]] float VideoMemoryRenderScaleLimitValue() const noexcept { return _videoMemoryRenderScaleLimit.Limit(); }

		/** 見え方の先読みの状態(VideoMemoryBudget.md §8.2 段階 5)。Waiting 以外は終端(要求は返してある)。 */
		enum class ViewPrefetchState : uint8_t
		{
			Unknown,   // 無効なチケット / 記録が古くて捨てた
			Waiting,   // 要求が揃うのを待っている
			Ready,     // 全て Ready
			Degraded,  // 待つものは無いが Failed がある(予算・読み出し)= 粗いまま進む
			TimedOut,  // 上限フレームを過ぎた(待ち続けない)
			Cancelled, // CancelViewPrefetch / 同じ持ち主の次の先読みで打ち切った
		};

		/**
		* 先読み: view(次のショット・カットの後・暗転明けの見え方)から見えるマテリアルのテクスチャの常駐要求を今出し、
		* 揃うのを待つゲートを作ってチケットを返す(TextureStreamer::PrefetchView + TextureResidencyGate)。描画は止めない
		* = 待つかどうかは呼び出し側(フェードを保つ・カットを遅らせる)。maxWaitFrames を過ぎたら TimedOut で開く。
		* 終端になった時点で要求を返す(以後は通常の見積もりの管理)。
		*/
		[[nodiscard]] uint32_t PrefetchView(const RenderView& view, const MeshFeature& meshes, uint32_t maxWaitFrames);
		[[nodiscard]] ViewPrefetchState GetViewPrefetchState(uint32_t ticket) const noexcept;
		/** 打ち切る(要求を返し Cancelled。終端済み・無効は何もしない)。 */
		void CancelViewPrefetch(uint32_t ticket);
		/**
		* カメラカット(テンポラル履歴の無効化)を検出した viewport の今の見え方を先読みする(ViewportRenderer が呼ぶ)。
		* 同じ viewport の前の先読みは打ち切る(カットが続いたら古いショットを待たない)。
		*/
		void PrefetchAfterCut(uint64_t viewportId, const RenderView& view, const MeshFeature& meshes);
		/** 直近のカット後の先読み(無ければ 0)。 */
		[[nodiscard]] uint32_t LastCutPrefetch(uint64_t viewportId) const noexcept;

		/**
		* RenderGraph の一時リソースのプール(全窓・全ビューポート・全シーンで 1 つ。描画側 = UiRenderer が毎フレームの
		* RenderGraph に渡す)。描画の資源なので device と同じ寿命の RenderSystem が持ち、フレームは EndRenderFrame が進める。
		*/
		[[nodiscard]] RenderGraphResourcePool& GetTransientResourcePool() noexcept { return _transientPool; }
		[[nodiscard]] const RenderGraphResourcePool& GetTransientResourcePool() const noexcept { return _transientPool; }

		/**
		* GPU メモリのダンプ(gpu.memdump。Docs/Design/GpuMemoryView.md)を要求する。次の EndRenderFrame(プールのフレーム末の後)で
		* ProjectSaved/GpuMemory/<fileName> へ書く。fileName はファイル名に使える文字だけを残す(空 = タイムスタンプ名)。
		*/
		void RequestGpuMemoryDump(StringView fileName);

		/** 今の(開いていなければ次に開く)描画フレームの番号。EndRenderFrame で進む。 */
		[[nodiscard]] uint64_t RenderFrameIndex() const noexcept { return _renderFrameIndex; }

		//--- ゲーム側 ⇔ 描画側の受け渡し口(§7-3 の 5。ゲーム側は RenderPipeline のメソッドを直接呼ばない) ---

		/**
		* GPU ピックを要求する(ゲーム側)。要求は次のフレームパケットの組み立てで PickRequestFramePacket として載る。
		* 同一 viewport の未消化要求は後勝ち。ピック非対応の viewport(ゲーム view)への要求は描画側で捨てられる。
		*/
		void RequestPick(uint64_t viewportId, uint32_t x, uint32_t y);

		/**
		* 完了したピック結果を 1 件取り出す(ゲーム側。true = outPickingId 有効。0 = 何もない場所)。
		* 読むのは DeliverPickResults が渡した分だけ(描画側が回収中の配列は読まない)。
		*/
		[[nodiscard]] bool TryTakePickResult(uint64_t viewportId, uint32_t& outPickingId);

		/**
		* 描画側が回収したピック結果(BeginRenderFrame)をゲーム側の棚へ渡す。**描画が走っていない時に、フレーム駆動側が呼ぶ**
		* (今は BeginRenderFrame の直後 = tick の頭。重ねる段では同期点の頭)。描画側 → ゲーム側の結果が越える唯一の点。
		*/
		void DeliverPickResults();

		/**
		* この viewport 宛ての未消化のピック要求を取り出す(ゲーム側。フレームパケットを組み立てる側が呼ぶ)。
		* true = outX / outY 有効(要求は消える)。座標は出力解像度のピクセル。
		*/
		[[nodiscard]] bool TakePickRequest(uint64_t viewportId, uint32_t& outX, uint32_t& outY);

		/**
		* view のポストプロセスの基底(Override 付きの Params。例: プレビューの固定露出)を差し替える(ゲーム側)。
		* 値は次のフレームパケットの組み立てで PostProcessFramePacket として載り、描画側が ViewState::postProcessBase へ写す
		* (ゲーム側は ViewState へ直接書かない)。同じ viewport の未消化の値は後勝ち。変えたときだけ呼べばよい(描画側が保持する)。
		*/
		void SetViewPostProcessBase(uint64_t viewportId, PostProcessSnapshot base);
		/** この viewport 宛ての未消化の基底があるか(組み立て側が、無いフレームに入れ物を作らないための問い合わせ)。 */
		[[nodiscard]] bool HasPendingViewPostProcessBase(uint64_t viewportId) const noexcept;
		/** この viewport 宛ての未消化の基底を取り出す(フレームパケットを組み立てる側が呼ぶ)。true = outBase 有効。 */
		[[nodiscard]] bool TakeViewPostProcessBase(uint64_t viewportId, PostProcessSnapshot& outBase);

		/**
		* scene が生きていて世代が一致するか(描画側。パケットに載った scene の参照を使う前に確かめる)。
		* false = 公開後に破棄された / 別の scene が同じアドレスに作られた。
		*/
		[[nodiscard]] bool IsLiveScene(const RenderScene* scene, uint64_t sceneEpoch) const noexcept;

		/**
		* **描画フレームの末尾**(全窓の RenderGraph::Execute の後に 1 回。描画側 = UiRenderer::EndFrame が呼ぶ)。
		* 「描画がそのフレームを処理し終えた」ことに依存する後始末をここへ集める:
		*  - 生存する全 RenderScene の prevTransform 追従(TAA velocity 用。描いた状態が次フレームの prev)
		*  - hot-reload で retire した旧 GPU 実体(mesh / texture / terrain)の実破棄
		*  - Device::EndFrame(フレーム末フェンス)と描画フレーム番号の前進
		* ゲーム側(World / 結線層)は呼ばない = 描画シーンの窓外書き込みにならない(RenderSceneWriteGate)。
		* sim と描画を重ねる段では、これが RenderThread 側のフレーム末処理になる。
		*/
		void EndRenderFrame();

		/**
		* 生存する全 RenderScene のデバッグ線を描画入力として公開し、寿命を進める(DebugDrawQueue::PublishFrame)。
		* フレーム駆動側(EngineLoop)がゲーム側の同期点で 1 フレーム 1 回呼ぶ = 今フレームの生産者の発行より後・
		* 描画発行より前。シーンごとに呼ぶ側を分けない(プレビュー等の持ち主ごとの呼び忘れで線が溜まらない)。
		*/
		void PublishDebugDraw(float deltaSeconds);

		/** RenderScene の ctor / dtor が呼ぶ(EndRenderFrame / PublishDebugDraw の巡回対象。非所有)。 */
		void RegisterScene(RenderScene& scene);
		void UnregisterScene(RenderScene& scene);

	private:
		/** GPU メモリのダンプを書く(EndRenderFrame から。RequestGpuMemoryDump の説明)。 */
		void WriteGpuMemoryDump(StringView fileName);

	private:
		// 宣言順が初期化順・破棄は逆順: device を先頭に置き、サービス群より後に破棄されるようにする
		// (pipeline は shaders に依存)。
		std::unique_ptr<rhi::Device> _device;
		GpuUploadManager _uploads; // staging 転送(利用者=scene/ブリッジより後・device より前に死ぬ)
		SamplerCache _samplers;    // 動的サンプラ(**最初にサンプラを確保する = index 0 が既定 LinearWrap になる**)
		RenderTextureSystem _renderTextures; // テクスチャ GPU 実体の所有者(全シーン共有・Guid+世代キー)
		RenderMeshSystem _renderMeshes;      // メッシュ GPU 実体+BLAS の所有者(全シーン共有・Guid+世代キー)
		ShaderLibrary _shaders;
		MaterialSystem _materials;
		MaterialCollectionBuffer _materialCollections; // Material Parameter Collection の値(固定容量・SRV 安定)
		RenderTerrainSystem _renderTerrains; // 地形 GPU 実体の所有者(全シーン共有。ノード param を _materials へ登録)
		MaterialShaderCache _materialShaders;
		PsoCache _psoCache; // パス PSO の共有キャッシュ(pipeline 群より先に生成・後に破棄)
		RtSurfaceBakeCache _rtSurfaceBake; // RT のヒット面の焼き(_materials のブロック位置がキー = _materials より後に宣言)
		RenderGraphResourcePool _transientPool; // RenderGraph の一時リソース(device より後に宣言 = device より先に破棄)
		bool _gpuMemoryDumpRequested{ false };
		String _gpuMemoryDumpFileName{};
		struct PickRequest final
		{
			uint64_t viewportId{ 0 };
			uint32_t x{ 0 };
			uint32_t y{ 0 };
		};
		struct PickResult final
		{
			uint64_t viewportId{ 0 };
			uint32_t pickingId{ 0 };
		};
		// 受け渡し口の実体。今は単一スレッドなので素の配列(重ねる段では同期点で受け渡すか、ここだけ排他する)。
		std::vector<PickRequest> _pickRequests; // ゲーム側が積み、フレームパケットの組み立てが引き取る
		struct PendingPostProcessBase final
		{
			uint64_t viewportId{ 0 };
			PostProcessSnapshot base{};
		};
		std::vector<PendingPostProcessBase> _pendingPostProcessBases; // ゲーム側が積み、フレームパケットの組み立てが引き取る
		std::vector<PickResult> _harvestedPickResults; // 描画側が BeginRenderFrame で積む(ゲーム側は読まない)
		std::vector<PickResult> _pickResults;          // ゲーム側の棚(DeliverPickResults が渡し、TryTakePickResult が取り出す)
		uint64_t _renderFrameIndex{ 0 };
		struct ViewPrefetch final
		{
			TextureResidencyGate gate{};
			ViewPrefetchState state{ ViewPrefetchState::Waiting };
			uint64_t settledFrame{ 0 };
		};
		std::unordered_map<uint32_t, ViewPrefetch> _viewPrefetches{};
		std::unordered_map<uint64_t, uint32_t> _cutPrefetchByViewport{};
		uint32_t _nextViewPrefetchTicket{ 1 };
		/** 先読みのゲートを進める(BeginRenderFrame)。終端は要求を返し、古い記録は捨てる。 */
		void PollViewPrefetches();
		bool _inRenderFrame{ false };
		VideoMemoryRenderScaleLimit _videoMemoryRenderScaleLimit{};
		std::vector<RenderScene*> _scenes; // 生存中の RenderScene(非所有。scene の ctor/dtor が登録/解除)
		std::unordered_map<uint64_t, std::unique_ptr<ViewState>> _viewStates; // 履歴(pipeline より長寿=後に宣言しない)
		std::unordered_map<uint64_t, std::unique_ptr<RenderPipeline>> _viewportPipelines; // 最後に宣言 = 最初に破棄
	};
}
