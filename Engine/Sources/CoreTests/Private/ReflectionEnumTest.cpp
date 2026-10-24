#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <vector>

#include <ZnCore/Reflection/TypeInfo.h>

// enum リフレクションの検証。
// enum 型を ZEN_BEGIN_REFLECT_ENUM で reflect し、それをフィールドに持つ struct を reflect する。
// フィールドは kind=Enum になり、structType が enum の TypeInfo(IsEnum・underlying・値表)を指すことを確認する。
namespace
{
	enum class EProbeColor : std::uint8_t
	{
		Red,        // 0
		Green = 5,
		Blue,       // 6
	};

	struct EnumFieldProbe
	{
		ZEN_REFLECT_BODY()
		EProbeColor color{ EProbeColor::Green };
		std::vector<EProbeColor> palette{};
		std::int32_t count{ 0 };
	};
}

// enum リフレクションはグローバル名前空間で書く(zen::GetEnumTypeInfo の明示的特殊化のため)。
// EProbeColor は匿名名前空間だがグローバルから可視。
ZEN_BEGIN_REFLECT_ENUM(EProbeColor)
	ZEN_REFLECT_ENUM_VALUE(Red)
	ZEN_REFLECT_ENUM_VALUE(Green)
	ZEN_REFLECT_ENUM_VALUE(Blue)
ZEN_END_REFLECT_ENUM(EProbeColor)

namespace
{
	ZEN_BEGIN_REFLECT(EnumFieldProbe)
		ZEN_REFLECT_FIELD(color)
		ZEN_REFLECT_FIELD(palette)
		ZEN_REFLECT_FIELD(count)
	ZEN_END_REFLECT(EnumFieldProbe)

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

	TEST(ReflectionEnumTest, EnumFieldResolvesToEnumTypeWithValues)
	{
		const zen::TypeInfo& type{ EnumFieldProbe::StaticTypeInfo() };

		const zen::ReflectedField* color{ FindFieldByName(type, u8"color") };
		ASSERT_NE(color, nullptr);
		EXPECT_EQ(color->type.kind, zen::ReflectedKind::Enum);
		ASSERT_NE(color->type.structType, nullptr);

		const zen::TypeInfo& enumType{ *color->type.structType };
		EXPECT_TRUE(enumType.IsEnum());
		EXPECT_EQ(std::u8string_view(enumType.GetName()), std::u8string_view(u8"EProbeColor"));
		EXPECT_EQ(enumType.GetUnderlyingKind(), zen::ReflectedKind::UInt8);

		ASSERT_EQ(enumType.GetEnumValues().size(), 3u);
		EXPECT_EQ(std::u8string_view(enumType.GetEnumValues()[0].name), std::u8string_view(u8"Red"));
		EXPECT_EQ(enumType.GetEnumValues()[0].value, 0);
		EXPECT_EQ(std::u8string_view(enumType.GetEnumValues()[1].name), std::u8string_view(u8"Green"));
		EXPECT_EQ(enumType.GetEnumValues()[1].value, 5);
		EXPECT_EQ(enumType.GetEnumValues()[2].value, 6);
	}

	TEST(ReflectionEnumTest, VectorOfEnumResolvesElementToEnumType)
	{
		const zen::TypeInfo& type{ EnumFieldProbe::StaticTypeInfo() };

		const zen::ReflectedField* palette{ FindFieldByName(type, u8"palette") };
		ASSERT_NE(palette, nullptr);
		EXPECT_EQ(palette->type.kind, zen::ReflectedKind::Vector);
		EXPECT_EQ(palette->element.kind, zen::ReflectedKind::Enum);
		ASSERT_NE(palette->element.structType, nullptr);
		EXPECT_TRUE(palette->element.structType->IsEnum());
		EXPECT_EQ(std::u8string_view(palette->element.structType->GetName()), std::u8string_view(u8"EProbeColor"));
	}
}
