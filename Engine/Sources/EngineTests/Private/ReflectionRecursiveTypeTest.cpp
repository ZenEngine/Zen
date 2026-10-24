#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <gtest/gtest.h>

#include <vector>

// 型情報は「器」と「中身」の 2 段階で作る(ZEN_BEGIN_REFLECT)。構築の途中で自分の StaticTypeInfo() が再入されても
// 器がそのまま返るので、**自分自身を要素に持つ型**(木構造)や互いを含み合う型を登録できる。
// 旧実装(1 つの static を構築ラムダで初期化)は、この再入で初期化中の static を待ち続けて止まった
// = このテストプロセスが起動できていること自体が、静的登録が通った証明になる。
namespace
{
	/** 自分を要素に持つ値型(木構造)。 */
	struct TreeNode
	{
		ZEN_REFLECT_BODY_VALUE()
		int32_t value{ 0 };
		std::vector<TreeNode> children{};
	};

	ZEN_BEGIN_REFLECT_STRUCT(TreeNode)
		ZEN_REFLECT_FIELD(value)
		ZEN_REFLECT_FIELD(children)
	ZEN_END_REFLECT(TreeNode)

	/** 互いを要素に持つ 2 つの値型。 */
	struct Forest;
	struct Grove
	{
		ZEN_REFLECT_BODY_VALUE()
		int32_t id{ 0 };
		std::vector<Forest> forests{};
	};
	struct Forest
	{
		ZEN_REFLECT_BODY_VALUE()
		int32_t id{ 0 };
		std::vector<Grove> groves{};
	};

	ZEN_BEGIN_REFLECT_STRUCT(Grove)
		ZEN_REFLECT_FIELD(id)
		ZEN_REFLECT_FIELD(forests)
	ZEN_END_REFLECT(Grove)

	ZEN_BEGIN_REFLECT_STRUCT(Forest)
		ZEN_REFLECT_FIELD(id)
		ZEN_REFLECT_FIELD(groves)
	ZEN_END_REFLECT(Forest)
}

TEST(ReflectionRecursiveTypeTest, SelfContainingTypeRegistersWithCompleteContents)
{
	const zen::TypeInfo& type{ TreeNode::StaticTypeInfo() };
	ASSERT_EQ(type.GetFields().size(), 2u); // 中身まで完成している(器のままではない)

	const zen::ReflectedField* children{ type.FindFieldInHierarchy(zen::HashReflectedName(u8"children")) };
	ASSERT_NE(children, nullptr);
	EXPECT_EQ(children->type.kind, zen::ReflectedKind::Vector);
	EXPECT_EQ(children->element.kind, zen::ReflectedKind::Struct);
	// 要素の型情報 = 自分自身。登録の途中で控えたのは器のアドレスだが、同じアドレスに中身が入っている。
	EXPECT_EQ(children->element.structType, &type);
	EXPECT_EQ(children->element.structType->GetFields().size(), 2u);
}

TEST(ReflectionRecursiveTypeTest, MutuallyContainingTypesRegister)
{
	const zen::TypeInfo& grove{ Grove::StaticTypeInfo() };
	const zen::TypeInfo& forest{ Forest::StaticTypeInfo() };
	const zen::ReflectedField* forests{ grove.FindFieldInHierarchy(zen::HashReflectedName(u8"forests")) };
	const zen::ReflectedField* groves{ forest.FindFieldInHierarchy(zen::HashReflectedName(u8"groves")) };
	ASSERT_NE(forests, nullptr);
	ASSERT_NE(groves, nullptr);
	EXPECT_EQ(forests->element.structType, &forest);
	EXPECT_EQ(groves->element.structType, &grove);
	EXPECT_EQ(forest.GetFields().size(), 2u);
	EXPECT_EQ(grove.GetFields().size(), 2u);
}

TEST(ReflectionRecursiveTypeTest, RecursiveValuesRoundTripThroughTaggedSerialization)
{
	// 型情報が再帰していても、値の往復(reflection 駆動のシリアライズ)が成り立つ。
	TreeNode root{};
	root.value = 1;
	root.children.resize(2);
	root.children[0].value = 2;
	root.children[1].value = 3;
	root.children[1].children.resize(1);
	root.children[1].children[0].value = 4;

	zen::BinaryWriter writer{};
	zen::SaveTagged(writer, root);
	const zen::Span<const std::byte> bytes{ writer.GetData() };
	zen::BinaryReader reader{ std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
	TreeNode loaded{};
	ASSERT_TRUE(zen::LoadTagged(reader, loaded));

	EXPECT_EQ(loaded.value, 1);
	ASSERT_EQ(loaded.children.size(), 2u);
	EXPECT_EQ(loaded.children[0].value, 2);
	ASSERT_EQ(loaded.children[1].children.size(), 1u);
	EXPECT_EQ(loaded.children[1].children[0].value, 4);
}
