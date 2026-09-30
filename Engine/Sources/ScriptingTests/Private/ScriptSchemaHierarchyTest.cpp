#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnJson/JsonDocument.h>
#include <ZnCore/Windows/WindowsWrapper.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <ZenTesting/TempDirectory.h>

// スクリプト型 schema(<Project>/Intermediate/Reflection/scripts.schema.json と同じ出力)が C# の継承関係を運ぶことを
// 実 CoreCLR 経由で検証する(ScriptData.md §1)。SelfTest の SchemaProbeBase(抽象)→ SchemaProbeDerived を使う。
namespace zen::test
{
	namespace
	{
		/** schema の types から名前の一致する record を探す(無ければ無効値)。 */
		[[nodiscard]] JsonValue FindRecord(const JsonValue& types, const std::string_view name)
		{
			for (size_t i = 0; i < types.Size(); ++i)
			{
				const JsonValue record{ types[i] };
				const StringView recordName{ record[u8"name"].AsString() };
				if (std::string_view{ reinterpret_cast<const char*>(recordName.data()), recordName.size() } == name)
				{
					return record;
				}
			}
			return JsonValue{};
		}

		[[nodiscard]] std::string AsStd(const JsonValue& value)
		{
			const StringView text{ value.AsString() };
			return std::string{ reinterpret_cast<const char*>(text.data()), text.size() };
		}

		[[nodiscard]] JsonValue FindField(const JsonValue& fields, const std::string_view name)
		{
			for (size_t i = 0; i < fields.Size(); ++i)
			{
				if (AsStd(fields[i][u8"name"]) == name)
				{
					return fields[i];
				}
			}
			return JsonValue{};
		}

		/** 環境変数をテストの間だけ立てる(CoreCLR はプロセスの環境ブロックを読む)。 */
		struct ScopedEnvironment final
		{
			explicit ScopedEnvironment(const wchar_t* name) : _name{ name } { ::SetEnvironmentVariableW(_name, L"1"); }
			~ScopedEnvironment() { ::SetEnvironmentVariableW(_name, nullptr); }
			ScopedEnvironment(const ScopedEnvironment&) = delete;
			ScopedEnvironment& operator=(const ScopedEnvironment&) = delete;
			const wchar_t* _name;
		};
	}

	TEST(ScriptSchemaHierarchyTest, RecordsCarryRealSuperChainAndInheritedDefaults)
	{
		const ScopedEnvironment includeSelfTest{ L"ZEN_SCRIPT_SCHEMA_SELFTEST" };
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		const zen::test::TempDirectory scratch{ "zen-script-schema-hierarchy" };
		const std::filesystem::path path{ scratch / "zen-script-schema-hierarchy.json" };
		ASSERT_TRUE(host.WriteSchemaJson(path.u8string().c_str()));
		host.Shutdown();

		std::ifstream stream{ path, std::ios::binary };
		std::stringstream buffer{};
		buffer << stream.rdbuf();
		const std::string text{ buffer.str() };
		JsonDocument document{};
		ASSERT_TRUE(document.Parse(StringView{ reinterpret_cast<const char8_t*>(text.data()), text.size() }));
		const JsonValue types{ document.Root()[u8"types"] };
		ASSERT_TRUE(types.IsArray());

		// 派生: super = 実際の基底。自分が宣言したフィールドだけを持ち、継承フィールドの既定値は inheritedDefaults。
		const JsonValue derived{ FindRecord(types, "ZenManaged.SelfTest.SchemaProbeDerived") };
		ASSERT_TRUE(derived.IsValid());
		EXPECT_EQ(AsStd(derived[u8"super"]), "ZenManaged.SelfTest.SchemaProbeBase");
		EXPECT_TRUE(derived[u8"constructible"].AsBool(false));
		const JsonValue derivedFields{ derived[u8"fields"] };
		ASSERT_EQ(derivedFields.Size(), 1u);
		EXPECT_EQ(AsStd(derivedFields[0][u8"name"]), "DerivedValue");
		EXPECT_EQ(derivedFields[0][u8"default"].AsInt64(), 2);
		const JsonValue inherited{ derived[u8"inheritedDefaults"] };
		ASSERT_TRUE(inherited.IsArray());
		const JsonValue baseValue{ FindField(inherited, "BaseValue") };
		ASSERT_TRUE(baseValue.IsValid());
		EXPECT_DOUBLE_EQ(baseValue[u8"default"].AsDouble(), 5.0); // 派生のコンストラクタが上書きした値
		EXPECT_FALSE(FindField(inherited, "BaseName").IsValid()); // 文字列は既定値を出さない(C++ SchemaDump と同じ)

		// 抽象の中間基底: 作れない record。宣言したフィールドだけ・既定値なし。super は Component の直下 = EntityComponent。
		const JsonValue base{ FindRecord(types, "ZenManaged.SelfTest.SchemaProbeBase") };
		ASSERT_TRUE(base.IsValid());
		EXPECT_EQ(AsStd(base[u8"super"]), "EntityComponent");
		EXPECT_FALSE(base[u8"constructible"].AsBool(true));
		const JsonValue baseFields{ base[u8"fields"] };
		EXPECT_EQ(baseFields.Size(), 2u);
		EXPECT_TRUE(FindField(baseFields, "BaseValue").IsValid());
		EXPECT_FALSE(FindField(baseFields, "BaseValue").HasMember(u8"default"));
		EXPECT_TRUE(FindField(baseFields, "BaseName").IsValid());

		// Component の直下の型は従来どおり super = EntityComponent。
		const JsonValue direct{ FindRecord(types, "ZenManaged.SelfTest.SelfTestScript") };
		ASSERT_TRUE(direct.IsValid());
		EXPECT_EQ(AsStd(direct[u8"super"]), "EntityComponent");

		std::error_code ignored{};
		std::filesystem::remove(path, ignored);
	}
}
