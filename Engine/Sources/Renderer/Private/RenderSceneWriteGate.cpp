#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnCore/AssertionMacros.h>
#include <atomic>

namespace zen
{
	namespace
	{
		// IsFrozen は記録ワーカーからも読めるよう atomic(変更はゲームスレッドのみ)。
		std::atomic<int32_t> g_freezeDepth{ 0 };
		int32_t g_syncWindowDepth{ 0 };
		int32_t g_barrierDepth{ 0 };

		// 窓外書き込みの site 別カウンタ。site はリテラルのアドレス = 種類は書き込み口の数で頭打ち。
		constexpr size_t kMaxSites{ 32 };
		RenderSceneWriteGate::SiteCount g_sites[kMaxSites]{};
		size_t g_siteCount{ 0 };
	}

	void RenderSceneWriteGate::BeginFreeze() noexcept
	{
		ZEN_ASSERT_MSG(g_syncWindowDepth == 0, u8"同期点(SyncWindow)の中で描画の freeze を開始した");
		ZEN_ASSERT_MSG(g_barrierDepth == 0, u8"バリア(描画側の所有物の寿命操作)の中で描画の freeze を開始した");
		g_freezeDepth.fetch_add(1, std::memory_order_relaxed);
	}

	void RenderSceneWriteGate::EndFreeze() noexcept
	{
		const int32_t depth{ g_freezeDepth.fetch_sub(1, std::memory_order_relaxed) };
		ZEN_ASSERT_MSG(depth > 0, u8"EndFreeze が BeginFreeze と対になっていない");
	}

	void RenderSceneWriteGate::BeginSyncWindow() noexcept
	{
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
		// 描画の連鎖をタスクにする段では、ここで「手持ちのフレームの完了」を待つ。今は同じスレッドで終わっている。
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
		ZEN_ASSERT_MSG(!IsFrozen(),
			u8"描画がシーンを読んでいる間(グラフ構築〜Execute)にゲーム側から描画シーンへ書き込んだ(freeze 契約違反): {Site}",
			site);
		if (g_syncWindowDepth > 0 || g_barrierDepth > 0)
		{
			return;
		}
		CountOutOfWindow(site);
	}

	void RenderSceneWriteGate::NoteSharedServiceUse(const char8_t* site) noexcept
	{
		if (IsFrozen() || g_syncWindowDepth > 0 || g_barrierDepth > 0)
		{
			return; // 描画側の利用 / 同期点でのゲーム側の利用 = どちらも契約どおり
		}
		CountOutOfWindow(site);
	}

	void RenderSceneWriteGate::CountOutOfWindow(const char8_t* site) noexcept
	{
		for (size_t i{ 0 }; i < g_siteCount; ++i)
		{
			if (g_sites[i].site == site)
			{
				++g_sites[i].count;
				return;
			}
		}
		if (g_siteCount < kMaxSites)
		{
			g_sites[g_siteCount++] = SiteCount{ site, 1 };
		}
	}

	size_t RenderSceneWriteGate::ConsumeOutOfWindowWrites(SiteCount* out, const size_t capacity) noexcept
	{
		size_t written{ 0 };
		for (size_t i{ 0 }; i < g_siteCount; ++i)
		{
			if (g_sites[i].count != 0 && written < capacity)
			{
				out[written++] = g_sites[i];
			}
			g_sites[i].count = 0; // site 自体は残す(アドレス登録の再探索を避ける)
		}
		return written;
	}
}
