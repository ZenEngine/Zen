#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "ScriptTestManagedDirectory.h"

// リッチプロパティ型(Vector3/enum/List/ネスト struct/AssetRef)の ZTFS v2 適用検証。
// blob はエディタの StructValueTaggedCodec と同一のビット規約でプログラム的に組み立て、
// managed 側 PropertyProbeScript がチェックサムを transform.X に書くのを観測する。
namespace zen::test
{
	namespace
	{
		/** ZTFS v2 document のプログラム的ライタ(テスト用最小実装。C# FieldTaggedSerializer 互換)。 */
		class ZtfsWriter final
		{
		public:
			enum class Wire : uint8_t
			{
				Null = 0, Bool = 1, VarIntSigned = 2, VarIntUnsigned = 3, Fixed32 = 4,
				Fixed64 = 5, String = 6, Struct = 7, Array = 8, Bytes = 9, AssetRef = 10,
			};

			struct Value final
			{
				Wire wire{ Wire::Null };
				std::vector<uint8_t> bytes{};
			};

			//--- 値のエンコード ---
			[[nodiscard]] static Value Single(float value)
			{
				Value v{ Wire::Fixed32 };
				const auto* p{ reinterpret_cast<const uint8_t*>(&value) };
				v.bytes.insert(v.bytes.end(), p, p + 4);
				return v;
			}
			[[nodiscard]] static Value EnumValue(int64_t value)
			{
				Value v{ Wire::VarIntSigned };
				AppendVarint(v.bytes, ZigZag(value));
				return v;
			}
			[[nodiscard]] static Value AssetRef(uint64_t low, uint64_t high)
			{
				Value v{ Wire::AssetRef };
				const auto* pl{ reinterpret_cast<const uint8_t*>(&low) };
				const auto* ph{ reinterpret_cast<const uint8_t*>(&high) };
				v.bytes.insert(v.bytes.end(), pl, pl + 8);
				v.bytes.insert(v.bytes.end(), ph, ph + 8);
				return v;
			}
			[[nodiscard]] static Value Object(const std::vector<std::pair<std::string, Value>>& fields)
			{
				Value v{ Wire::Struct };
				AppendFields(v.bytes, fields);
				return v;
			}
			[[nodiscard]] static Value Array(const std::vector<Value>& elements)
			{
				Value v{ Wire::Array };
				AppendVarint(v.bytes, elements.size());
				for (const Value& element : elements)
				{
					v.bytes.push_back(static_cast<uint8_t>(element.wire));
					AppendVarint(v.bytes, element.bytes.size());
					v.bytes.insert(v.bytes.end(), element.bytes.begin(), element.bytes.end());
				}
				return v;
			}

			/** document 全体(magic+version+ルート record)を組み立てる。 */
			[[nodiscard]] static std::vector<uint8_t> Document(
				const std::vector<std::pair<std::string, Value>>& rootFields)
			{
				std::vector<uint8_t> bytes{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2
				AppendFields(bytes, rootFields);
				return bytes;
			}

		private:
			static void AppendFields(std::vector<uint8_t>& bytes,
				const std::vector<std::pair<std::string, Value>>& fields)
			{
				for (const auto& [name, value] : fields)
				{
					AppendVarint(bytes, name.size());
					bytes.insert(bytes.end(), name.begin(), name.end());
					bytes.push_back(static_cast<uint8_t>(value.wire));
					AppendVarint(bytes, value.bytes.size());
					bytes.insert(bytes.end(), value.bytes.begin(), value.bytes.end());
				}
			}

			static void AppendVarint(std::vector<uint8_t>& bytes, uint64_t value)
			{
				while (value >= 0x80)
				{
					bytes.push_back(static_cast<uint8_t>(value | 0x80));
					value >>= 7;
				}
				bytes.push_back(static_cast<uint8_t>(value));
			}

			[[nodiscard]] static uint64_t ZigZag(int64_t value)
			{
				return (static_cast<uint64_t>(value) << 1) ^ static_cast<uint64_t>(value >> 63);
			}
		};
	}

	TEST(ScriptPropertyTest, RichPropertyTypesApplyFromZtfs)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };

		const EntityHandle id{ world.CreateEntity("probe") };
		world.GetEntity(id)->AddComponent(new TransformComponent());

		// PropertyProbeScript のチェックサム:
		//   Offset(1,2,3) → 1 + 20 + 300 = 321 / Mode=Triple(3) → 3000 / Weights[0.25,0.75] → 1
		//   Nested.Bonus=0.125 / Texture 有効 → 0.5  ⇒ 合計 3322.625
		const std::vector<uint8_t> blob{ ZtfsWriter::Document({
			{ "Offset", ZtfsWriter::Object({
				{ "_x", ZtfsWriter::Single(1.0f) },
				{ "_y", ZtfsWriter::Single(2.0f) },
				{ "_z", ZtfsWriter::Single(3.0f) },
			}) },
			{ "Mode", ZtfsWriter::EnumValue(3) },
			{ "Weights", ZtfsWriter::Array({ ZtfsWriter::Single(0.25f), ZtfsWriter::Single(0.75f) }) },
			{ "Nested", ZtfsWriter::Object({ { "Bonus", ZtfsWriter::Single(0.125f) } }) },
			{ "Texture", ZtfsWriter::AssetRef(5, 9) },
		}) };

		sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.PropertyProbeScript" },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(blob.data()), blob.size() });
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.016f, .frameNumber = 1 });

		const float x{ world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX() };
		EXPECT_FLOAT_EQ(x, 3322.625f);

		host.Shutdown();
	}
}
