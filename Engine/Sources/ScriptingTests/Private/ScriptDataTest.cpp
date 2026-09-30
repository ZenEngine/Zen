#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Assets/ResScriptData.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnJson/JsonDocument.h>
#include <ZnCore/Windows/WindowsWrapper.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include <ZenTesting/TempDirectory.h>

// ScriptData(ScriptData.md §4)を実 CoreCLR 経由で検証する: ResScriptData(型名 + ZTFS の値)を ScriptDataRef<T> から
// C# のインスタンスとして読める(値の適用・型参照の解決・アセットごとの共有)。schema にクラス階層と参照の型制約が出る。
// C# 側は SelfTest/ScriptDataProbeScript.cs。
namespace zen::test
{
	namespace
	{
		constexpr Guid kDataGuid{ 0xDA7A, 0x5 };
		constexpr uint8_t kWireVarIntSigned{ 2 };
		constexpr uint8_t kWireString{ 6 };
		constexpr uint8_t kWireAssetRef{ 10 };

		void AppendVarint(std::vector<uint8_t>& bytes, uint64_t value)
		{
			while (value >= 0x80)
			{
				bytes.push_back(static_cast<uint8_t>(value | 0x80));
				value >>= 7;
			}
			bytes.push_back(static_cast<uint8_t>(value));
		}

		/** ZTFS v2 の最小ライタ(StructValueTaggedCodec と同じビット規約)。 */
		struct ZtfsDocument final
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

			void Int(const std::string& name, const int64_t value)
			{
				std::vector<uint8_t> encoded{};
				AppendVarint(encoded, (static_cast<uint64_t>(value) << 1) ^ static_cast<uint64_t>(value >> 63)); // zigzag
				Field(name, kWireVarIntSigned, encoded);
			}

			void Text(const std::string& name, const std::string& value)
			{
				Field(name, kWireString, std::vector<uint8_t>{ value.begin(), value.end() });
			}

			void Asset(const std::string& name, const Guid& id)
			{
				std::vector<uint8_t> encoded(16);
				std::memcpy(encoded.data(), &id.low, 8);
				std::memcpy(encoded.data() + 8, &id.high, 8);
				Field(name, kWireAssetRef, encoded);
			}

			[[nodiscard]] std::vector<std::byte> Bytes() const
			{
				std::vector<std::byte> result(bytes.size());
				std::memcpy(result.data(), bytes.data(), bytes.size());
				return result;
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

	TEST(ScriptDataTest, ScriptDataRefLoadsSharedInstanceWithAppliedValues)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		ResourceManager resources{};
		host.SetResourceManager(resources);
		{
			ZtfsDocument values{};
			values.Int("Count", 5);
			values.Text("Label", "hello");
			values.Text("Kind", "ZenManaged.SelfTest.SubclassProbeLeaf");
			ResScriptData data{};
			data.SetSourceGuid(kDataGuid);
			data.SetData(u8"ZenManaged.SelfTest.ProbeDefinition", values.Bytes());
			ASSERT_TRUE(resources.AddProcedural<ResScriptData>(std::move(data)));
		}

		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle id{ world.CreateEntity("probe") };
		world.GetEntity(id)->AddComponent(new TransformComponent());
		ZtfsDocument blob{};
		blob.Asset("Data", kDataGuid);
		const std::vector<std::byte> fields{ blob.Bytes() };
		sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.ScriptDataProbeScript" },
			Span<const std::byte>{ fields.data(), fields.size() });
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.016f, .frameNumber = 1 });

		const TransformComponent* const transform{ world.GetEntity(id)->FindComponentByType<TransformComponent>() };
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetX(), 5.0f); // Count
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 1.0f); // Label
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetZ(), 1.0f); // アセットごとに共有
		EXPECT_FLOAT_EQ(transform->GetLocalScale().GetX(), 2.0f);       // 型参照の値も適用・解決される

		sink->OnScriptDetached(id, StringView{ u8"ZenManaged.SelfTest.ScriptDataProbeScript" });
		host.Shutdown();
	}

	TEST(ScriptDataTest, SchemaCarriesScriptDataHierarchyAndReferenceConstraint)
	{
		const ScopedEnvironment includeSelfTest{ L"ZEN_SCRIPT_SCHEMA_SELFTEST" };
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		const zen::test::TempDirectory scratch{ "zen-script-schema-scriptdata" };
		const std::filesystem::path path{ scratch / "zen-script-schema-scriptdata.json" };
		ASSERT_TRUE(host.WriteSchemaJson(path.u8string().c_str()));
		host.Shutdown();

		std::ifstream stream{ path, std::ios::binary };
		std::stringstream buffer{};
		buffer << stream.rdbuf();
		const std::string text{ buffer.str() };
		JsonDocument document{};
		ASSERT_TRUE(document.Parse(StringView{ reinterpret_cast<const char8_t*>(text.data()), text.size() }));
		const JsonValue types{ document.Root()[u8"types"] };

		// 根 ScriptData: super を持たない作れない class。派生は継承で登録され、実際の基底を super にする。
		const JsonValue root{ FindByName(types, "ZenManaged.ScriptData") };
		ASSERT_TRUE(root.IsValid());
		EXPECT_TRUE(root[u8"isClass"].AsBool(false));
		EXPECT_FALSE(root[u8"constructible"].AsBool(true));
		const JsonValue definition{ FindByName(types, "ZenManaged.SelfTest.ProbeDefinition") };
		ASSERT_TRUE(definition.IsValid());
		EXPECT_EQ(AsStd(definition[u8"super"]), "ZenManaged.ScriptData");
		EXPECT_TRUE(definition[u8"constructible"].AsBool(false));
		EXPECT_TRUE(FindByName(definition[u8"fields"], "Count").IsValid());
		const JsonValue derived{ FindByName(types, "ZenManaged.SelfTest.DerivedProbeDefinition") };
		ASSERT_TRUE(derived.IsValid());
		EXPECT_EQ(AsStd(derived[u8"super"]), "ZenManaged.SelfTest.ProbeDefinitionBase");
		EXPECT_EQ(AsStd(derived[u8"createMenu"]), "Tests/Derived Probe Definition");
		const JsonValue middle{ FindByName(types, "ZenManaged.SelfTest.ProbeDefinitionBase") };
		ASSERT_TRUE(middle.IsValid());
		EXPECT_FALSE(middle[u8"constructible"].AsBool(true));

		// 参照: ResourceRef(Zen.ScriptData)+ クラスの型制約。
		const JsonValue probe{ FindByName(types, "ZenManaged.SelfTest.ScriptDataProbeScript") };
		ASSERT_TRUE(probe.IsValid());
		const JsonValue data{ FindByName(probe[u8"fields"], "Data") };
		ASSERT_TRUE(data.IsValid());
		EXPECT_EQ(AsStd(data[u8"kind"]), "ResourceRef");
		EXPECT_EQ(data[u8"resourceTypeId"].AsInt64(), static_cast<int64_t>(ResScriptData::kTypeId.value));
		EXPECT_EQ(AsStd(data[u8"scriptDataType"]), "ZenManaged.SelfTest.ProbeDefinition");

		std::error_code ignored{};
		std::filesystem::remove(path, ignored);
	}
}
