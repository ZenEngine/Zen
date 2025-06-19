#include <gtest/gtest.h>
#include <ZnMinimalCore/Containers/InplaceVector.h>

TEST(InplaceVectorTest, DefaultConstructor) {
	zen::InplaceVector<int, 64> v;

	// サイズは0であることを確認
	EXPECT_EQ(v.Size(), 0);

	// 空であることを確認
	EXPECT_TRUE(v.IsEmpty());
}

TEST(VectorTest, ConstructFromInitializerList) {
	zen::InplaceVector<int, 4> v{ 1, 2, 3, 4, 5 };
	ASSERT_EQ(v.Size(), 5u);
	EXPECT_EQ(v[0], 1);
	EXPECT_EQ(v[1], 2);
	EXPECT_EQ(v[2], 3);
	EXPECT_EQ(v[3], 4);
	EXPECT_EQ(v[4], 5);
}