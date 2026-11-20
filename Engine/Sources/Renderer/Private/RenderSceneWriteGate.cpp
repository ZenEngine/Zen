#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnCore/AssertionMacros.h>
#include <atomic>

namespace zen
{
	namespace
	{
		// IsFrozen は記録ワーカーからも読めるよう atomic(立てるのは描画の連鎖)。
		std::atomic<int32_t> g_freezeDepth{ 0 };
		// 描画の連鎖の完了待ち(sim と描画を重ねるモード。登録・解除は描画が走っていない時にゲームスレッドから)。
		RenderSceneWriteGate::RenderChainWaiter g_renderChainWaiter{ nullptr };
		void* g_renderChainWaiterUser{ nullptr };
		thread_local bool t_isRenderChainThread{ false };

		void WaitForRenderChain() noexcept
		{
			if (g_renderChainWaiter != nullptr && !t_isRenderChainThread)
			{
				g_renderChainWaiter(g_renderChainWaiterUser);
			}
		}
		int32_t g_syncWindowDepth{ 0 };
		int32_t g_barrierDepth{ 0 };

		// 窓外書き込みの site 別カウンタ。site はリテラルのアドレス = 種類は書き込み口の数で頭打ち。
		constexpr size_t kMaxSites{ 32 };
		RenderSceneWriteGate::SiteCount g_sites[kMaxSites]{};
		size_t g_siteCount{ 0 };

		// 窓の中の利用(ゲーム側が、同期点の窓の中で描画側の持ち物を読み書きした)の site 別カウンタ(§7-7 の段 B0)。
		constexpr size_t kMaxWindowSites{ 96 };
		RenderSceneWriteGate::SiteCount g_windowSites[kMaxWindowSites]{};
		size_t g_windowSiteCount{ 0 };
		bool g_countInWindow{ false };

		void CountSite(RenderSceneWriteGate::SiteCount* const sites, size_t& count, const size_t capacity, const char8_t* const site) noexcept
		{
			for (size_t i{ 0 }; i < count; ++i)
			{
				if (sites[i].site == site)
				{
					++sites[i].count;
					return;
				}
			}
			if (count < capacity)
			{
				sites[count++] = RenderSceneWriteGate::SiteCount{ site, 1 };
			}
		}

		size_t ConsumeSites(RenderSceneWriteGate::SiteCount* const sites, const size_t count,
			RenderSceneWriteGate::SiteCount* const out, const size_t capacity) noexcept
		{
			size_t written{ 0 };
			for (size_t i{ 0 }; i < count; ++i)
			{
				if (sites[i].count != 0 && written < capacity)
				{
					out[written++] = sites[i];
				}
				sites[i].count = 0; // site 自体は残す(アドレス登録の再探索を避ける)
			}
			return written;
		}
	}

	void RenderSceneWriteGate::SetRenderChainWaiter(const RenderChainWaiter waiter, void* const user) noexcept
	{
		g_renderChainWaiter = waiter;
		g_renderChainWaiterUser = user;
	}

	void RenderSceneWriteGate::MarkRenderChainThread(const bool isRenderChain) noexcept
	{
		t_isRenderChainThread = isRenderChain;
	}

	bool RenderSceneWriteGate::IsRenderChainThread() noexcept
	{
		return t_isRenderChainThread;
	}

	void RenderSceneWriteGate::BeginFreeze() noexcept
	{
		// 描画の連鎖が別のスレッドのとき、窓 / バリアの深さはゲームスレッドの変数なので読まない(ゲームスレッドは、窓 / バリアへ
		// 入る前に描画の連鎖の完了を待つ = 同時に成り立たないことは、その待ちが保証する)。
		if (!t_isRenderChainThread)
		{
			ZEN_ASSERT_MSG(g_syncWindowDepth == 0, u8"同期点(SyncWindow)の中で描画の freeze を開始した");
			ZEN_ASSERT_MSG(g_barrierDepth == 0, u8"バリア(描画側の所有物の寿命操作)の中で描画の freeze を開始した");
		}
		g_freezeDepth.fetch_add(1, std::memory_order_relaxed);
	}

	void RenderSceneWriteGate::EndFreeze() noexcept
	{
		const int32_t depth{ g_freezeDepth.fetch_sub(1, std::memory_order_relaxed) };
		ZEN_ASSERT_MSG(depth > 0, u8"EndFreeze が BeginFreeze と対になっていない");
	}

	void RenderSceneWriteGate::BeginSyncWindow() noexcept
	{
		if (g_syncWindowDepth == 0 && g_barrierDepth == 0)
		{
			WaitForRenderChain(); // 重ねるモード: 描画の連鎖が手持ちのフレームを終えてから窓を開く
		}
		ZEN_ASSERT_MSG(!IsFrozen(), u8"描画がシーンを読んでいる間に同期点(SyncWindow)を開いた");
		++g_syncWindowDepth;
	}

	void RenderSceneWriteGate::EndSyncWindow() noexcept
	{
		ZEN_ASSERT_MSG(g_syncWindowDepth > 0, u8"EndSyncWindow が BeginSyncWindow と対になっていない");
		--g_syncWindowDepth;
	}

	void RenderSceneWriteGate::BeginBarrier() noexcept
	{
		// 描画の連鎖が別のスレッドで走っているなら、ここで「手持ちのフレームの完了」を待つ(単一スレッドでは待つ物が無い)。
		if (g_syncWindowDepth == 0 && g_barrierDepth == 0)
		{
			WaitForRenderChain();
		}
		ZEN_ASSERT_MSG(!IsFrozen(), u8"描画がシーンを読んでいる間にバリア(描画側の所有物の寿命操作)へ入った");
		++g_barrierDepth;
	}

	void RenderSceneWriteGate::EndBarrier() noexcept
	{
		ZEN_ASSERT_MSG(g_barrierDepth > 0, u8"EndBarrier が BeginBarrier と対になっていない");
		--g_barrierDepth;
	}

	bool RenderSceneWriteGate::IsInBarrier() noexcept
	{
		return g_barrierDepth > 0;
	}

	bool RenderSceneWriteGate::IsFrozen() noexcept
	{
		return g_freezeDepth.load(std::memory_order_relaxed) > 0;
	}

	bool RenderSceneWriteGate::IsInSyncWindow() noexcept
	{
		return g_syncWindowDepth > 0;
	}

	void RenderSceneWriteGate::NoteWrite(const char8_t* site) noexcept
	{
		if (t_isRenderChainThread)
		{
			return; // 描画の連鎖からの呼び出し = 描画側の仕事(このゲートの対象外)
		}
		ZEN_ASSERT_MSG(!IsFrozen(),
			u8"描画がシーンを読んでいる間(グラフ構築〜Execute)にゲーム側から描画シーンへ書き込んだ(freeze 契約違反): {Site}",
			site);
		if (g_barrierDepth > 0)
		{
			return;
		}
		if (g_syncWindowDepth > 0)
		{
			CountInWindow(site);
			return;
		}
		CountOutOfWindow(site);
	}

	void RenderSceneWriteGate::NoteSharedServiceUse(const char8_t* site) noexcept
	{
		if (t_isRenderChainThread || IsFrozen() || g_barrierDepth > 0)
		{
			return; // 描画側の利用 / バリアの中 = 契約どおり
		}
		if (g_syncWindowDepth > 0)
		{
			CountInWindow(site); // 今の契約では正しいが、待たない形(§7-7)ではゲーム側が触れない所
			return;
		}
		CountOutOfWindow(site);
	}

	void RenderSceneWriteGate::NoteRenderSideAccess(const char8_t* site) noexcept
	{
		if (t_isRenderChainThread || g_barrierDepth > 0)
		{
			return;
		}
		if (g_syncWindowDepth > 0)
		{
			CountInWindow(site);
			return;
		}
		CountOutOfWindow(site);
	}

	void RenderSceneWriteGate::NoteRenderWorkOnGameThread(const char8_t* site) noexcept
	{
		if (t_isRenderChainThread || g_renderChainWaiter == nullptr || g_barrierDepth > 0)
		{
			return; // 描画の連鎖自身 / 描画の連鎖が無い(単一スレッド)/ バリア
		}
		if (g_syncWindowDepth > 0)
		{
			CountInWindow(site);
			return;
		}
		CountOutOfWindow(site);
	}

	void RenderSceneWriteGate::SetInWindowCounting(const bool enabled) noexcept
	{
		g_countInWindow = enabled;
	}

	void RenderSceneWriteGate::CountOutOfWindow(const char8_t* site) noexcept
	{
		CountSite(g_sites, g_siteCount, kMaxSites, site);
	}

	void RenderSceneWriteGate::CountInWindow(const char8_t* site) noexcept
	{
		if (g_countInWindow)
		{
			CountSite(g_windowSites, g_windowSiteCount, kMaxWindowSites, site);
		}
	}

	size_t RenderSceneWriteGate::ConsumeOutOfWindowWrites(SiteCount* out, const size_t capacity) noexcept
	{
		return ConsumeSites(g_sites, g_siteCount, out, capacity);
	}

	size_t RenderSceneWriteGate::ConsumeInWindowAccesses(SiteCount* out, const size_t capacity) noexcept
	{
		return ConsumeSites(g_windowSites, g_windowSiteCount, out, capacity);
	}
}
