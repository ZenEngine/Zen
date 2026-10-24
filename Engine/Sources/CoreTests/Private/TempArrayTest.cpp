#include <ZnCore/Memory/FrameTempAllocator.h>
#include <cstddef>
#include <gtest/gtest.h>

#include <ZnCore/Containers/TempArray.h>

namespace
{
	struct TempTracked final
	{
		inline static int liveCount{ 0 };
		int value{ 0 };

		explicit TempTracked(const int inValue = 0)
			: value{ inValue }
		{
			++liveCount;
		}

		TempTracked(const TempTracked& other)
			: value{ other.value }
		{
			++liveCount;
		}

		TempTracked(TempTracked&& other) noexcept
			: value{ other.value }
		{
			other.value = -1;
			++liveCount;
		}

		TempTracked& operator=(const TempTracked&) = default;
		TempTracked& operator=(TempTracked&&) noexcept = default;
		~TempTracked() { --liveCount; }
	};

	TEST(TempArrayTest, GrowsContiguouslyAndPreservesValues)
	{
		zen::FrameTempAllocator::Reset();
		zen::TempArray<int> values{};

		for (int value{ 0 }; value < 100; ++value)
		{
			EXPECT_EQ(values.Add(value), static_cast<size_t>(value));
		}

		ASSERT_EQ(values.Num(), 100u);
		for (int value{ 0 }; value < 100; ++value)
		{
			EXPECT_EQ(values[static_cast<size_t>(value)], value);
		}
		EXPECT_GT(zen::FrameTempAllocator::GetUsedBytes(), values.Num() * sizeof(int));
	}

	TEST(TempArrayTest, DestroysNonTrivialElementsBeforeFrameReset)
	{
		zen::FrameTempAllocator::Reset();
		TempTracked::liveCount = 0;
		{
			zen::TempArray<TempTracked> values{};
			for (int value{ 0 }; value < 32; ++value)
			{
				values.Emplace(value);
			}
			EXPECT_EQ(TempTracked::liveCount, 32);
			EXPECT_EQ(values.Front().value, 0);
			EXPECT_EQ(values.Back().value, 31);
		}
		EXPECT_EQ(TempTracked::liveCount, 0);

		zen::FrameTempAllocator::Reset();
		EXPECT_EQ(zen::FrameTempAllocator::GetUsedBytes(), 0u);
	}
}
