#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <vector>

// ビットフィールド(bool name : 1)のタグ付き直列化。
// - 格納バイトを丸ごと読み書きせず、値 1 個を bool として運ぶ(隣のフラグを巻き込まない)。
// - wire は通常の bool と同じ 1 バイト = 宣言を `bool` ⇔ `bool : 1` で変えても保存データが互換。
namespace zen::test
{
	namespace
	{
		struct BitFlagsRecord
		{
			ZEN_REFLECT_BODY_VALUE()

			bool override_strength : 1 { false };
			bool override_radius : 1 { false };
			bool override_threshold : 1 { false };
			float strength{ 0.0f };
		};

		ZEN_BEGIN_REFLECT(BitFlagsRecord)
			ZEN_REFLECT_BITFIELD(override_strength)
			ZEN_REFLECT_BITFIELD(override_radius)
			ZEN_REFLECT_BITFIELD(override_threshold)
			ZEN_REFLECT_FIELD(strength)
		ZEN_END_REFLECT(BitFlagsRecord)

		/** 同じフィールド名を通常の bool で宣言した版(宣言を切り替えたときの互換確認用)。 */
		struct PlainFlagsRecord
		{
			ZEN_REFLECT_BODY_VALUE()

			bool override_strength{ false };
			bool override_radius{ false };
			bool override_threshold{ false };
			float strength{ 0.0f };
		};

		ZEN_BEGIN_REFLECT(PlainFlagsRecord)
			ZEN_REFLECT_FIELD(override_strength)
			ZEN_REFLECT_FIELD(override_radius)
			ZEN_REFLECT_FIELD(override_threshold)
			ZEN_REFLECT_FIELD(strength)
		ZEN_END_REFLECT(PlainFlagsRecord)

		[[nodiscard]] BinaryReader MakeReader(const BinaryWriter& writer)
		{
			const Span<const std::byte> bytes{ writer.GetData() };
			return BinaryReader{ std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
		}
	}

	TEST(ReflectionBitFieldSerialization, RoundTripsEachFlagIndependently)
	{
		BitFlagsRecord source{};
		source.override_strength = true;
		source.override_radius = false;
		source.override_threshold = true;
		source.strength = 0.25f;

		BinaryWriter writer{};
		SaveTagged(writer, source);

		// 読み込み先は逆のパターンで埋めておく(読んだ値で上書きされること・隣のビットを巻き込まないこと)。
		BitFlagsRecord loaded{};
		loaded.override_strength = false;
		loaded.override_radius = true;
		loaded.override_threshold = false;
		BinaryReader reader{ MakeReader(writer) };
		ASSERT_TRUE(LoadTagged(reader, &loaded, BitFlagsRecord::StaticTypeInfo()));

		EXPECT_TRUE(loaded.override_strength);
		EXPECT_FALSE(loaded.override_radius);
		EXPECT_TRUE(loaded.override_threshold);
		EXPECT_FLOAT_EQ(loaded.strength, 0.25f);
	}

	TEST(ReflectionBitFieldSerialization, WireIsCompatibleWithPlainBool)
	{
		// bool : 1 で書いたものを bool で読む。
		{
			BitFlagsRecord source{};
			source.override_radius = true;
			source.strength = 2.0f;
			BinaryWriter writer{};
			SaveTagged(writer, source);

			PlainFlagsRecord loaded{};
			BinaryReader reader{ MakeReader(writer) };
			ASSERT_TRUE(LoadTagged(reader, &loaded, PlainFlagsRecord::StaticTypeInfo()));
			EXPECT_FALSE(loaded.override_strength);
			EXPECT_TRUE(loaded.override_radius);
			EXPECT_FALSE(loaded.override_threshold);
			EXPECT_FLOAT_EQ(loaded.strength, 2.0f);
		}
		// bool で書いたものを bool : 1 で読む。
		{
			PlainFlagsRecord source{};
			source.override_strength = true;
			source.override_threshold = true;
			BinaryWriter writer{};
			SaveTagged(writer, source);

			BitFlagsRecord loaded{};
			loaded.override_radius = true; // データ上は false → 落ちること
			BinaryReader reader{ MakeReader(writer) };
			ASSERT_TRUE(LoadTagged(reader, &loaded, BitFlagsRecord::StaticTypeInfo()));
			EXPECT_TRUE(loaded.override_strength);
			EXPECT_FALSE(loaded.override_radius);
			EXPECT_TRUE(loaded.override_threshold);
		}
	}
}
