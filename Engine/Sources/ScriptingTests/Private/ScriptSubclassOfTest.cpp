#include <ZnCore/Strings/String.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnJson/JsonDocument.h>
#include <ZnCore/Windows/WindowsWrapper.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// 型参照 SubclassOf<T>(ScriptData.md §2)を実 CoreCLR 経由で検証する:
//  - ZTFS の文字列(型の正典名)がフィールドへ適用され、名前から型を引ける(派生でなければ引けない・抽象は作れない)
//  - schema: フィールドは kind "TypeRef" + baseType、[SubclassRoot] の根と派生が class record として出る
// C# 側は SelfTest/SubclassOfProbeScript.cs。
namespace zen::test
{
	namespace
	{
		constexpr uint8_t kWireString{ 6 };
		constexpr uint8_t kWireArray{ 8 };

		void AppendVarint(std::vector<uint8_t>& bytes, uint64_t value)
		{
			while (value >= 0x80)
			{
				bytes.push_back(static_cast<uint8_t>(value | 0x80));
				value >>= 7;
			}
			bytes.push_back(static_cast<uint8_t>(value));
		}

		/** ZTFS v2 の文字列フィールド・文字列配列フィールドだけを書く最小ライタ(StructValueTaggedCodec と同じビット規約)。 */
		struct StringFieldWriter final
		{
			std::vector<uint8_t> bytes{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2

			void Field(const std::string& name, const uint8_t wire, const std::vector<uint8_t>& value)
			{
				AppendVarint(bytes, name.size());
				bytes.insert(bytes.end(), name.begin(), name.end());
				bytes.push_back(wire);
				AppendVarint(bytes, value.size());
				bytes.insert(bytes.end(), value.begin(), value.end());
			}

			void String(const std::string& name, const std::string& value)
			{
				Field(name, kWireString, std::vector<uint8_t>{ value.begin(), value.end() });
			}

			void StringArray(const std::string& name, const std::vector<std::string>& values)
			{
				std::vector<uint8_t> array{};
				AppendVarint(array, values.size());
				for (const std::string& value : values)
				{
					array.push_back(kWireString);
					AppendVarint(array, value.size());
					array.insert(array.end(), value.begin(), value.end());
				}
				Field(name, kWireArray, array);
			}
		};

		[[nodiscard]] std::string AsStd(const JsonValue& value)
		{
			const StringView text{ value.AsString() };
			return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
		}

		[[nodiscard]] JsonValue FindByName(const JsonValue& array, const std::string_view name)
		{
			for (size_t i = 0; i < array.Size(); ++i)
			{
				if (AsStd(array[i][u8"name"]) == name)
				{
					return array[i];
				}
			}
			return JsonValue{};
		}

		struct ScopedEnvironment final
		{
			explicit ScopedEnvironment(const wchar_t* name) : _name{ name } { ::SetEnvironmentVariableW(_name, L"1"); }
			~ScopedEnvironment() { ::SetEnvironmentVariableW(_name, nullptr); }
			ScopedEnvironment(const ScopedEnvironment&) = delete;
			ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;
			const wchar_t* _name;
		};
	}

	TEST(ScriptSubclassOfTest, TypeNamesApplyFromZtfsAndResolveByName)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle id{ world.CreateEntity("probe") };
		world.GetEntity(id)->AddComponent(new TransformComponent());

		StringFieldWriter blob{};
		blob.String("Choice", "ZenManaged.SelfTest.SubclassProbeLeaf");
		blob.StringArray("Choices", { "ZenManaged.SelfTest.SubclassProbeLeaf", "Game.NoSuchType", "ZenManaged.SelfTest.SubclassProbeRoot",
			"ZenManaged.SelfTest.SubclassProbeOldLeaf" }); // 最後は旧名([FormerName])
		blob.String("Narrow", "ZenManaged.SelfTest.SubclassProbeRoot"); // Leaf の派生ではない
		sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.SubclassOfProbeScript" },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(blob.bytes.data()), blob.bytes.size() });
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.016f, .frameNumber = 1 });

		const TransformComponent* const transform{ world.GetEntity(id)->FindComponentByType<TransformComponent>() };
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetX(), 1.0f);  // Choice → Leaf
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 1.0f);  // Leaf を作れる
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetZ(), 43.0f); // 4 要素・解決 3(存在しない名前は null・旧名は引ける)
		EXPECT_FLOAT_EQ(transform->GetLocalScale().GetX(), 2.0f);        // 派生でない名前は解決しない
		EXPECT_FLOAT_EQ(transform->GetLocalScale().GetY(), 2.0f);        // Of<Leaf>() は完全名を保存する
		EXPECT_FLOAT_EQ(transform->GetLocalScale().GetZ(), 2.0f);        // 抽象は解決できるが作れない

		sink->OnScriptDetached(id, StringView{ u8"ZenManaged.SelfTest.SubclassOfProbeScript" });
		host.Shutdown();
	}

	TEST(ScriptSubclassOfTest, SchemaCarriesTypeRefFieldsAndSubclassHierarchy)
	{
		const ScopedEnvironment includeSelfTest{ L"ZEN_SCRIPT_SCHEMA_SELFTEST" };
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		const zen::test::TempDirectory scratch{ "zen-script-schema-subclassof" };
		const std::filesystem::path path{ scratch / "zen-script-schema-subclassof.json" };
		ASSERT_TRUE(host.WriteSchemaJson(path.u8string().c_str()));
		host.Shutdown();

		std::ifstream stream{ path, std::ios::binary };
		std::stringstream buffer{};
		buffer << stream.rdbuf();
		const std::string text{ buffer.str() };
		JsonDocument document{};
		ASSERT_TRUE(document.Parse(StringView{ reinterpret_cast<const char8_t*>(text.data()), text.size() }));
		const JsonValue types{ document.Root()[u8"types"] };

		// フィールド: kind TypeRef + baseType(配列要素も同じ形)。
		const JsonValue probe{ FindByName(types, "ZenManaged.SelfTest.SubclassOfProbeScript") };
		ASSERT_TRUE(probe.IsValid());
		const JsonValue choice{ FindByName(probe[u8"fields"], "Choice") };
		ASSERT_TRUE(choice.IsValid());
		EXPECT_EQ(AsStd(choice[u8"kind"]), "TypeRef");
		EXPECT_EQ(AsStd(choice[u8"baseType"]), "ZenManaged.SelfTest.SubclassProbeRoot");
		const JsonValue choices{ FindByName(probe[u8"fields"], "Choices") };
		ASSERT_TRUE(choices.IsValid());
		EXPECT_EQ(AsStd(choices[u8"element"][u8"kind"]), "TypeRef");

		// 候補階層: 根は super を持たない class record(isClass)、中間は作れない、葉は実際の基底を super にする。
		const JsonValue root{ FindByName(types, "ZenManaged.SelfTest.SubclassProbeRoot") };
		ASSERT_TRUE(root.IsValid());
		EXPECT_FALSE(root.HasMember(u8"super"));
		EXPECT_TRUE(root[u8"isClass"].AsBool(false));
		EXPECT_TRUE(root[u8"constructible"].AsBool(false));
		const JsonValue middle{ FindByName(types, "ZenManaged.SelfTest.SubclassProbeAbstract") };
		ASSERT_TRUE(middle.IsValid());
		EXPECT_EQ(AsStd(middle[u8"super"]), "ZenManaged.SelfTest.SubclassProbeRoot");
		EXPECT_FALSE(middle[u8"constructible"].AsBool(true));
		const JsonValue leaf{ FindByName(types, "ZenManaged.SelfTest.SubclassProbeLeaf") };
		ASSERT_TRUE(leaf.IsValid());
		EXPECT_EQ(AsStd(leaf[u8"super"]), "ZenManaged.SelfTest.SubclassProbeAbstract");
		EXPECT_TRUE(leaf[u8"constructible"].AsBool(false));
		ASSERT_TRUE(leaf[u8"formerNames"].IsArray());
		EXPECT_EQ(AsStd(leaf[u8"formerNames"][0]), "ZenManaged.SelfTest.SubclassProbeOldLeaf");

		std::error_code ignored{};
		std::filesystem::remove(path, ignored);
	}

	TEST(ScriptSubclassOfTest, ScriptAttachedByFormerNameRunsAsRenamedType)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		constexpr char8_t kOldName[]{ u8"ZenManaged.SelfTest.OldFormerNameProbe" };
		EXPECT_TRUE(sink->IsScriptType(StringView{ kOldName })); // 旧名もスクリプト型として振り分けられる

		const EntityHandle id{ world.CreateEntity("renamed") };
		world.GetEntity(id)->AddComponent(new TransformComponent());
		sink->OnScriptAttached(id, StringView{ kOldName }, {});
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.016f, .frameNumber = 1 });
		EXPECT_FLOAT_EQ(world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX(), 7.0f);

		sink->OnScriptDetached(id, StringView{ kOldName }); // 外すときも旧名で来る
		host.Shutdown();
	}
}
