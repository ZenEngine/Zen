#include <gtest/gtest.h>

#include <cstdint>

#include <ZnCore/Reflection/TypeInfo.h>

// ビットフィールド(bool name : 1)のリフレクション検証。
// - offsetof が使えないので、登録時に位置(格納バイト + バイト内マスク)を実測する(ZEN_REFLECT_BITFIELD)。
// - 同じバイトに同居するフラグ同士が、reflection 越しの読み書きで互いを壊さないこと。
// - 実測した位置が、コンパイラが実際に使う位置と一致すること(メンバへの直接代入と突き合わせる)。
namespace
{
	struct BitFieldProbe
	{
		ZEN_REFLECT_BODY_VALUE()

		std::uint32_t before{ 0x11223344u };
		bool flagA : 1 { false };
		bool flagB : 1 { true };
		bool flagC : 1 { false };
		bool plain{ true }; // 通常の bool(bitMask 0)と混在できること
		float after{ 1.5f };
	};

	ZEN_BEGIN_REFLECT(BitFieldProbe)
		ZEN_REFLECT_FIELD(before)
		ZEN_REFLECT_BITFIELD(flagA)
		ZEN_REFLECT_BITFIELD_FLAGS(flagB, ::zen::ReflectedFieldFlags::Keyable)
		ZEN_REFLECT_BITFIELD(flagC)
		ZEN_REFLECT_FIELD(plain)
		ZEN_REFLECT_FIELD(after)
	ZEN_END_REFLECT(BitFieldProbe)

	[[nodiscard]] const zen::ReflectedField& Field(const char8_t* name)
	{
		const zen::ReflectedField* field{ BitFieldProbe::StaticTypeInfo().FindField(zen::HashReflectedName(name)) };
		EXPECT_NE(field, nullptr);
		return *field;
	}

	[[nodiscard]] void* Address(BitFieldProbe& object, const zen::ReflectedField& field)
	{
		return reinterpret_cast<unsigned char*>(&object) + field.offset;
	}
}

TEST(ReflectionBitField, RegistersAsBoolWithDistinctMasks)
{
	const zen::ReflectedField& a{ Field(u8"flagA") };
	const zen::ReflectedField& b{ Field(u8"flagB") };
	const zen::ReflectedField& c{ Field(u8"flagC") };
	const zen::ReflectedField& plain{ Field(u8"plain") };

	EXPECT_EQ(a.type.kind, zen::ReflectedKind::Bool);
	EXPECT_EQ(b.type.kind, zen::ReflectedKind::Bool);
	EXPECT_EQ(c.type.kind, zen::ReflectedKind::Bool);
	EXPECT_NE(a.type.bitMask, 0);
	EXPECT_NE(b.type.bitMask, 0);
	EXPECT_NE(c.type.bitMask, 0);
	EXPECT_EQ(plain.type.bitMask, 0); // 通常の bool はマスクなし

	// (バイト位置, マスク)の組は 3 つとも別(= 別のビット)。
	const auto key = [](const zen::ReflectedField& f) { return (static_cast<std::uint64_t>(f.offset) << 8) | f.type.bitMask; };
	EXPECT_NE(key(a), key(b));
	EXPECT_NE(key(b), key(c));
	EXPECT_NE(key(a), key(c));

	EXPECT_LT(a.offset, sizeof(BitFieldProbe));
	EXPECT_TRUE(b.IsKeyable());
	EXPECT_FALSE(a.IsKeyable());
}

TEST(ReflectionBitField, MeasuredLocationMatchesCompilerLayout)
{
	// メンバへ直接代入した結果を reflection 越しに読めること(実測位置 = コンパイラの実配置)。
	BitFieldProbe object{};
	object.flagA = true;
	object.flagB = false;
	object.flagC = true;
	EXPECT_TRUE(zen::ReadReflectedBool(Address(object, Field(u8"flagA")), Field(u8"flagA").type));
	EXPECT_FALSE(zen::ReadReflectedBool(Address(object, Field(u8"flagB")), Field(u8"flagB").type));
	EXPECT_TRUE(zen::ReadReflectedBool(Address(object, Field(u8"flagC")), Field(u8"flagC").type));

	// 既定値(メンバ初期化子)も読める = SchemaDump が既定値を正しく出せる。
	BitFieldProbe defaults{};
	EXPECT_FALSE(zen::ReadReflectedBool(Address(defaults, Field(u8"flagA")), Field(u8"flagA").type));
	EXPECT_TRUE(zen::ReadReflectedBool(Address(defaults, Field(u8"flagB")), Field(u8"flagB").type));
}

TEST(ReflectionBitField, WriteChangesOnlyItsOwnBit)
{
	BitFieldProbe object{};
	object.flagA = true;
	object.flagB = true;
	object.flagC = false;

	// B だけ落とす: A / C / 隣のメンバは変わらない。
	zen::WriteReflectedBool(Address(object, Field(u8"flagB")), Field(u8"flagB").type, false);
	EXPECT_TRUE(object.flagA);
	EXPECT_FALSE(object.flagB);
	EXPECT_FALSE(object.flagC);

	// C だけ立てる。
	zen::WriteReflectedBool(Address(object, Field(u8"flagC")), Field(u8"flagC").type, true);
	EXPECT_TRUE(object.flagA);
	EXPECT_FALSE(object.flagB);
	EXPECT_TRUE(object.flagC);

	EXPECT_EQ(object.before, 0x11223344u);
	EXPECT_TRUE(object.plain);
	EXPECT_FLOAT_EQ(object.after, 1.5f);

	// 通常の bool も同じヘルパで読み書きできる。
	zen::WriteReflectedBool(Address(object, Field(u8"plain")), Field(u8"plain").type, false);
	EXPECT_FALSE(object.plain);
	EXPECT_FALSE(zen::ReadReflectedBool(Address(object, Field(u8"plain")), Field(u8"plain").type));
	EXPECT_TRUE(object.flagA); // 巻き添えなし
}
