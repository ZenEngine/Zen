#include <ZnCore/Strings/String.h>
#include <cstddef>
#include <gtest/gtest.h>

#include <ZnCore/Containers/Array.h>
#include <ZnFileSystem/Archive.h>
#include <ZnJson/JsonSerializer.h>

#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace
{
	enum class PlayerState : uint8_t
	{
		Idle,
		Running,
	};

	struct InventoryItem final
	{
		uint32_t id{};
		zen::String name{};

		template<typename Archive>
		void Serialize(Archive& archive)
		{
			archive(ZEN_NVP(id), ZEN_NVP(name));
		}
	};

	struct PlayerData final
	{
		int32_t health{};
		float speed{};
		PlayerState state{};
		zen::String displayName{};
		std::vector<InventoryItem> items{};
		std::optional<int32_t> selectedItem{};

		template<typename Archive>
		void Serialize(Archive& archive)
		{
			archive(
				ZEN_NVP(health),
				ZEN_NVP(speed),
				ZEN_NVP(state),
				ZEN_NVP(displayName),
				ZEN_NVP(items),
				ZEN_NVP(selectedItem));
		}
	};

	TEST(JsonSerializerTest, RoundTripsNestedUtf8Data)
	{
		const PlayerData source{
			.health = 87,
			.speed = 12.5f,
			.state = PlayerState::Running,
			.displayName = u8"プレイヤー \"One\"",
			.items = {
				{ .id = 7, .name = u8"Sword" },
				{ .id = 11, .name = u8"回復薬" },
			},
			.selectedItem = 11,
		};

		const zen::JsonResult serialized{
			zen::JsonSerializer::Serialize(source, { .pretty = false }) };
		ASSERT_TRUE(serialized) << reinterpret_cast<const char*>(serialized.error.c_str());

		PlayerData restored{};
		const zen::JsonResult deserialized{
			zen::JsonSerializer::Deserialize(serialized.text, restored) };
		ASSERT_TRUE(deserialized) << reinterpret_cast<const char*>(deserialized.error.c_str());
		EXPECT_EQ(restored.health, source.health);
		EXPECT_FLOAT_EQ(restored.speed, source.speed);
		EXPECT_EQ(restored.state, source.state);
		EXPECT_EQ(restored.displayName, source.displayName);
		ASSERT_EQ(restored.items.size(), source.items.size());
		EXPECT_EQ(restored.items[0].id, source.items[0].id);
		EXPECT_EQ(restored.items[0].name, source.items[0].name);
		EXPECT_EQ(restored.items[1].id, source.items[1].id);
		EXPECT_EQ(restored.items[1].name, source.items[1].name);
		EXPECT_EQ(restored.selectedItem, source.selectedItem);
	}

	TEST(JsonSerializerTest, SameSerializeFunctionWorksWithBinaryArchive)
	{
		PlayerData source{
			.health = 42,
			.speed = 3.25f,
			.state = PlayerState::Idle,
			.displayName = u8"Binary",
			.items = { { .id = 9, .name = u8"Item" } },
			.selectedItem = 9,
		};

		zen::BinaryWriter writer{};
		writer(source);
		ASSERT_FALSE(writer.HasError());

		std::vector<std::byte> bytes{ writer.GetData().begin(), writer.GetData().end() };
		zen::BinaryReader reader{ std::move(bytes), 0, 0 };
		PlayerData restored{};
		reader(restored);

		ASSERT_FALSE(reader.HasError());
		EXPECT_EQ(restored.health, source.health);
		EXPECT_EQ(restored.displayName, source.displayName);
		ASSERT_EQ(restored.items.size(), 1);
		EXPECT_EQ(restored.items[0].name, u8"Item");
	}

	TEST(JsonSerializerTest, RejectsMalformedJsonAndReportsOffset)
	{
		PlayerData value{};
		const zen::JsonResult result{
			zen::JsonSerializer::Deserialize(u8"{\"health\": 1,", value) };

		EXPECT_FALSE(result);
		EXPECT_FALSE(result.error.IsEmpty());
		EXPECT_GT(result.errorOffset, 0);
	}

	TEST(JsonSerializerTest, RejectsWrongTypes)
	{
		int32_t value{};
		const zen::JsonResult result{
			zen::JsonSerializer::Deserialize(u8"\"not an integer\"", value) };

		EXPECT_FALSE(result);
		EXPECT_FALSE(result.error.IsEmpty());
	}

	TEST(JsonSerializerTest, RejectsNarrowIntegerOverflow)
	{
		int8_t signedValue{};
		uint8_t unsignedValue{};

		EXPECT_FALSE(zen::JsonSerializer::Deserialize(u8"128", signedValue));
		EXPECT_FALSE(zen::JsonSerializer::Deserialize(u8"256", unsignedValue));
		EXPECT_FALSE(zen::JsonSerializer::Deserialize(u8"-1", unsignedValue));
	}

	TEST(JsonSerializerTest, MissingFieldsAreStrictByDefault)
	{
		PlayerData value{};
		const zen::JsonResult result{
			zen::JsonSerializer::Deserialize(u8"{\"health\": 10}", value) };

		EXPECT_FALSE(result);
		EXPECT_FALSE(result.error.IsEmpty());
	}

	TEST(JsonSerializerTest, MissingFieldsCanPreserveDefaults)
	{
		PlayerData value{
			.speed = 99.0f,
			.displayName = u8"default",
		};
		const zen::JsonResult result{
			zen::JsonSerializer::Deserialize(
				u8"{\"health\": 10, \"unknown\": true}",
				value,
				{ .allowMissingFields = true }) };

		ASSERT_TRUE(result) << reinterpret_cast<const char*>(result.error.c_str());
		EXPECT_EQ(value.health, 10);
		EXPECT_FLOAT_EQ(value.speed, 99.0f);
		EXPECT_EQ(value.displayName, u8"default");
	}

	TEST(JsonSerializerTest, SerializesNullOptional)
	{
		std::optional<int32_t> value{};
		const zen::JsonResult serialized{
			zen::JsonSerializer::Serialize(value, { .pretty = false }) };

		ASSERT_TRUE(serialized);
		EXPECT_EQ(serialized.text, u8"null");

		value = 10;
		const zen::JsonResult deserialized{
			zen::JsonSerializer::Deserialize(u8"null", value) };
		ASSERT_TRUE(deserialized);
		EXPECT_FALSE(value.has_value());
	}

	TEST(JsonSerializerTest, SupportsEngineArray)
	{
		zen::TArray<int32_t> source{ 3, 1, 4, 1, 5 };
		const zen::JsonResult serialized{
			zen::JsonSerializer::Serialize(source, { .pretty = false }) };
		ASSERT_TRUE(serialized);
		EXPECT_EQ(serialized.text, u8"[3,1,4,1,5]");

		zen::TArray<int32_t> restored{};
		const zen::JsonResult deserialized{
			zen::JsonSerializer::Deserialize(serialized.text, restored) };
		ASSERT_TRUE(deserialized);
		ASSERT_EQ(restored.Num(), source.Num());
		for (size_t index{ 0 }; index < source.Num(); ++index)
		{
			EXPECT_EQ(restored[index], source[index]);
		}
	}
}
