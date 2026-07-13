#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// リッチプロパティ型(Vector3/enum/List/ネスト struct/AssetRef)の ZTBS 適用検証。
// blob はエディタの StructValueTaggedCodec と同一のビット規約でプログラム的に組み立て、
// managed 側 PropertyProbeScript がチェックサムを transform.X に書くのを観測する。
namespace zen::test
{
	namespace
	{
		/** ZTBS document のプログラム的ライタ(テスト用最小実装。.NET BinaryWriter プリミティブ互換)。 */
		class ZtbsWriter final
		{
		public:
			enum class Kind : uint8_t
			{
				Null = 0, Bool = 1, Int = 2, UInt = 3, Single = 4,
				Double = 5, String = 6, Enum = 7, Object = 8, Array = 9,
			};

			[[nodiscard]] int Name(const std::string& name)
			{
				for (size_t i{ 0 }; i < _names.size(); ++i)
				{
					if (_names[i] == name) { return static_cast<int>(i); }
				}
				_names.push_back(name);
				return static_cast<int>(_names.size() - 1);
			}

			//--- 値のエンコード(kind タグ込みのバイト列を返す)---
			[[nodiscard]] static std::vector<uint8_t> Single(float value)
			{
				std::vector<uint8_t> bytes{ static_cast<uint8_t>(Kind::Single) };
				const auto* p{ reinterpret_cast<const uint8_t*>(&value) };
				bytes.insert(bytes.end(), p, p + 4);
				return bytes;
			}
			[[nodiscard]] static std::vector<uint8_t> EnumValue(int64_t value)
			{
				std::vector<uint8_t> bytes{ static_cast<uint8_t>(Kind::Enum) };
				AppendVarint(bytes, ZigZag(value));
				return bytes;
			}
			[[nodiscard]] static std::vector<uint8_t> UInt(uint64_t value)
			{
				std::vector<uint8_t> bytes{ static_cast<uint8_t>(Kind::UInt) };
				AppendVarint(bytes, value);
				return bytes;
			}
			[[nodiscard]] std::vector<uint8_t> Object(
				const std::vector<std::pair<std::string, std::vector<uint8_t>>>& fields)
			{
				std::vector<uint8_t> bytes{ static_cast<uint8_t>(Kind::Object) };
				AppendObjectBody(bytes, fields);
				return bytes;
			}
			[[nodiscard]] static std::vector<uint8_t> Array(const std::vector<std::vector<uint8_t>>& elements)
			{
				std::vector<uint8_t> bytes{ static_cast<uint8_t>(Kind::Array) };
				AppendVarint(bytes, elements.size());
				for (const std::vector<uint8_t>& element : elements)
				{
					bytes.insert(bytes.end(), element.begin(), element.end());
				}
				return bytes;
			}

			/** document 全体(magic+version+名前テーブル+ルート object)を組み立てる。 */
			[[nodiscard]] std::vector<uint8_t> Document(
				const std::vector<std::pair<std::string, std::vector<uint8_t>>>& rootFields)
			{
				// ルートの中身を先に組む(Name() が名前テーブルを確定させるため)。
				std::vector<uint8_t> body{};
				AppendObjectBody(body, rootFields);

				std::vector<uint8_t> bytes{ 0x5A, 0x54, 0x42, 0x53, 0x02, 0x00 }; // 'ZTBS' + version 2
				AppendVarint(bytes, _names.size());
				for (const std::string& name : _names)
				{
					AppendVarint(bytes, name.size()); // BinaryWriter.Write(string) = 7bit len + UTF-8
					bytes.insert(bytes.end(), name.begin(), name.end());
				}
				bytes.insert(bytes.end(), body.begin(), body.end());
				return bytes;
			}

		private:
			void AppendObjectBody(std::vector<uint8_t>& bytes,
				const std::vector<std::pair<std::string, std::vector<uint8_t>>>& fields)
			{
				AppendVarint(bytes, fields.size());
				for (const auto& [name, value] : fields)
				{
					AppendVarint(bytes, static_cast<uint64_t>(Name(name)));
					AppendVarint(bytes, value.size());
					bytes.insert(bytes.end(), value.begin(), value.end());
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

			std::vector<std::string> _names{};
		};
	}

	TEST(ScriptPropertyTest, RichPropertyTypesApplyFromZtbs)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };

		const EntityId id{ world.CreateEntity("probe") };
		world.GetEntity(id)->AddComponent(new TransformComponent());

		// PropertyProbeScript のチェックサム:
		//   Offset(1,2,3) → 1 + 20 + 300 = 321 / Mode=Triple(3) → 3000 / Weights[0.25,0.75] → 1
		//   Nested.Bonus=0.125 / Texture 有効 → 0.5  ⇒ 合計 3322.625
		ZtbsWriter writer{};
		const std::vector<uint8_t> blob{ writer.Document({
			{ "Offset", writer.Object({
				{ "_x", ZtbsWriter::Single(1.0f) },
				{ "_y", ZtbsWriter::Single(2.0f) },
				{ "_z", ZtbsWriter::Single(3.0f) },
			}) },
			{ "Mode", ZtbsWriter::EnumValue(3) },
			{ "Weights", ZtbsWriter::Array({ ZtbsWriter::Single(0.25f), ZtbsWriter::Single(0.75f) }) },
			{ "Nested", writer.Object({ { "Bonus", ZtbsWriter::Single(0.125f) } }) },
			{ "Texture", writer.Object({
				{ "low", ZtbsWriter::UInt(5) },
				{ "high", ZtbsWriter::UInt(9) },
			}) },
		}) };

		sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.PropertyProbeScript" },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(blob.data()), blob.size() });
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.016f, .frameNumber = 1 });

		const float x{ world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX() };
		EXPECT_FLOAT_EQ(x, 3322.625f);

		host.Shutdown();
	}
}
