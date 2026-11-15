#pragma once
#include <ZnRenderer/RendererApi.h>
#include <cstddef>
#include <cstdint>

namespace zen
{
	/**
	* 描画シーン(RenderScene と、それが参照する GPU 実体キャッシュ)への**ゲーム側書き込み**の契約
	* (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7「単一 writer / freeze 契約」)。
	*
	* 書き手は 2 種類ある:
	*  - **ゲーム側**(結線層 = RenderSceneBinder / RenderResourceBridge / PreviewScene、エディタのブリッジ):
	*    World の状態を描画用の保持データへ写す。**本ゲートの対象**。
	*  - **描画側**(RenderPipeline::PrepareScene 配下の feature 更新・GPU Scene 再構築): 描画フレームの
	*    一部として走る。対象外(将来 RenderThread が所有する側)。
	*
	* 状態は 4 つ(プロセスで 1 つ。描画は全シーンを同じフレームで読むのでシーン別にしない):
	*  - **Frozen**: 描画がシーンを読んでいる(グラフ構築〜Execute)。ゲーム側の書き込みは**契約違反 = assert**。
	*    収集はポインタ配列を並列に読むので、ここでの書き込みは再配置・破棄後参照になる。
	*  - **SyncWindow**: World → 描画の同期点(遅延破棄 flush / Extract = FlushChangedEntities 〜 BeginFrame 〜 packet の適用)。
	*    ゲーム側の書き込みが本来あるべき場所。
	*  - **Barrier**: 描画側の所有物の寿命操作(全消し・view 状態 / パイプラインの破棄。RenderSceneBarrierScope)。
	*    フレームのどこからでも入れるが、描画の連鎖が終わってから行う契約(Frozen 中に入ると assert)。
	*  - **Open**: どちらでもない。単一スレッドの今は安全だが、sim と描画を重ねると描画中と同義になる。
	*    ここでの書き込みは**窓外書き込み**として site 別に数える(stats.SceneWrites で一覧。
	*    RenderThread 化の前に SyncWindow へ寄せる対象の洗い出し用)。
	*
	* **これは実行順序の契約を検査する道具で、排他ではない**。「書いてはいけない期間を表現した」ことと「並行実行時に
	* 書き込みが起きないことを保証した」ことは別で、後者は描画側の完了待ちと受け渡しデータの所有権で作る
	* (同設計書 §7-3「ゲートと §7-2 のスナップショットが保証していること / していないこと」)。
	*
	* スレッド: 状態の変更と NoteWrite はゲームスレッド専用(記録ワーカーは結線層を呼ばない)。
	*/
	class ZNRENDERER_API RenderSceneWriteGate final
	{
	public:
		/** 窓外書き込みの集計 1 件(site は文字列リテラルのアドレスで同一視する)。 */
		struct SiteCount final
		{
			const char8_t* site{ nullptr };
			uint32_t count{ 0 };
		};

		static void BeginFreeze() noexcept;
		static void EndFreeze() noexcept;
		static void BeginSyncWindow() noexcept;
		static void EndSyncWindow() noexcept;

		static void BeginBarrier() noexcept;
		static void EndBarrier() noexcept;

		[[nodiscard]] static bool IsFrozen() noexcept;
		[[nodiscard]] static bool IsInSyncWindow() noexcept;
		[[nodiscard]] static bool IsInBarrier() noexcept;

		/**
		* ゲーム側の書き込み口の先頭で呼ぶ。Frozen なら assert、Open なら窓外書き込みとして数える。
		* site は**文字列リテラル**(アドレスをキーに数えるので寿命が要る)。
		*/
		static void NoteWrite(const char8_t* site) noexcept;

		/**
		* **共有サービス**(GpuUploadManager への積み込み・GPU 実体の生成)の利用口で呼ぶ。ゲーム側(結線層の Resolve)と
		* 描画側(feature のグラフ構築)の両方から正当に呼ばれるので Frozen でも assert しない。Open のときだけ
		* 窓外として数える = 「描画が走っていない間だけゲーム側が触れる」契約(GpuUploadManager.h)から外れている
		* ゲーム側の呼び出しが site 別に見える。
		*/
		static void NoteSharedServiceUse(const char8_t* site) noexcept;

		/** 窓外書き込みの集計を out へ写して 0 に戻す。返値 = 書いた件数(capacity 超過分は捨てる)。 */
		static size_t ConsumeOutOfWindowWrites(SiteCount* out, size_t capacity) noexcept;

	private:
		static void CountOutOfWindow(const char8_t* site) noexcept;
	};

	/** 描画がシーンを読む区間(グラフ構築〜Execute)を囲う。入れ子可。 */
	class RenderSceneFreezeScope final
	{
	public:
		RenderSceneFreezeScope() noexcept { RenderSceneWriteGate::BeginFreeze(); }
		~RenderSceneFreezeScope() { RenderSceneWriteGate::EndFreeze(); }
		RenderSceneFreezeScope(const RenderSceneFreezeScope&) = delete;
		RenderSceneFreezeScope& operator=(const RenderSceneFreezeScope&) = delete;
	};

	/** World → 描画の同期点を囲う。入れ子可(プレビュー等の所有側が自前で flush する経路も同じ窓)。 */
	class RenderSceneSyncWindowScope final
	{
	public:
		RenderSceneSyncWindowScope() noexcept { RenderSceneWriteGate::BeginSyncWindow(); }
		~RenderSceneSyncWindowScope() { RenderSceneWriteGate::EndSyncWindow(); }
		RenderSceneSyncWindowScope(const RenderSceneSyncWindowScope&) = delete;
		RenderSceneSyncWindowScope& operator=(const RenderSceneSyncWindowScope&) = delete;
	};

	/**
	* **バリア**: 描画側の所有物の寿命操作(scene の全消し・view 状態 / パイプラインの破棄)を囲う
	* (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 2)。
	* 契約 = 「描画の連鎖が手持ちのフレームを処理し終えてから行う」。同期点の窓とは別物で、フレームのどこからでも呼べるが、
	* 描画中(Frozen)に入るのは契約違反(assert)。中の書き込みは窓外として数えない。
	* 今は描画が同じスレッドで終わっているので待つ物は無い。描画の連鎖をタスクにする段で、ここが完了待ちの置き場になる。
	* 入れ子可。
	*/
	class RenderSceneBarrierScope final
	{
	public:
		RenderSceneBarrierScope() noexcept { RenderSceneWriteGate::BeginBarrier(); }
		~RenderSceneBarrierScope() { RenderSceneWriteGate::EndBarrier(); }
		RenderSceneBarrierScope(const RenderSceneBarrierScope&) = delete;
		RenderSceneBarrierScope& operator=(const RenderSceneBarrierScope&) = delete;
	};
}
