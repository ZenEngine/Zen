#include <gtest/gtest.h>

#include <string_view>

#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

// metareflect 方式の検証。
// Vector3f / Quaternion を「フィールド」として reflect する。意図的にリフレクション宣言用の専用ヘッダは
// include していない(TypeInfo.h と型ヘッダのみ)。これらの外部型情報は GetExternalTypeInfo<T>() の
// 明示的特殊化(Core 側 ReflectionCoreType.cpp に定義)としてのみ存在し、ここでは primary 宣言しか見えない。
// それでもコンパイルでき、リンカが Core 定義へ解決し、フィールド型が "Vector3f" / "Quaternion" に
// 正しく解決されることを確認する(=利用側に宣言ヘッダの include が不要であることの実証)。
namespace
{
	struct ExternalFieldProbe
	{
		ZEN_REFLECT_BODY()
		zen::Vector3f position{};
		zen::Quaternion orientation{};
		float scalar{ 0.0f };
	};

	ZEN_BEGIN_REFLECT(ExternalFieldProbe)
		ZEN_REFLECT_FIELD(position)
		ZEN_REFLECT_FIELD(orientation)
		ZEN_REFLECT_FIELD(scalar)
	ZEN_END_REFLECT(ExternalFieldProbe)

	[[nodiscard]] const zen::ReflectedField* FindFieldByName(const zen::TypeInfo& type, std::u8string_view name)
	{
		for (const zen::ReflectedField& field : type.GetFields())
		{
			if (name == field.name)
			{
				return &field;
			}
		}
		return nullptr;
	}

	TEST(ReflectionExternalTypeTest, ExternalStructFieldsResolveViaLinkerWithoutDeclarationHeader)
	{
		const zen::TypeInfo& type{ ExternalFieldProbe::StaticTypeInfo() };

		const zen::ReflectedField* position{ FindFieldByName(type, u8"position") };
		ASSERT_NE(position, nullptr);
		EXPECT_EQ(position->type.kind, zen::ReflectedKind::Struct);
		ASSERT_NE(position->type.structType, nullptr);
		EXPECT_EQ(std::u8string_view(position->type.structType->GetName()), std::u8string_view(u8"Vector3f"));

		const zen::ReflectedField* orientation{ FindFieldByName(type, u8"orientation") };
		ASSERT_NE(orientation, nullptr);
		EXPECT_EQ(orientation->type.kind, zen::ReflectedKind::Struct);
		ASSERT_NE(orientation->type.structType, nullptr);
		EXPECT_EQ(std::u8string_view(orientation->type.structType->GetName()), std::u8string_view(u8"Quaternion"));

		const zen::ReflectedField* scalar{ FindFieldByName(type, u8"scalar") };
		ASSERT_NE(scalar, nullptr);
		EXPECT_EQ(scalar->type.kind, zen::ReflectedKind::Float);
	}
}
