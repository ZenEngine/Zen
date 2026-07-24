#include <ZnCore/Memory/FrameTempAllocator.h>
#include <gtest/gtest.h>

#include <ZnCore/Containers/TempString.h>

namespace
{
	TEST(TempStringTest, AppendsGrowsAndRemainsNullTerminated)
	{
		zen::FrameTempAllocator::Reset();
		zen::TempString value{ u8"Saved" };
		value += u8"/";
		value += u8"Logs";
		value += u8"/";
		value += u8"Frame.log";

		EXPECT_EQ(value, u8"Saved/Logs/Frame.log");
		EXPECT_EQ(value.c_str()[value.Len()], u8'\0');
		EXPECT_GT(zen::FrameTempAllocator::GetUsedBytes(), value.Len());
	}

	TEST(TempStringTest, CopiesAndConcatenatesWithinTheFrameArena)
	{
		zen::FrameTempAllocator::Reset();
		const zen::TempString base{ u8"Frame" };
		const zen::TempString copy{ base };
		const zen::TempString combined{ copy + u8"/Temp" };

		EXPECT_EQ(base, u8"Frame");
		EXPECT_EQ(copy, base);
		EXPECT_EQ(combined, u8"Frame/Temp");
		EXPECT_NE(copy.GetData(), base.GetData());
	}
}
