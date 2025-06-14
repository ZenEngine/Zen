#include <ZnMinimalCore/Containers/Vector.h>
#include <gtest/gtest.h>
#include <string>
#include <ranges>

class DestructorCounter {
public:
	static int destructor_count;
	DestructorCounter() = default;
	~DestructorCounter() { ++destructor_count; }
};
int DestructorCounter::destructor_count = 0;

struct OrderChecker {
	static std::vector<int> destruct_order;
	int id;
	OrderChecker(int id) : id(id) {}
	~OrderChecker() { destruct_order.push_back(id); }
};
std::vector<int> OrderChecker::destruct_order;

TEST(VectorTest, DefaultConstructor) {
	zen::TVector<int> v;

	// サイズは0であることを確認
	EXPECT_EQ(v.Size(), 0);

	// 空であることを確認
	EXPECT_TRUE(v.IsEmpty());
}

TEST(VectorTest, ConstructFromInitializerList) {
	zen::TVector<int> v{ 1, 2, 3, 4, 5 };
	ASSERT_EQ(v.Size(), 5u);
	EXPECT_EQ(v[0], 1);
	EXPECT_EQ(v[1], 2);
	EXPECT_EQ(v[2], 3);
	EXPECT_EQ(v[3], 4);
	EXPECT_EQ(v[4], 5);
}

TEST(VectorTest, EmptyInitializerList) {
	zen::TVector<int> v{};
	ASSERT_TRUE(v.IsEmpty());
	ASSERT_EQ(v.Size(), 0u);
}

TEST(VectorTest, Contains_IntElement) {
	zen::TVector<int> v = { 1, 2, 3, 4, 5 };
	EXPECT_TRUE(v.Contains(3));
	EXPECT_TRUE(v.Contains(1));
	EXPECT_TRUE(v.Contains(5));
	EXPECT_FALSE(v.Contains(0));
	EXPECT_FALSE(v.Contains(6));
}

TEST(VectorTest, Contains_StringElement) {
	zen::TVector<std::string> v = { "foo", "bar", "baz" };
	EXPECT_TRUE(v.Contains("bar"));
	EXPECT_FALSE(v.Contains("qux"));
}


TEST(VectorTest, Contains_EmptyVector) {
	zen::TVector<int> v;
	EXPECT_FALSE(v.Contains(1));
}

TEST(VectorTest, CustomType) {
	struct Point {
		int x, y;
		bool operator==(const Point& other) const { return x == other.x && y == other.y; }
	};

	zen::TVector<Point> points{ {1, 2}, {3, 4}, {5, 6} };
	ASSERT_EQ(points.Size(), 3u);
	EXPECT_EQ(points[0], (Point{ 1, 2 }));
	EXPECT_EQ(points[1], (Point{ 3, 4 }));
	EXPECT_EQ(points[2], (Point{ 5, 6 }));
}

TEST(VectorTest, Destructor) {
	DestructorCounter::destructor_count = 0;
	{
		std::vector<DestructorCounter> vec(10);
		ASSERT_EQ(DestructorCounter::destructor_count, 0);
	}
	// スコープを抜けたのでデストラクタが10回呼ばれているはず
	EXPECT_EQ(DestructorCounter::destructor_count, 10);
}


TEST(VectorTest, IteratorBeginEnd) {
	zen::TVector<int> v = { 1, 2, 3 };

	// begin()/end()で全要素を走査できるか
	auto it = v.begin();
	EXPECT_EQ(*it, 1);
	++it;
	EXPECT_EQ(*it, 2);
	++it;
	EXPECT_EQ(*it, 3);
	++it;
	EXPECT_EQ(it, v.end());
}

TEST(VectorTest, IteratorCBeginCEnd) {
	zen::TVector<int> v = { 1, 2, 3 };

	// cbegin()/cend()で全要素を走査できるか
	auto it = v.cbegin();
	EXPECT_EQ(*it, 1);
	++it;
	EXPECT_EQ(*it, 2);
	++it;
	EXPECT_EQ(*it, 3);
	++it;
	EXPECT_EQ(it, v.cend());
}

TEST(VectorTest, IteratorRBeginREnd) {
	std::vector<int> v = { 1, 2, 3 };

	// rbegin()/rend()で逆順に走査できるか
	auto rit = v.rbegin();
	EXPECT_EQ(*rit, 3);
	++rit;
	EXPECT_EQ(*rit, 2);
	++rit;
	EXPECT_EQ(*rit, 1);
	++rit;
	EXPECT_EQ(rit, v.rend());
}

TEST(VectorTest, OperatorAccess) {
	std::vector<int> v = { 1, 2, 3, 4, 5 };

	// 有効なインデックスへのアクセス
	EXPECT_EQ(v[0], 1);
	EXPECT_EQ(v[2], 3);
	EXPECT_EQ(v[4], 5);

	// 値の代入
	v[2] = 10;
	EXPECT_EQ(v[2], 10);

	// 無効なインデックスの場合の動作（未定義動作なのでテストしない）
	// EXPECT_ANY_THROW(v.at(10)); // operator[]ではなくat()なら例外
}

TEST(VectorTest, Begin) {
	std::vector<int> v = { 10, 20, 30 };

	// begin()は最初の要素を指す
	auto it = v.begin();
	ASSERT_NE(it, v.end()); // beginはendと異なる
	EXPECT_EQ(*it, 10);

	// 空vectorのbeginはendと等しい
	std::vector<int> empty_v;
	EXPECT_EQ(empty_v.begin(), empty_v.end());
}

TEST(VectorTest, End) {
	std::vector<int> v = { 10, 20, 30 };

	// end()は最後の要素の次を指す
	auto it = v.end();
	--it;
	EXPECT_EQ(*it, 30);

	// 空vectorのendはbeginと等しい
	std::vector<int> empty_v;
	EXPECT_EQ(empty_v.end(), empty_v.begin());
}

TEST(VectorTest, Size) {
	std::vector<int> v;

	// 初期状態
	EXPECT_EQ(v.size(), 0);

	// 要素を追加
	v.push_back(1);
	EXPECT_EQ(v.size(), 1);

	v.push_back(2);
	v.push_back(3);
	EXPECT_EQ(v.size(), 3);

	// clearで要素を消す
	v.clear();
	EXPECT_EQ(v.size(), 0);
}

TEST(VectorTest, Capacity) {
	std::vector<int> v;

	// 初期状態
	EXPECT_GE(v.capacity(), 0);

	// 要素を追加
	v.push_back(1);
	EXPECT_GE(v.capacity(), 1);

	v.push_back(2);
	v.push_back(3);
	EXPECT_GE(v.capacity(), 3);

	// reserveで容量を増やす
	v.reserve(100);
	EXPECT_GE(v.capacity(), 100);

	// clearしてもcapacityは減らない
	v.clear();
	EXPECT_GE(v.capacity(), 100);
}

TEST(VectorTest, Resize_IncreaseSizeWithDefaultValue) {
	std::vector<int> v{ 1, 2, 3 };
	v.resize(5); // デフォルト値0で拡張
	ASSERT_EQ(v.size(), 5);
	EXPECT_EQ(v[0], 1);
	EXPECT_EQ(v[1], 2);
	EXPECT_EQ(v[2], 3);
	EXPECT_EQ(v[3], 0);
	EXPECT_EQ(v[4], 0);
}

TEST(VectorTest, Resize_DecreaseSize) 
{
	std::vector<int> v{ 1, 2, 3, 4, 5 };
	v.resize(3);
	ASSERT_EQ(v.size(), 3);
	EXPECT_EQ(v[0], 1);
	EXPECT_EQ(v[1], 2);
	EXPECT_EQ(v[2], 3);
}

TEST(VectorTest, Resize_IncreaseSizeWithCustomValue) {
	std::vector<int> v{ 1, 2, 3 };
	v.resize(6, 9); // 9で拡張
	ASSERT_EQ(v.size(), 6);
	EXPECT_EQ(v[0], 1);
	EXPECT_EQ(v[1], 2);
	EXPECT_EQ(v[2], 3);
	EXPECT_EQ(v[3], 9);
	EXPECT_EQ(v[4], 9);
	EXPECT_EQ(v[5], 9);
}

TEST(VectorTest, Resize_NoChangeWhenResizedToSameSize) {
	std::vector<int> v{ 6, 7, 8 };
	v.resize(3);
	ASSERT_EQ(v.size(), 3);
	EXPECT_EQ(v[0], 6);
	EXPECT_EQ(v[1], 7);
	EXPECT_EQ(v[2], 8);
}

TEST(VectorTest, IsEmpty) {
	std::vector<int> v;
	EXPECT_TRUE(v.empty());

	v.push_back(1);
	EXPECT_FALSE(v.empty());

	v.clear();
	EXPECT_TRUE(v.empty());
}

TEST(VectorTest, Data) {
	std::vector<int> v = { 5, 10, 15 };

	// data()は配列の先頭要素へのポインタを返す
	int* p = v.data();
	ASSERT_NE(p, nullptr);
	EXPECT_EQ(*p, 5);

	// 配列内容の確認
	EXPECT_EQ(*(p + 1), 10);
	EXPECT_EQ(*(p + 2), 15);
}

// テストケース
TEST(VectorTest, BasicPushBackAndGrowth) {
	zen::TVector<int> v;
	EXPECT_EQ(v.Size(), 0u);
	EXPECT_TRUE(v.IsEmpty());

	// 1つ追加
	v.EmplaceBack(1);
	EXPECT_EQ(v.Size(), 1u);
	EXPECT_EQ(v.Back(), 1);

	// さらに追加
	v.EmplaceBack(2);
	v.EmplaceBack(3);
	EXPECT_EQ(v.Size(), 3u);
	EXPECT_EQ(v.Back(), 3);
	EXPECT_EQ(v.Data()[1], 2);

	// 大量追加 → 内部で再確保が発生するはず
	for (int i = 4; i <= 100; ++i) v.EmplaceBack(i);
	EXPECT_EQ(v.Size(), 100u);
	EXPECT_EQ(v.Back(), 100);
	EXPECT_EQ(v.Data()[0], 1);
}

TEST(VectorTest, Ranges_Find) {
	zen::TVector<int> tvec = { 1, 2, 3 };
	auto it = std::ranges::find(tvec, 2);
	ASSERT_NE(it, tvec.end());
	EXPECT_EQ(*it, 2);
}