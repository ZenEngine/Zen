#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/Assets/ResourceId.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class EditorLinkSubsystem;
	class PreviewViewportSession;
	class RenderSystem;
	class ResourceManager;
	struct AnimPreviewDocumentInfo;
	struct EffectPreviewStatsInfo;
	struct EffectPreviewState;
	struct EffectPreviewSnapshotInfo;

	/** プレビュー要求(エディタの OpenMeshPreview / コンソール preview.* の共通の型付き入口)。 */
	struct PreviewRequest final
	{
		Guid assetGuid{};        // 無効 = 窓を開く/再表示するだけ(アセット差し替えなし)
		uint64_t requestId{ 0 }; // 単調増加(最新以外のロード完了=FocusOn を破棄する鍵)
		uint64_t sessionId{ 0 }; // エディタ採番の窓 ID(0 = コンソール/スタンドアロンの既定窓)
		uint32_t assetType{ 0 }; // アセット型 fourCC(0 = StaticMesh 既定・'PRFB' = Prefab)
	};

	using PreviewSessionId = uint64_t;

	/**
	* アセットプレビューのセッション管理サブシステム(**複数窓対応**。UE の各アセットエディタが独立窓を
	* 持つのと同型)。エディタは 1 メッシュ = 1 窓を sessionId で採番し、各 sessionId に固有の
	* <see cref="PreviewViewportSession"/>(第 2 OS 窓 + PreviewScene + viewport)が対応する。
	*
	* 窓はプール再利用: Close で破棄せず Hide して free リストへ戻し、次の Open が空きを再利用する
	* (窓数 = 同時表示の最大数で頭打ち。GPU idle 待ちの swapchain 破棄を避ける)。
	* EngineLoop はプレビューを知らない — 毎フレーム処理は TickScheduler(FrameBegin=要求適用 /
	* PreRender=カメラ更新+draw item / PostRender=retire)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API PreviewSessionSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		PreviewSessionSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
			ResourceManager& resources, ViewportContextRegistry& viewports, TickScheduler& tickScheduler);
		~PreviewSessionSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

		/**
		* プレビューを開く(適用は次の FrameBegin)。request.sessionId ごとに固有の窓を割り当て/再利用する。
		* 窓生成/再表示後に MeshPreviewReady(sessionId, hwnd)をエディタへ送る。
		*/
		PreviewSessionId Open(const PreviewRequest& request);

		/** その sessionId の窓を閉じる(Hide してプールへ返す。次の Open が再利用)。 */
		void Close(PreviewSessionId sessionId);

		/** セッションの実体(未生成は nullptr)。 */
		[[nodiscard]] PreviewViewportSession* Find(PreviewSessionId sessionId) noexcept;

		/** sessionId の窓の ViewportId(開いていなければ invalid。viewport キャプチャの対象解決)。 */
		[[nodiscard]] ViewportId FindViewport(uint64_t sessionId) noexcept;

		//--- コンソール(preview.* / asset.registerfile)の型付き thin 入口。適用は次の FrameBegin。 ---
		//    sessionId=0 はコンソール/スタンドアロンの既定窓。エディタは各窓の sessionId を渡す。
		void RequestViewMode(uint64_t sessionId, int32_t viewMode);
		void RequestEnvironmentEnabled(uint64_t sessionId, bool enabled);
		void RequestEnvironmentRotation(uint64_t sessionId, float degrees);      // preview.envrot
		void RequestEnvironmentIntensity(uint64_t sessionId, float intensity);   // preview.envintensity
		void RequestEnvironmentBackground(uint64_t sessionId, bool visible);     // preview.envbg
		void RequestEnvironmentBackgroundBlur(uint64_t sessionId, float mip);    // preview.envblur
		void RequestCollisionVisible(uint64_t sessionId, bool visible);
		void RequestSkinnedLod(uint64_t sessionId, int32_t lod); // -1 = 自動(画面被覆率)

		/**
		* コリジョン表示オーバーライド(エディタの Generate/Clear 直後=未保存データの即時表示)。
		* レイアウトは凸包生成 API と同じ(ハル順連結 float3 + ハルごとの点数/インデックス数。
		* index はハルローカル)。全配列空 = 「コリジョン無し」の表示(Clear 直後)。適用は次の FrameBegin。
		*/
		void RequestCollisionOverride(uint64_t sessionId, std::vector<float> pointsXyz,
			std::vector<uint32_t> hullPointCounts, std::vector<uint32_t> indices,
			std::vector<uint32_t> hullIndexCounts);

		/** 稼働中インスタンス(プロセスに 1 つ。無ければ null)。SceneSync 等の別サブシステムからの通知用。 */
		[[nodiscard]] static PreviewSessionSubsystem* GetActive() noexcept;

		/**
		* アセットのホットリロード通知(保存→再 cook →パス再登録。ResourceManager::Reload は通知元が実施済み)。
		* プレビューワールドはメイン binder のリロード経路の外にいるため、表示中セッションの
		* メッシュ参照をここで新世代へ再解決する(旧世代を掴んだままコリジョン等が stale になるのを防ぐ)。
		*/
		void NotifyAssetReloaded(const Guid& guid);
		void RequestEnvironmentAsset(uint64_t sessionId, const Guid& cubeGuid);
		void RequestOpenMeshFile(StringView absolutePath);   // スタンドアロンデバッグ(session 0)
		void RequestOpenPrefabFile(StringView absolutePath); // スタンドアロンデバッグ(session 0・'PRFB' 経路)
		void RequestOpenEffectFile(StringView absolutePath); // スタンドアロンデバッグ(session 0・Effect 経路)
		/** スタンドアロンデバッグ(session 0・UI レイアウト経路): JSON マークアップをエディタと同じ経路で表示する。 */
		void RequestOpenUiLayoutFile(StringView absolutePath);
		void RequestEffectState(uint64_t sessionId, const EffectPreviewState& state);
		/** スタンドアロン検証(session 0): 粒を読み戻して要約をログへ出す(エディタには IPC で届く)。 */
		void RequestEffectSnapshot(uint64_t sessionId);
		void RequestScreenshot(uint64_t sessionId, StringView fileName); // プレビュー窓の PNG(スタンドアロン検証)
		void SetLogEffectStats(bool enabled) noexcept { _logEffectStats = enabled; }
		void RequestRegisterAssetFile(StringView absolutePath);
		void RequestRegisterAssetDirectory(StringView absoluteDir); // ディレクトリ一括(スタンドアロンデバッグ)

	private:
		//--- 保留操作(コンソール/IPC はフレーム途中に届く。適用は FrameBegin の ProcessRequests)。 ---
		enum class OpKind : uint8_t
		{
			Open, Close, MeshFile, PrefabFile, EffectFile, Screenshot, ViewMode, EnvEnabled, EnvAsset, CollisionVisible, CollisionOverride,
			AnimContext, AnimState, SkinnedLod,
			EffectState, // value=loop, value2=floor, hash=move(bit0)|paused(bit1), seq=restartSeq, requestId=snapshotSeq
			EffectSnapshot, // スタンドアロン検証: 今の状態のまま snapshotSeq だけ進める
			EnvRotation, EnvIntensity, EnvBackground, EnvBlur, // 環境表示設定(f0 / value)
			UiLayoutState // path=markup, text=selectedPath, value=designWidth, value2=designHeight
		};
		struct PendingOp final
		{
			OpKind kind{ OpKind::Open };
			uint64_t sessionId{ 0 };
			Guid guid{};
			uint64_t requestId{ 0 };
			int32_t value{ 0 };
			String path{}; // MeshFile / UiLayoutState(markup)
			String text{}; // UiLayoutState(selectedPath)のみ
			// AnimContext(guid=skeleton / guid2=clip / guid3=skinnedMesh)・AnimState(value=playing,
			// value2=loop, f0=rate, f1=time, seq=seekSeq, hash=selectedJointPathHash)のみ。
			Guid guid2{};
			Guid guid3{};
			int32_t value2{ 0 };
			float f0{ 0.0f };
			float f1{ 0.0f };
			uint32_t seq{ 0 };
			uint64_t hash{ 0 };
			// CollisionOverride のみ(凸包生成 API と同じレイアウト)。
			std::vector<float> pointsXyz{};
			std::vector<uint32_t> hullPointCounts{};
			std::vector<uint32_t> indices{};
			std::vector<uint32_t> hullIndexCounts{};
			std::vector<uint8_t> flags{}; // EffectState のみ(hiddenParts)
		};

		void ProcessRequests();                 // FrameBegin: 保留操作の適用(窓の割当/差し替え/設定)
		void UpdateAndDraw(float deltaSeconds);  // PreRender: 全セッションのカメラ更新+draw item

		/** アニメプレビュー document(joint 木・クリップ情報・結合診断)を ZPRB 化してエディタへ送る。 */
		void SendAnimDocument(uint64_t sessionId, const AnimPreviewDocumentInfo& info);

		/** Effect プレビューの指標を ZPRB 化してエディタへ送る(EffectPreviewStatsMsg)。 */
		void SendEffectStats(uint64_t sessionId, const EffectPreviewStatsInfo& info);

		/** Effect プレビューの粒のスナップショットを ZPRB 化してエディタへ送る(EffectPreviewSnapshotMsg)。 */
		void SendEffectSnapshot(uint64_t sessionId, const EffectPreviewSnapshotInfo& info);

		/** EffectState の保留操作 → 状態(ビットの詰め方は OpKind::EffectState の注記)。 */
		[[nodiscard]] static EffectPreviewState ToEffectState(const PendingOp& op);

		/** sessionId の窓を確保する(active にあれば再利用 / free があれば再利用 / 無ければ生成)。 */
		[[nodiscard]] PreviewViewportSession& AcquireSession(uint64_t sessionId);
		/** sessionId の窓を Hide して free へ返す(active から外す)。 */
		void ReleaseSession(uint64_t sessionId);
		/** 既定環境(同梱 cooked TextureCube)を一度だけ登録し、ResourceId を返す(無ければ無効)。 */
		[[nodiscard]] ResourceId EnsureDefaultEnvironment();

		RenderSystem& _renderSystem;
		ResourceManager& _resources;
		ViewportContextRegistry& _viewports;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr }; // Initialize で解決(Required 依存=初期化済み保証)
		// Open より先に届いた Effect プレビューの状態(sessionId → op)。Open でセッションができたら適用する
		// (エディタは Open の直後に状態を送るが、コンソールや再接続では順序が逆になり得る)。
		std::unordered_map<uint64_t, PendingOp> _deferredEffectState{};
		// 最後に適用した Effect プレビューの状態(sessionId → op)。スタンドアロンの preview.effectsnapshot が snapshotSeq だけ進める。
		std::unordered_map<uint64_t, PendingOp> _lastEffectState{};
		std::unordered_map<uint64_t, PendingOp> _deferredUiLayoutState{}; // Open より先に届いた UI レイアウト状態
		bool _logEffectStats{ false }; // preview.effectstats(スタンドアロンでは送り先が無いのでログへ出す)

		// 窓プール: 所有は _sessionPool、割当は _active(sessionId→窓)、空きは _free。
		std::vector<std::unique_ptr<PreviewViewportSession>> _sessionPool;
		std::unordered_map<uint64_t, PreviewViewportSession*> _active;
		std::vector<PreviewViewportSession*> _free;

		std::vector<PendingOp> _ops{};
		std::vector<String> _pendingRegisterFiles{};
		uint64_t _requestCounter{ 0 };            // コンソール(session 0)用の requestId 採番
		ResourceId _defaultEnvironmentCube{};        // 同梱既定環境(一度だけ登録)
		bool _defaultEnvironmentResolved{ false };

		TickFunction _processTick{};
		TickFunction _drawTick{};
	};
}
