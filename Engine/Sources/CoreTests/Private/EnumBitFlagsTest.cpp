#include <gtest/gtest.h>

#include <ZnCore/Misc/EnumBitFlags.h>

#include <cstdint>

namespace
{
	enum class Flags : uint32_t
	{
		None = 0,
		A = 1 << 0,
		B = 1 << 1,
		C = 1 << 2,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(Flags)

	TEST(EnumBitFlagsTest, BitwiseOperators)
	{
		const Flags ab{ Flags::A | Flags::B };
		EXPECT_EQ(static_cast<uint32_t>(ab), 0b011u);
		EXPECT_EQ(static_cast<uint32_t>(ab & Flags::A), 0b001u);
		EXPECT_EQ(static_cast<uint32_t>(ab ^ Flags::A), 0b010u);
		EXPECT_EQ(static_cast<uint32_t>(~Flags::None) & 0b111u, 0b111u);
	}

	TEST(EnumBitFlagsTest, CompoundAssignment)
	{
		Flags f{ Flags::None };
		f |= Flags::A;
		f |= Flags::C;
		EXPECT_EQ(static_cast<uint32_t>(f), 0b101u);
		f &= Flags::C;
		EXPECT_EQ(static_cast<uint32_t>(f), 0b100u);
	}

	TEST(EnumBitFlagsTest, ContainsFlags)
	{
		const Flags abc{ Flags::A | Flags::B | Flags::C };
		EXPECT_TRUE(zen::EnumContainsFlags(abc, Flags::A));
		EXPECT_TRUE(zen::EnumContainsFlags(abc, Flags::A | Flags::C));
		EXPECT_FALSE(zen::EnumContainsFlags(Flags::A | Flags::B, Flags::C));
		// 複数ビット要求は「全部含む」ときのみtrue(間違えやすい)。
		EXPECT_FALSE(zen::EnumContainsFlags(Flags::A, Flags::A | Flags::B));
	}

	TEST(EnumBitFlagsTest, AddRemoveSet)
	{
		Flags f{ Flags::A };
		zen::EnumAddFlags(f, Flags::B);
		EXPECT_TRUE(zen::EnumContainsFlags(f, Flags::B));
		zen::EnumRemoveFlags(f, Flags::A);
		EXPECT_FALSE(zen::EnumContainsFlags(f, Flags::A));

		zen::EnumSetFlags(f, Flags::C, true);
		EXPECT_TRUE(zen::EnumContainsFlags(f, Flags::C));
		zen::EnumSetFlags(f, Flags::C, false);
		EXPECT_FALSE(zen::EnumContainsFlags(f, Flags::C));
	}
}
