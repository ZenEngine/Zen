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
	* スレッド: 同期点の窓・バリア・NoteWrite はゲームスレッド専用(記録ワーカーは結線層を呼ばない)。freeze は描画の連鎖が立てる。
	*
	* **sim と描画を重ねるとき**(描画の連鎖が別のスレッドで走る。同設計書 §7-5 の段 7):
	*  - 同期点の窓とバリアへ入る前に、**描画の連鎖が手持ちのフレームを処理し終えるのを待つ**(SetRenderChainWaiter で登録した関数を呼ぶ)。
	*    フレーム駆動(EngineLoop)は同期点の頭で自分で待つが、プレビューなどフレームの途中で自前の窓 / バリアを開く経路も、これで安全になる。
	*  - 描画の連鎖のスレッドは MarkRenderChainThread で印を付ける。そのスレッドからの NoteWrite / NoteSharedServiceUse は描画側の利用なので
	*    数えない(窓外書き込みの集計はゲームスレッドの物だけ)。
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

		/**
		* 「描画の連鎖が手持ちのフレームを処理し終えるまで待つ」関数を登録する(null = 待つ物なし = 単一スレッド)。
		* ゲームスレッドが同期点の窓 / バリアへ入る時(入れ子の外側だけ)に呼ばれる。描画の連鎖のスレッドからは呼ばれない。
		*/
		using RenderChainWaiter = void (*)(void* user);
		static void SetRenderChainWaiter(RenderChainWaiter waiter, void* user) noexcept;
		/** 今のスレッドが描画の連鎖かどうかの印(描画の連鎖のスレッドが、仕事の前後で立てて下ろす)。 */
		static void MarkRenderChainThread(bool isRenderChain) noexcept;
		[[nodiscard]] static bool IsRenderChainThread() noexcept;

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

		/**
		* **ゲーム側が、描画側の持ち物を読んだ / 書いた**所で呼ぶ(結線層の bridge の入口など)。assert はしない(数えるだけ)。
		* sim と描画を重ねて待たない形(同設計書 §7-7 のモデル B)の判定基準 1 = 「ゲーム側は、同期点の窓の中でも描画側を読まない・
		* 書かない」の物差し。数える先:
		*  - 同期点の窓の中: **窓の中の利用**(ConsumeInWindowAccesses。SetInWindowCounting(true) の間だけ数える)
		*  - Open / Frozen: 窓外書き込みと同じ表(ConsumeOutOfWindowWrites)
		*  - バリアの中・描画の連鎖のスレッド・RenderChainWorkScope の中: 数えない
		* NoteWrite / NoteSharedServiceUse も、窓の中では同じ「窓の中の利用」に数える。
		*/
		static void NoteRenderSideAccess(const char8_t* site) noexcept;

		/**
		* 描画側の仕事を、**描画の連鎖が別にあるのに**ゲームスレッドが代わりに走らせた、を数える(RenderChainWorkScope の site 付きの形が呼ぶ)。
		* 描画の連鎖が無い(単一スレッド。SetRenderChainWaiter が null)なら数えない = 単一スレッドでは、全部が同じスレッドで正しい。
		*/
		static void NoteRenderWorkOnGameThread(const char8_t* site) noexcept;

		/** 窓の中の利用を数えるか(既定 = 数えない。stats.SceneWrites とテストが立てる。呼び出しの多い入口の負荷を既定で 0 にする)。 */
		static void SetInWindowCounting(bool enabled) noexcept;

		/** 窓外書き込みの集計を out へ写して 0 に戻す。返値 = 書いた件数(capacity 超過分は捨てる)。 */
		static size_t ConsumeOutOfWindowWrites(SiteCount* out, size_t capacity) noexcept;
		/** 窓の中の利用の集計を out へ写して 0 に戻す。返値 = 書いた件数(capacity 超過分は捨てる)。 */
		static size_t ConsumeInWindowAccesses(SiteCount* out, size_t capacity) noexcept;

	private:
		static void CountOutOfWindow(const char8_t* site) noexcept;
		static void CountInWindow(const char8_t* site) noexcept;
	};

	/**
	* **描画側の仕事**を、今のスレッドで行う区間を囲う(描画フレームの頭の準備 = RenderSystem::BeginRenderFrame など。描画の連鎖が
	* 止まっている時に、ゲームスレッドが代わりに走らせる描画側の仕事)。中からの NoteWrite / NoteSharedServiceUse は描画側の利用として
	* 数えない。描画の連鎖のスレッド自身は MarkRenderChainThread で印を付けたままなので、囲う必要は無い(囲っても害は無い)。入れ子可。
	*/
	class RenderChainWorkScope final
	{
	public:
		RenderChainWorkScope() noexcept
			: _previous{ RenderSceneWriteGate::IsRenderChainThread() }
		{
			RenderSceneWriteGate::MarkRenderChainThread(true);
		}
		/** site 付き: 描画の連鎖が別にあるのにゲームスレッドが走らせた回数を、site ごとに数える(§7-7 の段 B0)。 */
		explicit RenderChainWorkScope(const char8_t* const site) noexcept
			: _previous{ RenderSceneWriteGate::IsRenderChainThread() }
		{
			RenderSceneWriteGate::NoteRenderWorkOnGameThread(site);
			RenderSceneWriteGate::MarkRenderChainThread(true);
		}
		~RenderChainWorkScope() { RenderSceneWriteGate::MarkRenderChainThread(_previous); }
		RenderChainWorkScope(const RenderChainWorkScope&) = delete;
		RenderChainWorkScope& operator=(const RenderChainWorkScope&) = delete;

	private:
		bool _previous;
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
