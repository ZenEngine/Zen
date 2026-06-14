#include <gtest/gtest.h>

#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>

// リフレクション登録は静的自己登録(TypeRegistrar)。テスト実行ファイルはobjを直接リンクするので、
// whole-archive無しでも静的初期化が走り、TypeRegistryへ登録される。
namespace refltest
{
	struct ReflSample
	{
		int32_t health{ 0 };
		float speed{ 0.0f };
		bool alive{ false };

		ZEN_REFLECT_BODY();
	};

	ZEN_BEGIN_REFLECT(ReflSample)
		ZEN_REFLECT_FIELD(health)
		ZEN_REFLECT_FIELD(speed)
		ZEN_REFLECT_FIELD(alive)
	ZEN_END_REFLECT(ReflSample)
}

namespace
{
	TEST(ReflectionTest, TypeIsRegisteredAndFindableByName)
	{
		const zen::TypeInfo* type{ zen::TypeRegistry::Get().FindByName(u8"ReflSample") };
		ASSERT_NE(type, nullptr);
		EXPECT_EQ(zen::StringView{ type->GetName() }, zen::StringView{ u8"ReflSample" });
		EXPECT_EQ(type->GetSize(), sizeof(refltest::ReflSample));
	}

	TEST(ReflectionTest, FieldsAreRegisteredWithKindAndOffset)
	{
		const zen::TypeInfo* type{ zen::TypeRegistry::Get().FindByName(u8"ReflSample") };
		ASSERT_NE(type, nullptr);

		const std::vector<zen::ReflectedField>& fields{ type->GetFields() };
		ASSERT_EQ(fields.size(), 3u);

		EXPECT_EQ(zen::StringView{ fields[0].name }, zen::StringView{ u8"health" });
		EXPECT_EQ(fields[0].kind, zen::ReflectedKind::Int32);
		EXPECT_EQ(fields[0].offset, offsetof(refltest::ReflSample, health));

		EXPECT_EQ(zen::StringView{ fields[1].name }, zen::StringView{ u8"speed" });
		EXPECT_EQ(fields[1].kind, zen::ReflectedKind::Float);

		EXPECT_EQ(zen::StringView{ fields[2].name }, zen::StringView{ u8"alive" });
		EXPECT_EQ(fields[2].kind, zen::ReflectedKind::Bool);
	}

	TEST(ReflectionTest, StaticTypeInfoMatchesRegistry)
	{
		EXPECT_EQ(&refltest::ReflSample::StaticTypeInfo(), zen::TypeRegistry::Get().FindByName(u8"ReflSample"));
	}
}
