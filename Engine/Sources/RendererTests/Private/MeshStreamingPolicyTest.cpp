#include <gtest/gtest.h>

#include <ZnRenderer/MeshStreamingPolicy.h>

#include <algorithm>
#include <cstdint>
#include <vector>

// メッシュのページストリーミングの方針(Docs/Design/MeshStreaming.md §6)。GPU を使わない状態機械の検査。
using namespace zen;

namespace
{
	using PageRef = MeshStreamingPolicy::PageRef;

	// 依存の表を持つテスト用メッシュ(pageDeps[p] = p の依存。前のページだけ)。
	struct TestMesh final
	{
		std::vector<uint32_t> sizes;
		std::vector<uint32_t> first;
		std::vector<uint32_t> count;
		std::vector<uint32_t> deps;

		explicit TestMesh(const std::vector<std::vector<uint32_t>>& pageDeps, const uint32_t pageSize = 1000)
		{
			for (const std::vector<uint32_t>& d : pageDeps)
			{
				sizes.push_back(pageSize);
				first.push_back(static_cast<uint32_t>(deps.size()));
				count.push_back(static_cast<uint32_t>(d.size()));
				deps.insert(deps.end(), d.begin(), d.end());
			}
		}

		[[nodiscard]] MeshStreamingPolicy::MeshDesc Desc() const
		{
			return MeshStreamingPolicy::MeshDesc{ sizes, first, count, deps };
		}
	};

	MeshStreamingPolicy::Config MakeConfig(const uint32_t slots)
	{
		MeshStreamingPolicy::Config config{};
		config.slotCount = slots;
		config.evictGraceFrames = 30;
		config.slotReuseDelayFrames = 4;
		config.wantTimeoutFrames = 8;
		config.maxLoadsInFlight = 32;
		return config;
	}

	// 1 フレーム進める: 要求 → 読み込み開始 → 読み込み完了(全部成功)→ 導入。導入したページを返す。
	std::vector<MeshStreamingPolicy::Install> Step(MeshStreamingPolicy& policy, const uint64_t frame,
		const std::vector<PageRef>& requested, const std::vector<PageRef>& used, std::vector<MeshStreamingPolicy::Eviction>* evictions = nullptr)
	{
		policy.BeginFrame(frame);
		for (const PageRef& ref : used)
		{
			policy.OnUsed(ref);
		}
		for (const PageRef& ref : requested)
		{
			policy.OnRequested(ref, 1.0f);
		}
		for (const PageRef& ref : policy.TakeLoads())
		{
			policy.OnLoaded(ref, true);
		}
		(void)policy.TakeCancelledLoads();
		std::vector<MeshStreamingPolicy::Eviction> local;
		return policy.TakeInstalls(1u << 30, evictions != nullptr ? *evictions : local);
	}
}

TEST(MeshStreamingPolicyTest, RejectsDependenciesThatPointForward)
{
	MeshStreamingPolicy policy{ MakeConfig(4) };
	const TestMesh bad{ { {}, { 2 }, {} } };
	EXPECT_EQ(policy.AddMesh(bad.Desc()), 0xFFFFFFFFu);
}

TEST(MeshStreamingPolicyTest, RequestPullsTheDependencyClosureAndInstallsCoarseFirstInOneFrame)
{
	MeshStreamingPolicy policy{ MakeConfig(8) };
	const TestMesh mesh{ { {}, { 0 }, { 1 } } }; // 2 → 1 → 0
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	const std::vector<MeshStreamingPolicy::Install> installs{ Step(policy, 1, { PageRef{ id, 2 } }, {}) };
	ASSERT_EQ(installs.size(), 3u);
	EXPECT_EQ(installs[0].page.page, 0u);
	EXPECT_EQ(installs[1].page.page, 1u);
	EXPECT_EQ(installs[2].page.page, 2u);
	for (uint32_t p = 0; p < 3; ++p)
	{
		EXPECT_TRUE(policy.IsResident(PageRef{ id, p }));
	}
	EXPECT_FALSE(policy.HasPendingWork());
}

TEST(MeshStreamingPolicyTest, NeverInstallsAPageWhoseDependencyFailed)
{
	MeshStreamingPolicy policy{ MakeConfig(8) };
	const TestMesh mesh{ { {}, { 0 } } };
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	policy.BeginFrame(1);
	policy.OnRequested(PageRef{ id, 1 }, 1.0f);
	for (const PageRef& ref : policy.TakeLoads())
	{
		policy.OnLoaded(ref, ref.page == 1); // 依存(0)の読み込みが失敗
	}
	std::vector<MeshStreamingPolicy::Eviction> evictions;
	EXPECT_TRUE(policy.TakeInstalls(1u << 30, evictions).empty());
	EXPECT_FALSE(policy.IsResident(PageRef{ id, 1 })) << "上向きに閉じていない常駐を作った";
	EXPECT_EQ(policy.GetStats().failedPages, 1u);
}

// 遮蔽されている目標ページ P(要求だけが来て使用の印は来ない)の依存 A を、P を待つ間に追い出さない。
TEST(MeshStreamingPolicyTest, WaitingTargetProtectsItsDependencyAndDoesNotChurn)
{
	MeshStreamingPolicy policy{ MakeConfig(1) }; // A しか入らない = 閉包より小さいプール
	const TestMesh mesh{ { {}, { 0 } } };        // P(1) → A(0)
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	const PageRef a{ id, 0 };
	const PageRef p{ id, 1 };
	// A だけを先に常駐させる(A 自身を要求)。
	ASSERT_EQ(Step(policy, 1, { a }, {}).size(), 1u);
	uint64_t evictionsSeen{ 0 };
	for (uint64_t frame = 2; frame < 200; ++frame)
	{
		std::vector<MeshStreamingPolicy::Eviction> evictions;
		(void)Step(policy, frame, { p }, {}, &evictions); // A は描かれない(使用の印なし)が、P を要求し続ける
		evictionsSeen += evictions.size();
		ASSERT_TRUE(policy.IsResident(a)) << "frame " << frame << ": 待っている P の依存を追い出した";
	}
	EXPECT_EQ(evictionsSeen, 0u) << "入れ替えを繰り返した";
	EXPECT_FALSE(policy.IsResident(p));
	EXPECT_EQ(policy.GetStats().loadedWaitingSlot, 1u) << "P は「不足」で待つ";
	EXPECT_FALSE(policy.HasPendingWork()) << "不足で止まったら収束扱い(永遠に待たない)";
}

TEST(MeshStreamingPolicyTest, EvictsTheLeastRecentlyUsedPageOnlyAfterGraceAndReusesTheSlotAfterDelay)
{
	MeshStreamingPolicy policy{ MakeConfig(1) };
	const TestMesh mesh{ { {}, {} } }; // 独立した 2 ページ
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	const PageRef first{ id, 0 };
	const PageRef second{ id, 1 };
	ASSERT_EQ(Step(policy, 1, { first }, {}).size(), 1u);
	// 猶予の間は使っていなくても追い出さない。
	for (uint64_t frame = 2; frame < 31; ++frame)
	{
		std::vector<MeshStreamingPolicy::Eviction> evictions;
		EXPECT_TRUE(Step(policy, frame, { second }, {}, &evictions).empty());
		EXPECT_TRUE(evictions.empty()) << "frame " << frame;
	}
	std::vector<MeshStreamingPolicy::Eviction> evictions;
	EXPECT_TRUE(Step(policy, 31, { second }, {}, &evictions).empty());
	ASSERT_EQ(evictions.size(), 1u);
	EXPECT_EQ(evictions[0].page, first);
	// 追い出したスロットは遅延(4 フレーム)まで再利用しない。
	for (uint64_t frame = 32; frame < 35; ++frame)
	{
		EXPECT_TRUE(Step(policy, frame, { second }, {}).empty()) << "frame " << frame;
	}
	const std::vector<MeshStreamingPolicy::Install> installs{ Step(policy, 35, { second }, {}) };
	ASSERT_EQ(installs.size(), 1u);
	EXPECT_EQ(installs[0].page, second);
	EXPECT_EQ(installs[0].slot, evictions[0].slot);
}

TEST(MeshStreamingPolicyTest, UsedPagesAreNeverEvictedWhateverIsRequested)
{
	MeshStreamingPolicy policy{ MakeConfig(2) };
	const TestMesh mesh{ { {}, {}, {}, {}, {} } };
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	ASSERT_EQ(Step(policy, 1, { PageRef{ id, 0 }, PageRef{ id, 1 } }, {}).size(), 2u);
	for (uint64_t frame = 2; frame < 120; ++frame)
	{
		// 使用リストは常駐ページだけ = あふれない(要求はいくらあっても使用の判断に影響しない)。
		std::vector<MeshStreamingPolicy::Eviction> evictions;
		(void)Step(policy, frame, { PageRef{ id, 2 }, PageRef{ id, 3 }, PageRef{ id, 4 } }, { PageRef{ id, 0 }, PageRef{ id, 1 } }, &evictions);
		ASSERT_TRUE(evictions.empty()) << "frame " << frame;
	}
	EXPECT_TRUE(policy.IsResident(PageRef{ id, 0 }));
	EXPECT_TRUE(policy.IsResident(PageRef{ id, 1 }));
}

TEST(MeshStreamingPolicyTest, DependedUponPagesAreNotEvicted)
{
	MeshStreamingPolicy policy{ MakeConfig(2) };
	const TestMesh mesh{ { {}, { 0 }, {} } }; // 1 → 0、2 は独立
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	ASSERT_EQ(Step(policy, 1, { PageRef{ id, 1 } }, {}).size(), 2u);
	// 1 だけ使い続ける(0 は描かれない)。2 を要求しても 0 は依存されているので追い出さない。1 は使用中。
	for (uint64_t frame = 2; frame < 100; ++frame)
	{
		std::vector<MeshStreamingPolicy::Eviction> evictions;
		(void)Step(policy, frame, { PageRef{ id, 2 } }, { PageRef{ id, 1 } }, &evictions);
		ASSERT_TRUE(evictions.empty()) << "frame " << frame;
	}
	// 1 を使わなくなると、猶予の後に 1 が追い出され、その後で 0 も追い出せるようになる。
	std::vector<PageRef> evicted;
	for (uint64_t frame = 100; frame < 200; ++frame)
	{
		std::vector<MeshStreamingPolicy::Eviction> evictions;
		(void)Step(policy, frame, { PageRef{ id, 2 } }, {}, &evictions);
		for (const MeshStreamingPolicy::Eviction& e : evictions)
		{
			evicted.push_back(e.page);
		}
	}
	ASSERT_FALSE(evicted.empty());
	EXPECT_EQ(evicted.front(), (PageRef{ id, 1 })) << "依存されているページを先に追い出した";
	EXPECT_TRUE(policy.IsResident(PageRef{ id, 2 }));
}

TEST(MeshStreamingPolicyTest, RemovedMeshReturnsSlotsAfterDelayAndIgnoresStaleLoads)
{
	MeshStreamingPolicy policy{ MakeConfig(1) };
	const TestMesh mesh{ { {} } };
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	ASSERT_EQ(Step(policy, 1, { PageRef{ id, 0 } }, {}).size(), 1u);
	policy.RemoveMesh(id);
	EXPECT_EQ(policy.GetStats().freeSlots, 0u) << "外したメッシュのスロットを遅延前に配った";
	const uint32_t other{ policy.AddMesh(mesh.Desc()) };
	policy.OnLoaded(PageRef{ other, 0 }, true); // 読み込み中でないページの結果は無視される
	EXPECT_FALSE(policy.IsLoaded(PageRef{ other, 0 }));
	for (uint64_t frame = 2; frame < 5; ++frame)
	{
		EXPECT_TRUE(Step(policy, frame, { PageRef{ other, 0 } }, {}).empty()) << "frame " << frame;
	}
	EXPECT_EQ(Step(policy, 5, { PageRef{ other, 0 } }, {}).size(), 1u);
}

TEST(MeshStreamingPolicyTest, RequestsThatStopAreCancelled)
{
	MeshStreamingPolicy policy{ MakeConfig(4) };
	const TestMesh mesh{ { {} } };
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	policy.BeginFrame(1);
	policy.OnRequested(PageRef{ id, 0 }, 1.0f);
	ASSERT_EQ(policy.TakeLoads().size(), 1u);
	EXPECT_TRUE(policy.HasPendingWork());
	// 要求が途絶えたまま猶予(8 フレーム)を過ぎると、読み込み中の要求は取り消される。
	policy.BeginFrame(20);
	const std::vector<PageRef> cancelled{ policy.TakeCancelledLoads() };
	ASSERT_EQ(cancelled.size(), 1u);
	EXPECT_EQ(policy.GetStats().loading, 0u);
	EXPECT_FALSE(policy.HasPendingWork());
}

// 待っているページの依存は、要求の再受信が無くても(猶予が待ちの有効期間より短い設定でも)追い出さない。
// 要求が途絶えて待ちが取り消された後は、通常の猶予で扱う。
TEST(MeshStreamingPolicyTest, PendingPageProtectsItsDependenciesWithoutReReceivingTheRequest)
{
	MeshStreamingPolicy::Config config{ MakeConfig(2) };
	config.evictGraceFrames = 2;   // 待ちの有効期間(8)より短い = 使用時刻の更新だけでは守れない設定
	config.wantTimeoutFrames = 8;
	MeshStreamingPolicy policy{ config };
	const TestMesh mesh{ { {}, { 0 }, {}, {} } }; // P(1) → A(0)。2, 3 は独立
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	const PageRef a{ id, 0 };
	const PageRef p{ id, 1 };
	// フレーム 1: P を 1 回だけ要求 → A と P を読む。スロット 2 のうち A を入れ、2 を入れてスロットを埋め、P は待たせる。
	policy.BeginFrame(1);
	policy.OnRequested(PageRef{ id, 2 }, 5.0f); // 2 を先に(優先度が高い)
	policy.OnRequested(p, 1.0f);
	std::vector<PageRef> loads{ policy.TakeLoads() };
	for (const PageRef& ref : loads)
	{
		if (ref.page != 1)
		{
			policy.OnLoaded(ref, true); // P の読み込みはまだ終わらない(読み込み中のまま)
		}
	}
	std::vector<MeshStreamingPolicy::Eviction> evictions;
	(void)policy.TakeInstalls(1u << 30, evictions);
	ASSERT_TRUE(policy.IsResident(a));
	ASSERT_TRUE(policy.IsResident(PageRef{ id, 2 }));
	// フレーム 2..8: P の要求は来ない(あふれ)。3 を要求し続けてスロットを取り合わせる。A は猶予(2)を過ぎても追い出されない。
	for (uint64_t frame = 2; frame <= 8; ++frame)
	{
		policy.BeginFrame(frame);
		policy.OnRequested(PageRef{ id, 3 }, 1.0f);
		for (const PageRef& ref : policy.TakeLoads())
		{
			policy.OnLoaded(ref, true);
		}
		evictions.clear();
		(void)policy.TakeInstalls(1u << 30, evictions);
		for (const MeshStreamingPolicy::Eviction& e : evictions)
		{
			EXPECT_NE(e.page, a) << "frame " << frame << ": 待っている P の依存 A を追い出した";
		}
		ASSERT_TRUE(policy.IsResident(a)) << "frame " << frame;
	}
	// 待ちの有効期間を過ぎると P は取り消され、A は通常の扱い(以後は追い出されうる)。
	policy.BeginFrame(20);
	const std::vector<PageRef> cancelled{ policy.TakeCancelledLoads() };
	EXPECT_NE(std::find(cancelled.begin(), cancelled.end(), p), cancelled.end());
}

TEST(MeshStreamingPolicyTest, LostFeedbackCountsAsUseForEveryResidentPage)
{
	MeshStreamingPolicy policy{ MakeConfig(1) };
	const TestMesh mesh{ { {}, {} } };
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	ASSERT_EQ(Step(policy, 1, { PageRef{ id, 0 } }, {}).size(), 1u);
	policy.BeginFrame(50);
	policy.OnFeedbackLost(); // 読み戻しが欠けた = 使っていたかもしれない
	EXPECT_EQ(policy.LastUsedFrame(PageRef{ id, 0 }), 50u);
	std::vector<MeshStreamingPolicy::Eviction> evictions;
	(void)Step(policy, 51, { PageRef{ id, 1 } }, {}, &evictions);
	EXPECT_TRUE(evictions.empty()) << "欠けた読み戻しを「使っていない」と読んで追い出した";
}

// 再利用待ちのスロットは空きを待つページに回る: 1 件の導入のために、遅延の間に別のページを追い出し続けない。
TEST(MeshStreamingPolicyTest, OneWaitingPageEvictsOnlyOncePerSlotDelay)
{
	MeshStreamingPolicy policy{ MakeConfig(3) };
	const TestMesh mesh{ { {}, {}, {}, {} } }; // 独立した 4 ページ
	const uint32_t id{ policy.AddMesh(mesh.Desc()) };
	ASSERT_EQ(Step(policy, 1, { PageRef{ id, 0 }, PageRef{ id, 1 }, PageRef{ id, 2 } }, {}).size(), 3u);
	uint64_t evictions{ 0 };
	bool installed{ false };
	for (uint64_t frame = 40; frame < 60 && !installed; ++frame)
	{
		std::vector<MeshStreamingPolicy::Eviction> evicted;
		installed = !Step(policy, frame, { PageRef{ id, 3 } }, {}, &evicted).empty();
		evictions += evicted.size();
	}
	EXPECT_TRUE(installed);
	EXPECT_EQ(evictions, 1u) << "1 件の導入のために複数のページを追い出した";
}
