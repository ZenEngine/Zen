#include <cstdint>
#include <cstddef>
#include <gtest/gtest.h>

#include <ZnCore/Misc/StringId.h>

#include <array>
#include <barrier>
#include <thread>

namespace
{
	TEST(StringIdTest, XxHash32MatchesKnownEmptyStringValue)
	{
		EXPECT_EQ(zen::StringId::CalculateHash32(u8""), 0x02CC5D05u);
	}

	TEST(StringIdTest, HashIsCaseInsensitive)
	{
		EXPECT_EQ(
			zen::StringId::CalculateHash32(u8"Player.Health"),
			zen::StringId::CalculateHash32(u8"player.health"));
	}

	TEST(StringIdTest, DefaultInvalidIdIsSafeToInspect)
	{
		const zen::StringId id{};

		EXPECT_FALSE(id.IsValid());
		EXPECT_TRUE(id.IsNone());
		EXPECT_EQ(id.GetValue(), zen::StringId::InvalidValue);
		EXPECT_EQ(id.GetSlotIndex(), zen::StringId::MaxSlotsPerBucket);
		EXPECT_EQ(id.GetHash(), 0u);
		EXPECT_EQ(id.ToString(), u8"");
		EXPECT_EQ(id.ToComparisonString(), u8"");
	}

	TEST(StringIdTest, SameTextWithDifferentCaseReturnsSameIdentifier)
	{
		const zen::StringId first{ u8"Player.Health" };
		const zen::StringId second{ u8"player.health" };

		EXPECT_TRUE(first.IsValid());
		EXPECT_EQ(first, second);
		EXPECT_EQ(first.GetValue(), second.GetValue());
		EXPECT_EQ(first.GetHash(), zen::StringId::CalculateHash32(u8"player.health"));
		EXPECT_EQ(first.ToString(), u8"Player.Health");
		EXPECT_EQ(second.ToString(), u8"Player.Health");
		EXPECT_EQ(first.ToComparisonString(), u8"player.health");
	}

	TEST(StringIdTest, DifferentTextReturnsDifferentIdentifier)
	{
		const zen::StringId first{ u8"Player.Health" };
		const zen::StringId second{ u8"Player.Mana" };

		EXPECT_TRUE(first.IsValid());
		EXPECT_TRUE(second.IsValid());
		EXPECT_NE(first, second);
		EXPECT_NE(first.GetValue(), second.GetValue());
		EXPECT_EQ(second.ToString(), u8"Player.Mana");
	}

	TEST(StringIdTest, PackedValueSplitsBucketAndSlot)
	{
		const zen::StringId id{ u8"Render.Target.Albedo" };
		const uint32_t hash{ zen::StringId::CalculateHash32(u8"Render.Target.Albedo") };

		EXPECT_EQ(id.GetBucketIndex(), hash >> zen::StringId::SlotBits);
		EXPECT_LT(id.GetSlotIndex(), zen::StringId::MaxSlotsPerBucket);
	}

	TEST(StringIdTest, AcceptsMaxLengthName)
	{
		std::array<char8_t, zen::StringId::MaxNameLength + 1u> text{};
		text.fill(u8'a');
		text.back() = u8'\0';

		const zen::StringId id{ text.data() };

		EXPECT_TRUE(id.IsValid());
		EXPECT_EQ(id.ToString().Len(), zen::StringId::MaxNameLength);
		EXPECT_EQ(id.ToComparisonString().Len(), zen::StringId::MaxNameLength);
	}

#if ZEN_BUILD_DEBUG
	TEST(StringIdTest, HashCollisionStoresDistinctStringsInSameBucket)
	{
		const uint32_t forcedHash{ 0xABCDEF01u };
		const zen::StringId first{
			zen::StringId::FindOrAddForTesting(u8"Collision.A", forcedHash) };
		const zen::StringId second{
			zen::StringId::FindOrAddForTesting(u8"Collision.B", forcedHash) };
		const zen::StringId firstAgain{
			zen::StringId::FindOrAddForTesting(u8"Collision.A", forcedHash) };
		const zen::StringId firstDifferentCase{
			zen::StringId::FindOrAddForTesting(u8"collision.a", forcedHash) };

		EXPECT_NE(first, second);
		EXPECT_EQ(first, firstAgain);
		EXPECT_EQ(first, firstDifferentCase);
		EXPECT_EQ(first.GetHash(), forcedHash);
		EXPECT_EQ(second.GetHash(), forcedHash);
		EXPECT_EQ(first.GetBucketIndex(), second.GetBucketIndex());
		EXPECT_EQ(first.ToString(), u8"Collision.A");
		EXPECT_EQ(second.ToString(), u8"Collision.B");
		EXPECT_EQ(first.ToComparisonString(), u8"collision.a");
	}
#endif

	TEST(StringIdTest, ConcurrentCreationReusesInternedString)
	{
		constexpr size_t ThreadCount{ 8 };
		std::array<zen::StringId, ThreadCount> ids{};
		std::barrier start{ ThreadCount };
		std::array<std::thread, ThreadCount> threads{};

		for (size_t index{ 0 }; index < ThreadCount; ++index)
		{
			threads[index] = std::thread{
				[&ids, &start, index]
				{
					start.arrive_and_wait();
					ids[index] = zen::StringId{ u8"Thread.Shared.Name" };
				} };
		}

		for (std::thread& thread : threads)
		{
			thread.join();
		}

		for (size_t index{ 1 }; index < ThreadCount; ++index)
		{
			EXPECT_EQ(ids[0], ids[index]);
		}
	}
}
