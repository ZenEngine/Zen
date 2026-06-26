#include <gtest/gtest.h>

#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnJson/JsonSerializer.h>

#include <cstdint>
#include <string_view>
#include <vector>

// リフレクション駆動JSONの検証。
// ここで使う型は「手書き Serialize を一切持たない」── ZEN_REFLECT のメタデータだけで
// JSONへ往復できることを示す(タグ付きバイナリと同じ TypeInfo を消費している)。
// 登録は静的自己登録(TypeRegistrar)。テスト実行ファイルはobjを直接リンクするので走る。
namespace rjson
{
	enum class Element : uint8_t
	{
		Fire,
		Water,
		Earth,
	};

	struct RStat
	{
		int32_t attack{};
		int32_t defense{};

		ZEN_REFLECT_BODY();
	};

	struct RItem
	{
		uint32_t id{};
		zen::String name{};

		ZEN_REFLECT_BODY();
	};

	struct RHero
	{
		int32_t level{};
		float health{};
		bool alive{};
		Element element{};
		zen::String name{};
		RStat stat{};
		std::vector<RItem> items{};
		std::vector<int32_t> scores{};
		int32_t runtimeCache{}; // Transient: シリアライズ対象外。

		ZEN_REFLECT_BODY();
	};

	ZEN_BEGIN_REFLECT_STRUCT(RStat)
		ZEN_REFLECT_FIELD(attack)
		ZEN_REFLECT_FIELD(defense)
	ZEN_END_REFLECT(RStat)

	ZEN_BEGIN_REFLECT_STRUCT(RItem)
		ZEN_REFLECT_FIELD(id)
		ZEN_REFLECT_FIELD(name)
	ZEN_END_REFLECT(RItem)

	ZEN_BEGIN_REFLECT_STRUCT(RHero)
		ZEN_REFLECT_FIELD(level)
		ZEN_REFLECT_FIELD(health)
		ZEN_REFLECT_FIELD(alive)
		ZEN_REFLECT_FIELD(element)
		ZEN_REFLECT_FIELD(name)
		ZEN_REFLECT_FIELD(stat)
		ZEN_REFLECT_FIELD(items)
		ZEN_REFLECT_FIELD(scores)
		ZEN_REFLECT_FIELD_FLAGS(runtimeCache, zen::ReflectedFieldFlags::Transient)
	ZEN_END_REFLECT(RHero)
}

namespace
{
	[[nodiscard]] rjson::RHero MakeSampleHero()
	{
		return rjson::RHero{
			.level = 12,
			.health = 87.5f,
			.alive = true,
			.element = rjson::Element::Water,
			.name = u8"勇者 \"Zen\"",
			.stat = { .attack = 30, .defense = 18 },
			.items = {
				{ .id = 7, .name = u8"Sword" },
				{ .id = 11, .name = u8"回復薬" },
			},
			.scores = { 100, 90, 80 },
			.runtimeCache = 999,
		};
	}

	[[nodiscard]] std::string_view AsView(const zen::String& text)
	{
		return std::string_view{ reinterpret_cast<const char*>(text.data()), text.size() };
	}

	// 手書き Serialize 無しで、入れ子struct・vector<struct>・vector<primitive>・enum・UTF-8 を往復する。
	TEST(ReflectedJsonTest, RoundTripsWithoutHandWrittenSerialize)
	{
		const rjson::RHero source{ MakeSampleHero() };

		const zen::JsonResult serialized{
			zen::JsonSerializer::SerializeReflected(source, { .pretty = false }) };
		ASSERT_TRUE(serialized) << reinterpret_cast<const char*>(serialized.error.c_str());

		rjson::RHero restored{};
		const zen::JsonResult deserialized{
			zen::JsonSerializer::DeserializeReflected(serialized.text, restored) };
		ASSERT_TRUE(deserialized) << reinterpret_cast<const char*>(deserialized.error.c_str());

		EXPECT_EQ(restored.level, source.level);
		EXPECT_FLOAT_EQ(restored.health, source.health);
		EXPECT_EQ(restored.alive, source.alive);
		EXPECT_EQ(restored.element, source.element);
		EXPECT_EQ(restored.name, source.name);
		EXPECT_EQ(restored.stat.attack, source.stat.attack);
		EXPECT_EQ(restored.stat.defense, source.stat.defense);
		ASSERT_EQ(restored.items.size(), source.items.size());
		EXPECT_EQ(restored.items[0].id, source.items[0].id);
		EXPECT_EQ(restored.items[0].name, source.items[0].name);
		EXPECT_EQ(restored.items[1].name, source.items[1].name);
		ASSERT_EQ(restored.scores.size(), source.scores.size());
		EXPECT_EQ(restored.scores[2], 80);
	}

	// Transient フィールドは書き出されず、読み込み側の現在値も変更されない。
	TEST(ReflectedJsonTest, TransientFieldsAreNeverSerialized)
	{
		const rjson::RHero source{ MakeSampleHero() }; // runtimeCache = 999

		const zen::JsonResult serialized{
			zen::JsonSerializer::SerializeReflected(source, { .pretty = false }) };
		ASSERT_TRUE(serialized);
		EXPECT_EQ(AsView(serialized.text).find("runtimeCache"), std::string_view::npos);

		rjson::RHero restored{};
		restored.runtimeCache = 777;
		ASSERT_TRUE(zen::JsonSerializer::DeserializeReflected(serialized.text, restored));
		EXPECT_EQ(restored.runtimeCache, 777); // JSONに無いので触られない。
	}

	// 欠落キーは現在値が残る(configの「上書きしたいキーだけ」用途)。余剰キーは無視。
	TEST(ReflectedJsonTest, MissingFieldsPreserveDefaultsWhenAllowed)
	{
		rjson::RHero hero{};
		hero.level = 5;
		hero.name = u8"keep";

		const zen::JsonResult result{
			zen::JsonSerializer::DeserializeReflected(
				u8"{\"health\": 1.5, \"unknown\": true}",
				hero,
				{ .allowMissingFields = true }) };

		ASSERT_TRUE(result) << reinterpret_cast<const char*>(result.error.c_str());
		EXPECT_EQ(hero.level, 5);            // 欠落 → 維持
		EXPECT_FLOAT_EQ(hero.health, 1.5f);  // 存在 → 更新
		EXPECT_EQ(hero.name, u8"keep");      // 欠落 → 維持
	}

	// 既定は厳密: 欠落フィールドがあれば失敗する。
	TEST(ReflectedJsonTest, MissingFieldsAreStrictByDefault)
	{
		rjson::RHero hero{};
		const zen::JsonResult result{
			zen::JsonSerializer::DeserializeReflected(u8"{\"level\": 3}", hero) };

		EXPECT_FALSE(result);
		EXPECT_FALSE(result.error.IsEmpty());
	}

	// 目的の整数幅に収まらない値は弾く(int32 に 50億)。
	TEST(ReflectedJsonTest, RejectsNarrowIntegerOverflow)
	{
		rjson::RHero hero{};
		const zen::JsonResult result{
			zen::JsonSerializer::DeserializeReflected(
				u8"{\"level\": 5000000000}",
				hero,
				{ .allowMissingFields = true }) };

		EXPECT_FALSE(result);
	}
}
