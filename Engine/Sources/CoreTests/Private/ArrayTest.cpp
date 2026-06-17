#include <gtest/gtest.h>

#include <ZnCore/Containers/Array.h>

#include <string>
#include <utility>

namespace
{
	using zen::TArray;

	// 生存インスタンス数を数え、構築/破棄の釣り合い(リーク・二重破棄)を検出する型。
	struct Tracked final
	{
		inline static int s_liveCount{ 0 };
		int value{ 0 };

		Tracked() { ++s_liveCount; }
		explicit Tracked(int v) : value{ v } { ++s_liveCount; }
		Tracked(const Tracked& o) : value{ o.value } { ++s_liveCount; }
		Tracked(Tracked&& o) noexcept : value{ o.value } { o.value = -1; ++s_liveCount; }
		Tracked& operator=(const Tracked&) = default;
		Tracked& operator=(Tracked&&) noexcept = default;
		~Tracked() { --s_liveCount; }
		bool operator==(const Tracked& o) const { return value == o.value; }
	};

	TEST(ArrayTest, DefaultIsEmpty)
	{
		TArray<int> a{};
		EXPECT_TRUE(a.IsEmpty());
		EXPECT_EQ(a.Num(), 0u);
		EXPECT_EQ(a.Capacity(), 0u);
	}

	TEST(ArrayTest, AddReturnsIndexAndGrows)
	{
		TArray<int> a{};
		EXPECT_EQ(a.Add(10), 0u);
		EXPECT_EQ(a.Add(20), 1u);
		EXPECT_EQ(a.Add(30), 2u);
		EXPECT_EQ(a.Num(), 3u);
		EXPECT_GE(a.Capacity(), 3u);
		EXPECT_EQ(a[0], 10);
		EXPECT_EQ(a[2], 30);
		EXPECT_EQ(a.Back(), 30);
		EXPECT_EQ(a.Front(), 10);
	}

	TEST(ArrayTest, EmplaceConstructsInPlace)
	{
		TArray<std::string> a{};
		std::string& ref{ a.Emplace(3, 'x') };
		EXPECT_EQ(ref, "xxx");
		EXPECT_EQ(a[0], "xxx");
		EXPECT_EQ(a.Num(), 1u);
	}

	TEST(ArrayTest, AddUninitializedSingleReturnsIndexAndExpandsForAssignment)
	{
		TArray<int> a{ 10, 20 };
		const TArray<int>::SizeType index{ a.AddUninitialized() };

		EXPECT_EQ(index, 2u);
		EXPECT_EQ(a.Num(), 3u);
		EXPECT_GE(a.Capacity(), 3u);

		a[index] = 30;
		EXPECT_TRUE((a == TArray<int>{ 10, 20, 30 }));
	}

	TEST(ArrayTest, AddUninitializedCountReturnsFirstIndexAndHandlesZero)
	{
		TArray<int> a{ 7 };

		EXPECT_EQ(a.AddUninitialized(0), 1u);
		EXPECT_EQ(a.Num(), 1u);

		const TArray<int>::SizeType firstIndex{ a.AddUninitialized(3) };
		EXPECT_EQ(firstIndex, 1u);
		EXPECT_EQ(a.Num(), 4u);
		EXPECT_GE(a.Capacity(), 4u);

		a[firstIndex] = 8;
		a[firstIndex + 1] = 9;
		a[firstIndex + 2] = 10;
		EXPECT_TRUE((a == TArray<int>{ 7, 8, 9, 10 }));
	}

	TEST(ArrayTest, AddUninitializedAllowsNonTrivialWhenCallerConstructsSlots)
	{
		Tracked::s_liveCount = 0;
		{
			TArray<Tracked> a{};
			a.Reserve(2);

			const TArray<Tracked>::SizeType firstIndex{ a.AddUninitialized(2) };
			EXPECT_EQ(firstIndex, 0u);
			EXPECT_EQ(a.Num(), 2u);
			EXPECT_EQ(Tracked::s_liveCount, 0);

			::new (static_cast<void*>(a.GetData() + firstIndex)) Tracked{ 11 };
			::new (static_cast<void*>(a.GetData() + firstIndex + 1)) Tracked{ 12 };

			EXPECT_EQ(Tracked::s_liveCount, 2);
			EXPECT_EQ(a[0].value, 11);
			EXPECT_EQ(a[1].value, 12);

			a.Reset();
			EXPECT_EQ(Tracked::s_liveCount, 0);
		}
		EXPECT_EQ(Tracked::s_liveCount, 0);
	}

	TEST(ArrayTest, AddUniqueReturnsExistingIndexOrAppendsRvalue)
	{
		TArray<int> a{ 1, 2 };

		int duplicate{ 2 };
		EXPECT_EQ(a.AddUnique(std::move(duplicate)), 1u);
		EXPECT_TRUE((a == TArray<int>{ 1, 2 }));

		int newValue{ 3 };
		EXPECT_EQ(a.AddUnique(std::move(newValue)), 2u);
		EXPECT_TRUE((a == TArray<int>{ 1, 2, 3 }));
	}

	TEST(ArrayTest, SwapRemoveIsO1AndBreaksOrder)
	{
		TArray<int> a{ 0, 1, 2, 3, 4 };
		// index1(=1)をSwapRemove → 末尾4が穴へ。順序: 0,4,2,3
		a.SwapRemove(1);
		EXPECT_EQ(a.Num(), 4u);
		EXPECT_EQ(a[0], 0);
		EXPECT_EQ(a[1], 4);
		EXPECT_EQ(a[2], 2);
		EXPECT_EQ(a[3], 3);

		// 末尾をSwapRemove → 単にpop。
		a.SwapRemove(a.Num() - 1);
		EXPECT_EQ(a.Num(), 3u);
		EXPECT_EQ(a.Back(), 2);
	}

	TEST(ArrayTest, RemoveAtPreservesOrder)
	{
		TArray<int> a{ 0, 1, 2, 3, 4 };
		a.RemoveAt(1); // 0,2,3,4
		EXPECT_EQ(a.Num(), 4u);
		EXPECT_EQ(a[0], 0);
		EXPECT_EQ(a[1], 2);
		EXPECT_EQ(a[2], 3);
		EXPECT_EQ(a[3], 4);
	}

	TEST(ArrayTest, InsertShiftsRight)
	{
		TArray<int> a{ 0, 1, 3 };
		a.Insert(2, 2); // 0,1,2,3
		EXPECT_EQ(a.Num(), 4u);
		EXPECT_EQ(a[2], 2);
		EXPECT_EQ(a[3], 3);
		a.Insert(a.Num(), 4); // 末尾挿入
		EXPECT_EQ(a.Back(), 4);
	}

	TEST(ArrayTest, PopReturnsLast)
	{
		TArray<int> a{ 1, 2, 3 };
		EXPECT_EQ(a.Pop(), 3);
		EXPECT_EQ(a.Num(), 2u);
		EXPECT_EQ(a.Back(), 2);
	}

	TEST(ArrayTest, ResizeGrowsAndShrinks)
	{
		TArray<int> a{ 1, 2, 3 };
		a.Resize(5);
		EXPECT_EQ(a.Num(), 5u);
		EXPECT_EQ(a[3], 0); // デフォルト構築
		a.Resize(1);
		EXPECT_EQ(a.Num(), 1u);
		EXPECT_EQ(a[0], 1);
	}

	TEST(ArrayTest, FindAndContains)
	{
		TArray<int> a{ 5, 6, 7 };
		EXPECT_EQ(a.IndexOf(6), 1u);
		EXPECT_EQ(a.IndexOf(99), TArray<int>::npos);
		EXPECT_TRUE(a.Contains(7));
		EXPECT_FALSE(a.Contains(8));
	}

	TEST(ArrayTest, CopyIsDeepAndIndependent)
	{
		TArray<int> a{ 1, 2, 3 };
		TArray<int> b{ a };
		b.Add(4);
		EXPECT_EQ(a.Num(), 3u);
		EXPECT_EQ(b.Num(), 4u);
		EXPECT_TRUE((a == TArray<int>{ 1, 2, 3 }));
	}

	TEST(ArrayTest, MoveStealsAndEmptiesSource)
	{
		TArray<int> a{ 1, 2, 3 };
		TArray<int> b{ std::move(a) };
		EXPECT_EQ(b.Num(), 3u);
		EXPECT_TRUE(a.IsEmpty());
		EXPECT_EQ(a.Capacity(), 0u);
	}

	TEST(ArrayTest, RangeForIterates)
	{
		TArray<int> a{ 1, 2, 3, 4 };
		int sum{ 0 };
		for (int v : a) { sum += v; }
		EXPECT_EQ(sum, 10);
	}

	//--- 非トリビアル型: 構築/破棄の釣り合い(リーク・二重破棄が無いこと)

	TEST(ArrayTest, NonTrivialTypeBalancesConstructionAndDestruction)
	{
		Tracked::s_liveCount = 0;
		{
			TArray<Tracked> a{};
			for (int i = 0; i < 10; ++i) { a.Emplace(i); }   // 成長で再確保(ムーブ構築)が起きる
			EXPECT_EQ(Tracked::s_liveCount, 10);

			a.SwapRemove(2);  // 1個破棄
			a.RemoveAt(0);    // 1個破棄 + シフト
			EXPECT_EQ(Tracked::s_liveCount, 8);
			EXPECT_EQ(static_cast<int>(a.Num()), 8);

			TArray<Tracked> copy{ a }; // +8
			EXPECT_EQ(Tracked::s_liveCount, 16);

			a.Reset(); // -8
			EXPECT_EQ(Tracked::s_liveCount, 8);
		} // copy破棄で-8
		EXPECT_EQ(Tracked::s_liveCount, 0); // リーク・二重破棄なし
	}

	TEST(ArrayTest, ReserveDoesNotChangeElements)
	{
		TArray<Tracked> a{};
		a.Emplace(1);
		a.Emplace(2);
		Tracked::s_liveCount = 2; // 基準化(他テストの影響を受けないよう明示)
		a.Reserve(128);
		EXPECT_GE(a.Capacity(), 128u);
		EXPECT_EQ(a[0].value, 1);
		EXPECT_EQ(a[1].value, 2);
	}

	TEST(ArrayTest, AddUniqueDoesNotMoveDuplicateAndMovesInsertedValue)
	{
		Tracked::s_liveCount = 0;
		{
			TArray<Tracked> a{};
			a.Emplace(1);
			a.Emplace(2);

			Tracked duplicate{ 2 };
			EXPECT_EQ(a.AddUnique(std::move(duplicate)), 1u);
			EXPECT_EQ(a.Num(), 2u);
			EXPECT_EQ(duplicate.value, 2);

			Tracked newValue{ 3 };
			EXPECT_EQ(a.AddUnique(std::move(newValue)), 2u);
			EXPECT_EQ(a.Num(), 3u);
			EXPECT_EQ(a[2].value, 3);
			EXPECT_EQ(newValue.value, -1);
			EXPECT_EQ(Tracked::s_liveCount, 5);
		}
		EXPECT_EQ(Tracked::s_liveCount, 0);
	}

	TEST(ArrayTest, FilterByPredicate)
	{
		TArray<int> a;
		for (int i = 1; i <= 6; ++i) { a.Add(i); }

		const TArray<int> evens = a.FilterByPredicate([](int v) { return v % 2 == 0; });
		ASSERT_EQ(evens.Num(), 3u);
		EXPECT_EQ(evens[0], 2);
		EXPECT_EQ(evens[1], 4);
		EXPECT_EQ(evens[2], 6);

		const TArray<int> none = a.FilterByPredicate([](int v) { return v > 100; });
		EXPECT_TRUE(none.IsEmpty());
	}

	TEST(ArrayTest, FindByPredicate)
	{
		TArray<int> a;
		for (int i = 1; i <= 6; ++i) { a.Add(i); }

		const int* found = a.FindByPredicate([](int v) { return v > 3; });
		ASSERT_NE(found, nullptr);
		EXPECT_EQ(*found, 4);

		EXPECT_EQ(a.FindByPredicate([](int v) { return v > 100; }), nullptr);

		// 非const オーバーロードは可変ポインタを返す。
		int* mutableFound = a.FindByPredicate([](int v) { return v == 2; });
		ASSERT_NE(mutableFound, nullptr);
		*mutableFound = 20;
		EXPECT_EQ(a[1], 20);
	}
}
