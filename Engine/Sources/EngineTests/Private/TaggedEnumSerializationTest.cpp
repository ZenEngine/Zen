#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

// enum フィールドのタグ付き直列化。
// - enum は下層整数として運ぶ(StructuredArchive と同じ)。以前は kind のサイズ 0 で書いていたので、cooked の
//   プレハブ/レベルと PIE の複製で enum が既定値へ戻っていた(川の TerrainSplineComponent が道として描かれた)。
// - 修正前に書かれた 0 バイトの enum は読み飛ばして既定値のまま(読み込み全体を失敗させない)。
namespace
{
	enum class ETaggedProbeKind : std::uint8_t
	{
		Generic,
		Road,
		River,
	};

	enum class ETaggedProbeWide : std::int32_t
	{
		Small = -7,
		Large = 100000,
	};

	struct TaggedEnumProbe
	{
		ZEN_REFLECT_BODY_VALUE()

		ETaggedProbeKind kind{ ETaggedProbeKind::Road };
		ETaggedProbeWide wide{ ETaggedProbeWide::Small };
		float after{ 0.0f };
	};
}

ZEN_BEGIN_REFLECT_ENUM(ETaggedProbeKind)
	ZEN_REFLECT_ENUM_VALUE(Generic)
	ZEN_REFLECT_ENUM_VALUE(Road)
	ZEN_REFLECT_ENUM_VALUE(River)
ZEN_END_REFLECT_ENUM(ETaggedProbeKind)

ZEN_BEGIN_REFLECT_ENUM(ETaggedProbeWide)
	ZEN_REFLECT_ENUM_VALUE(Small)
	ZEN_REFLECT_ENUM_VALUE(Large)
ZEN_END_REFLECT_ENUM(ETaggedProbeWide)

namespace
{
	ZEN_BEGIN_REFLECT(TaggedEnumProbe)
		ZEN_REFLECT_FIELD(kind)
		ZEN_REFLECT_FIELD(wide)
		ZEN_REFLECT_FIELD(after)
	ZEN_END_REFLECT(TaggedEnumProbe)

	[[nodiscard]] zen::BinaryReader MakeReader(const zen::BinaryWriter& writer)
	{
		const zen::Span<const std::byte> bytes{ writer.GetData() };
		return zen::BinaryReader{ std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
	}

	[[nodiscard]] uint32_t FieldIdOf(std::u8string_view name)
	{
		for (const zen::ReflectedField& field : TaggedEnumProbe::StaticTypeInfo().GetFields())
		{
			if (name == field.name)
			{
				return field.fieldId;
			}
		}
		return 0;
	}

	template <typename T>
	void Put(zen::BinaryWriter& writer, T value)
	{
		writer.SerializeBytes(&value, sizeof(value));
	}

	TEST(TaggedEnumSerialization, RoundTripsEnumValuesAsUnderlyingIntegers)
	{
		TaggedEnumProbe source{};
		source.kind = ETaggedProbeKind::River;
		source.wide = ETaggedProbeWide::Large;
		source.after = 0.5f;

		zen::BinaryWriter writer{};
		zen::SaveTagged(writer, source);

		TaggedEnumProbe loaded{};
		zen::BinaryReader reader{ MakeReader(writer) };
		ASSERT_TRUE(zen::LoadTagged(reader, &loaded, TaggedEnumProbe::StaticTypeInfo()));
		EXPECT_EQ(loaded.kind, ETaggedProbeKind::River);
		EXPECT_EQ(loaded.wide, ETaggedProbeWide::Large);
		EXPECT_FLOAT_EQ(loaded.after, 0.5f);
	}

	TEST(TaggedEnumSerialization, OldZeroByteEnumIsSkippedAndLaterFieldsStillLoad)
	{
		// 修正前の wire: enum = kind 15・payload 0 バイト。
		zen::BinaryWriter writer{};
		Put<uint32_t>(writer, 2); // fieldCount
		Put<uint32_t>(writer, FieldIdOf(u8"kind"));
		Put<uint8_t>(writer, static_cast<uint8_t>(zen::ReflectedKind::Enum));
		Put<uint32_t>(writer, 0);
		Put<uint32_t>(writer, FieldIdOf(u8"after"));
		Put<uint8_t>(writer, static_cast<uint8_t>(zen::ReflectedKind::Float));
		Put<uint32_t>(writer, 4);
		Put<float>(writer, 2.0f);

		TaggedEnumProbe loaded{};
		zen::BinaryReader reader{ MakeReader(writer) };
		ASSERT_TRUE(zen::LoadTagged(reader, &loaded, TaggedEnumProbe::StaticTypeInfo()));
		EXPECT_EQ(loaded.kind, ETaggedProbeKind::Road); // 既定値のまま
		EXPECT_FLOAT_EQ(loaded.after, 2.0f);
	}
}
