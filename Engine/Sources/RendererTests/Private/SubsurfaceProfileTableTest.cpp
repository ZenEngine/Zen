#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>
#include <cstdint>
#include <vector>

// サブサーフェスのプロファイルの枠の表(純 CPU の台帳)。GPU を使わない。
// 設計: Docs/Design/SubsurfaceScattering.md §8.1(枠 0 = 既定 / 参照数 / 解放した枠の再利用は次のフレーム以降 / 枠切れは枠 0)。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] Guid MakeId(const uint64_t value)
		{
			return Guid{ value, 0x5353535353535353ull };
		}

		[[nodiscard]] SubsurfaceProfileGpu MakeProfile(const float distance)
		{
			SubsurfaceProfileGpu profile{};
			profile.diffusionDistance[0] = distance;
			return profile;
		}
	}

	TEST(SubsurfaceProfileTable, SlotZeroIsTheDefaultProfile)
	{
		SubsurfaceProfileTable table{};
		ASSERT_EQ(table.Entries().size(), static_cast<size_t>(SubsurfaceProfileTable::kCapacity));
		EXPECT_EQ(table.UsedCount(), 0u);
		EXPECT_FLOAT_EQ(table.Entries()[0].diffusionDistance[0], 0.003f) << "既定 = 肌";

		// 無効な id(プロファイル未指定のマテリアル)は枠 0。参照数は数えない。
		EXPECT_EQ(table.Acquire(Guid{}, MakeProfile(0.5f), 1), SubsurfaceProfileTable::kDefaultSlot);
		EXPECT_EQ(table.UsedCount(), 0u);
		EXPECT_FLOAT_EQ(table.Entries()[0].diffusionDistance[0], 0.003f) << "無効な id で枠 0 を上書きしない";

		// 枠 0 の中身は SetDefault で置く。同じ値なら「変わった」印は立たない。
		table.ClearDirty();
		table.SetDefault(SubsurfaceProfileGpu{});
		EXPECT_FALSE(table.IsDirty());
		table.SetDefault(MakeProfile(0.02f));
		EXPECT_TRUE(table.IsDirty());
		EXPECT_FLOAT_EQ(table.Entries()[0].diffusionDistance[0], 0.02f);
	}

	TEST(SubsurfaceProfileTable, AcquireAssignsDistinctSlotsAndCountsReferences)
	{
		SubsurfaceProfileTable table{};
		table.ClearDirty();
		const Guid a{ MakeId(1) };
		const Guid b{ MakeId(2) };

		const uint32_t slotA{ table.Acquire(a, MakeProfile(0.03f), 1) };
		const uint32_t slotB{ table.Acquire(b, MakeProfile(0.04f), 1) };
		EXPECT_NE(slotA, SubsurfaceProfileTable::kDefaultSlot);
		EXPECT_NE(slotB, SubsurfaceProfileTable::kDefaultSlot);
		EXPECT_NE(slotA, slotB);
		EXPECT_TRUE(table.IsDirty());
		EXPECT_FLOAT_EQ(table.Entries()[slotA].diffusionDistance[0], 0.03f);
		EXPECT_FLOAT_EQ(table.Entries()[slotB].diffusionDistance[0], 0.04f);

		// 同じプロファイルを使う 2 つ目の結線: 同じ枠・参照数だけ増える。中身は Acquire では変えない。
		table.ClearDirty();
		EXPECT_EQ(table.Acquire(a, MakeProfile(9.0f), 1), slotA);
		EXPECT_EQ(table.ReferenceCount(a), 2u);
		EXPECT_FALSE(table.IsDirty());
		EXPECT_FLOAT_EQ(table.Entries()[slotA].diffusionDistance[0], 0.03f);
		EXPECT_EQ(table.UsedCount(), 2u);
		EXPECT_EQ(table.FindSlot(a), slotA);
		EXPECT_EQ(table.FindSlot(MakeId(99)), SubsurfaceProfileTable::kDefaultSlot);

		// 1 つ外してもまだ生きている。2 つ外すと枠が空く。
		table.Release(a, 1);
		EXPECT_EQ(table.ReferenceCount(a), 1u);
		EXPECT_EQ(table.FindSlot(a), slotA);
		table.Release(a, 1);
		EXPECT_EQ(table.ReferenceCount(a), 0u);
		EXPECT_EQ(table.FindSlot(a), SubsurfaceProfileTable::kDefaultSlot);
		EXPECT_EQ(table.UsedCount(), 1u);
		table.Release(a, 1); // 未登録の Release は何もしない
		EXPECT_EQ(table.UsedCount(), 1u);
	}

	TEST(SubsurfaceProfileTable, UpdateRewritesOnlyWhenTheValueChanges)
	{
		SubsurfaceProfileTable table{};
		const Guid a{ MakeId(1) };
		const uint32_t slot{ table.Acquire(a, MakeProfile(0.03f), 1) };
		table.ClearDirty();

		EXPECT_TRUE(table.Update(a, MakeProfile(0.03f)));
		EXPECT_FALSE(table.IsDirty()) << "同じ値なら GPU へ転送し直さない";
		EXPECT_TRUE(table.Update(a, MakeProfile(0.05f)));
		EXPECT_TRUE(table.IsDirty());
		EXPECT_FLOAT_EQ(table.Entries()[slot].diffusionDistance[0], 0.05f);
		EXPECT_FALSE(table.Update(MakeId(2), MakeProfile(0.1f))) << "未登録";
	}

	TEST(SubsurfaceProfileTable, ReleasedSlotIsNotReusedInTheSameFrame)
	{
		// 枠を使い切った状態で、あるフレームに 1 つ解放して別のプロファイルを登録する。
		// 同じフレーム = 枠切れ(枠 0)。次のフレーム = 解放した枠を再利用できる。
		SubsurfaceProfileTable table{};
		std::vector<uint32_t> slots{};
		for (uint64_t i{ 1 }; i < SubsurfaceProfileTable::kCapacity; ++i)
		{
			slots.push_back(table.Acquire(MakeId(i), MakeProfile(static_cast<float>(i)), 10));
		}
		EXPECT_EQ(table.UsedCount(), SubsurfaceProfileTable::kCapacity - 1);
		EXPECT_EQ(table.OverflowCount(), 0u);

		const Guid released{ MakeId(7) };
		const uint32_t releasedSlot{ table.FindSlot(released) };
		table.Release(released, 10);
		// 解放しても、そのフレームの間は中身が残る(同じフレームの画素がまだこの番号を読む)。
		EXPECT_FLOAT_EQ(table.Entries()[releasedSlot].diffusionDistance[0], 7.0f);

		const Guid incoming{ MakeId(1000) };
		EXPECT_EQ(table.Acquire(incoming, MakeProfile(1000.0f), 10), SubsurfaceProfileTable::kDefaultSlot)
			<< "同じフレームに解放した枠は使わない";
		EXPECT_EQ(table.OverflowCount(), 1u);
		EXPECT_EQ(table.ReferenceCount(incoming), 0u) << "枠 0 に落ちた参照は数えない";
		EXPECT_FLOAT_EQ(table.Entries()[releasedSlot].diffusionDistance[0], 7.0f);

		EXPECT_EQ(table.Acquire(incoming, MakeProfile(1000.0f), 11), releasedSlot) << "次のフレームからは再利用する";
		EXPECT_FLOAT_EQ(table.Entries()[releasedSlot].diffusionDistance[0], 1000.0f);
		EXPECT_EQ(table.OverflowCount(), 1u);
	}

	TEST(SubsurfaceProfileTable, OverflowFallsBackToDefaultSlotWithoutCorruptingTheTable)
	{
		SubsurfaceProfileTable table{};
		for (uint64_t i{ 1 }; i < SubsurfaceProfileTable::kCapacity; ++i)
		{
			EXPECT_NE(table.Acquire(MakeId(i), MakeProfile(static_cast<float>(i)), 1), SubsurfaceProfileTable::kDefaultSlot);
		}
		// 256 個目(枠 0 を除くと 255 個で満杯)。
		EXPECT_EQ(table.Acquire(MakeId(5000), MakeProfile(5000.0f), 2), SubsurfaceProfileTable::kDefaultSlot);
		EXPECT_EQ(table.OverflowCount(), 1u);
		EXPECT_FLOAT_EQ(table.Entries()[0].diffusionDistance[0], 0.003f) << "枠切れで枠 0 の中身を上書きしない";
		// 既存の枠は無事。
		for (uint64_t i{ 1 }; i < SubsurfaceProfileTable::kCapacity; ++i)
		{
			const uint32_t slot{ table.FindSlot(MakeId(i)) };
			ASSERT_NE(slot, SubsurfaceProfileTable::kDefaultSlot);
			EXPECT_FLOAT_EQ(table.Entries()[slot].diffusionDistance[0], static_cast<float>(i));
		}
		// 枠 0 に落ちた id を Release しても、他の枠の参照数を壊さない。
		table.Release(MakeId(5000), 2);
		EXPECT_EQ(table.UsedCount(), SubsurfaceProfileTable::kCapacity - 1);
	}

	TEST(SubsurfaceProfileTable, SlotNumbersFitInEightBits)
	{
		// 枠番号は G-Buffer の 8bit へそのまま書く。
		EXPECT_LE(SubsurfaceProfileTable::kCapacity, 256u);
		SubsurfaceProfileTable table{};
		for (uint64_t i{ 1 }; i < SubsurfaceProfileTable::kCapacity; ++i)
		{
			EXPECT_LE(table.Acquire(MakeId(i), SubsurfaceProfileGpu{}, 1), 255u);
		}
	}
}
