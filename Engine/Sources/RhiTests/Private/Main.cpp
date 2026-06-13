#include <gtest/gtest.h>

// RhiTestsのエントリポイント(gtest_main.ccは使わず自前で持つ)。
int main(int argc, char** argv)
{
	::testing::InitGoogleTest(&argc, argv);
	return RUN_ALL_TESTS();
}
