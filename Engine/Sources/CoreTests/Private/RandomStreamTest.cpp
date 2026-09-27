#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <ZnCore/Math/RandomStream.h>
#include <array>
#include <cstdint>

// Docs/Design/Random.md。golden は C# 側(ZenManaged/SelfTest/RandomProbeScript.cs)と同じ値を持つ:
// 変えるときは両方を同時に更新する(言語境界の契約)。
namespace
{
	using zen::RandomStream;

	// PCG32 公式デモ(seed 42 / stream 54)の先頭 6 個。
	TEST(RandomStreamTest, MatchesPcg32Reference)
	{
		RandomStream rng{ 42, 54 };
		const std::array<uint32_t, 6> expected{ 0xa15c02b7u, 0x7b47f409u, 0xba1d3330u, 0x83d2f293u, 0xbfa4784bu, 0xcbed606eu };
		for (const uint32_t value : expected)
		{
			EXPECT_EQ(rng.NextU32(), value);
		}
		EXPECT_EQ(rng.DrawCount(), 6u);
	}

	TEST(RandomStreamTest, GoldenIntFloatDouble)
	{
		{
			RandomStream rng{ 42, 0 };
			const std::array<int32_t, 8> expected{ 1, 7, 5, 2, 9, 6, 7, 0 };
			for (const int32_t value : expected) { EXPECT_EQ(rng.NextInt(10), value); }
		}
		{
			RandomStream rng{ 42, 0 };
			const std::array<int32_t, 4> expected{ 131, 755, 583, 210 };
			for (const int32_t value : expected) { EXPECT_EQ(rng.NextInt(1000), value); }
		}
		{
			RandomStream rng{ 42, 0 };
			const std::array<float, 4> expected{ 0.13170373439788818f, 0.7553552985191345f, 0.583139955997467f, 0.21037685871124268f };
			for (const float value : expected) { EXPECT_EQ(rng.NextFloat(), value); }
		}
		{
			RandomStream rng{ 42, 0 };
			EXPECT_EQ(rng.NextDouble(), 0.13170343008071406);
			EXPECT_EQ(rng.NextDouble(), 0.5831399010149468);
		}
		{
			RandomStream rng{ 42, 0 };
			EXPECT_EQ(rng.NextU64(), 0x21b756eec15ef750ull);
			EXPECT_EQ(rng.NextU64(), 0x9548a9bd35db428dull);
		}
		{
			RandomStream rng{ 42, 0 };
			EXPECT_EQ(rng.NextInt(0x7FFFFFFF), 282831734);
			EXPECT_EQ(rng.NextInt(-5), 0);
			EXPECT_EQ(rng.NextInt(3, 3), 3);
			EXPECT_EQ(rng.DrawCount(), 1u); // 空区間は引かない
		}
	}

	TEST(RandomStreamTest, GoldenDerive)
	{
		{
			const RandomStream parent{ 42, 0 };
			RandomStream child{ parent.Derive(zen::StringView{ u8"weapon.spread" }) };
			EXPECT_EQ(child.Seed(), 0x0a8a1d6764a07f01ull);
			EXPECT_EQ(child.Increment(), 0x1b1760e3cb16c4e7ull);
			EXPECT_EQ(child.NextU32(), 0x3391fddfu);
			EXPECT_EQ(child.NextU32(), 0x9ad9e255u);
			EXPECT_EQ(child.NextU32(), 0x7f7feedeu);
		}
		{
			RandomStream child{ RandomStream{ 42, 0 }.Derive(uint64_t{ 7 }) };
			EXPECT_EQ(child.Seed(), 0xcfbab58f94c40397ull);
			EXPECT_EQ(child.Increment(), 0x596b42da3b7f3181ull);
			EXPECT_EQ(child.NextU32(), 0x8383875cu);
			EXPECT_EQ(child.NextU32(), 0x2f2963bcu);
			EXPECT_EQ(child.NextU32(), 0xebca7a48u);
		}
		{
			// seed が違えば同名の子も違う(increment だけでなく seed も混ざる)。
			RandomStream other{ RandomStream{ 43, 0 }.Derive(zen::StringView{ u8"weapon.spread" }) };
			EXPECT_EQ(other.NextU32(), 0x8ab5612bu);
		}
	}

	TEST(RandomStreamTest, DeriveIsIndependentOfParentPosition)
	{
		RandomStream a{ 42, 0 };
		RandomStream b{ 42, 0 };
		for (int i = 0; i < 17; ++i) { (void)b.NextU32(); }
		EXPECT_EQ(a.Derive(zen::StringView{ u8"x" }), b.Derive(zen::StringView{ u8"x" }));
		EXPECT_NE(a.Derive(zen::StringView{ u8"x" }), a.Derive(zen::StringView{ u8"y" }));
		EXPECT_NE(a.Derive(uint64_t{ 1 }), a.Derive(uint64_t{ 2 }));
		EXPECT_NE(a.Derive(uint64_t{ 5 }), a.Derive(zen::StringView{ u8"5" }));
	}

	TEST(RandomStreamTest, AdvanceEqualsRepeatedDraws)
	{
		RandomStream jumped{ 42, 0 };
		jumped.Advance(1000);
		RandomStream walked{ 42, 0 };
		for (int i = 0; i < 1000; ++i) { (void)walked.NextU32(); }
		EXPECT_EQ(jumped, walked);
		EXPECT_EQ(jumped.DrawCount(), 1000u);
		EXPECT_EQ(jumped.NextU32(), 0x8583b158u);
		EXPECT_EQ(walked.NextU32(), 0x8583b158u);
	}

	TEST(RandomStreamTest, StateRoundTrip)
	{
		RandomStream rng{ 7, 3 };
		for (int i = 0; i < 5; ++i) { (void)rng.NextU32(); }
		const RandomStream::State saved{ rng.GetState() };
		const uint32_t next{ rng.NextU32() };
		RandomStream restored{};
		restored.SetState(saved);
		EXPECT_EQ(restored, rng == restored ? rng : restored);
		EXPECT_EQ(restored.NextU32(), next);
		EXPECT_EQ(restored.DrawCount(), 6u);
	}

	TEST(RandomStreamTest, BoundedIntIsUniform)
	{
		RandomStream rng{ 12345, 0 };
		constexpr int kBuckets{ 7 };
		constexpr int kSamples{ 70000 };
		std::array<int, kBuckets> counts{};
		for (int i = 0; i < kSamples; ++i)
		{
			const int32_t v{ rng.NextInt(kBuckets) };
			ASSERT_GE(v, 0);
			ASSERT_LT(v, kBuckets);
			counts[static_cast<size_t>(v)]++;
		}
		// χ²(自由度 6)。上側 0.1% 点 = 22.46。
		double chi{ 0.0 };
		const double expected{ static_cast<double>(kSamples) / kBuckets };
		for (const int c : counts)
		{
			const double d{ c - expected };
			chi += d * d / expected;
		}
		EXPECT_LT(chi, 22.46);
	}

	TEST(RandomStreamTest, FloatAndVectorRanges)
	{
		RandomStream rng{ 99, 1 };
		for (int i = 0; i < 1000; ++i)
		{
			const float f{ rng.NextFloat() };
			EXPECT_GE(f, 0.0f);
			EXPECT_LT(f, 1.0f);
			const float r{ rng.NextFloat(-2.0f, 3.0f) };
			EXPECT_GE(r, -2.0f);
			EXPECT_LT(r, 3.0f);
			const zen::Vector2f c{ rng.NextInsideUnitCircle() };
			EXPECT_LE(c.GetX() * c.GetX() + c.GetY() * c.GetY(), 1.0f);
			const zen::Vector3f s{ rng.NextInsideUnitSphere() };
			EXPECT_LE(s.LengthSquared(), 1.0f);
			EXPECT_NEAR(rng.NextUnitVector().LengthSquared(), 1.0f, 1e-5f);
			const zen::Vector3f axis{ 0.0f, 0.0f, 1.0f };
			const zen::Vector3f cone{ rng.NextCone(axis, 0.5f) };
			EXPECT_NEAR(cone.LengthSquared(), 1.0f, 1e-5f);
			EXPECT_GE(zen::Vector3f::Dot(cone, axis), zen::Math::Cos(0.5f) - 1e-5f);
			const zen::Quaternion q{ rng.NextRotation() };
			EXPECT_NEAR(q.GetX() * q.GetX() + q.GetY() * q.GetY() + q.GetZ() * q.GetZ() + q.GetW() * q.GetW(), 1.0f, 1e-5f);
		}
	}

	TEST(RandomStreamTest, ShuffleIsPermutation)
	{
		std::array<int, 10> items{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9 };
		RandomStream rng{ 5, 0 };
		rng.Shuffle(zen::Span<int>{ items });
		EXPECT_EQ(rng.DrawCount(), 9u);
		std::array<bool, 10> seen{};
		for (const int v : items)
		{
			ASSERT_GE(v, 0);
			ASSERT_LT(v, 10);
			EXPECT_FALSE(seen[static_cast<size_t>(v)]);
			seen[static_cast<size_t>(v)] = true;
		}
	}

	TEST(RandomStreamTest, EntropyVaries)
	{
		const uint64_t a{ zen::Random::Entropy64() };
		const uint64_t b{ zen::Random::Entropy64() };
		EXPECT_NE(a, b);
		EXPECT_NE(RandomStream::FromEntropy(), RandomStream::FromEntropy());
	}
}
