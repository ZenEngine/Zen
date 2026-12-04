#include <cstddef>
#include <cstdint>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnAsset/AssetFile.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>
#include <ZenTesting/TempDirectory.h>
#include "ScriptTestManagedDirectory.h"

// Dynamic Material Instance の C# 境界(interop v33)の実 CoreCLR 往復: C++ が親マテリアル(golden blob。Roughness=0.5 / Tint=(1,0,0))
// を ResourceManager にロードし、StaticMeshComponent 付きの "mesh" を用意する。DynamicMaterialProbeScript(別 entity=reporter)が
// MeshComponent.CreateAndSetMaterialInstanceDynamicFromMaterial / MaterialInstanceDynamic の API を一巡してビットフラグを自分の X へ書く。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.DynamicMaterialProbeScript" };
		constexpr Guid kParentGuid{ 0xD1A1, 0x1 };

		// MaterialProductBlobTest と同じ golden blob。
		constexpr char kGoldenHex[] =
			"505A52422237E4939800000020020000A800000008000000000000000100000002000000B0000000020000004001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000090010000000000009001000003000000000000000000000000000000000000002002000000000000200200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB0000000000003001000006000000010002020000000000000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000360100000600000003020000000000000000000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09800100000900000000000000010000001817161514131211201F1E1D1C1B1A1989010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";

		std::vector<std::byte> FromHex(const char* hex)
		{
			const size_t length{ std::strlen(hex) };
			std::vector<std::byte> bytes{};
			auto nibble = [](char c) -> uint8_t
			{
				return c >= 'A' ? static_cast<uint8_t>(c - 'A' + 10) : static_cast<uint8_t>(c - '0');
			};
			for (size_t i = 0; i + 1 < length; i += 2)
			{
				bytes.push_back(static_cast<std::byte>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
			}
			return bytes;
		}

		bool WriteParentMaterial(const std::filesystem::path& dir, std::u8string& outPath)
		{
			const std::vector<std::byte> payload{ FromHex(kGoldenHex) };
			std::vector<std::vector<std::byte>> storage{};
			std::vector<std::byte> block(32);
			const float values[4]{ 0.5f, 1.0f, 0.0f, 0.0f }; // Roughness / Tint.rgb
			std::memcpy(block.data(), values, sizeof(values));
			storage.push_back(std::move(block));
			for (int i = 1; i < 9; ++i)
			{
				storage.push_back(std::vector<std::byte>(8, static_cast<std::byte>(0x40 + i)));
			}
			std::vector<Span<const std::byte>> bulks{};
			for (const auto& b : storage) { bulks.emplace_back(b.data(), b.size()); }
			AssetFileHeader header{};
			header.assetGuid = kParentGuid;
			header.assetTypeId = ResMaterial::kTypeId;
			header.schemaVersion = ProductTraits<MaterialProduct>::kVersion;
			header.isProduct = true;
			outPath = (dir / "parent.znasset").u8string();
			return SaveAssetFile(outPath.c_str(), header, Span<const std::byte>{ payload.data(), payload.size() },
				Span<const Span<const std::byte>>{ bulks.data(), bulks.size() });
		}
	}

	TEST(ScriptDynamicMaterialTest, ScriptCreatesAndEditsDynamicMaterialInstances)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		const zen::test::TempDirectory scratch{ "zen_script_dmi" };
		const std::filesystem::path dir{ scratch.Path() };
		ResourceManager resources{};
		resources.RegisterResourceType<ResMaterial>();
		host.SetResourceManager(resources);
		std::u8string path{};
		ASSERT_TRUE(WriteParentMaterial(dir, path));
		resources.RegisterAssetPath(ResourceId{ kParentGuid }, path);
		const TResourcePtr<ResMaterial> parent{ resources.LoadSync<ResMaterial>(ResourceId{ kParentGuid }) };
		ASSERT_TRUE(parent.IsValid());

		const EntityHandle meshId{ world.CreateEntity("mesh") };
		world.GetEntity(meshId)->AddComponent(new TransformComponent{});
		world.GetEntity(meshId)->AddComponent(new StaticMeshComponent{}); // メッシュ資産なし = slot 数は上書き表の長さ

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle reporter{ world.CreateEntity("dmi-reporter") };
			world.GetEntity(reporter)->AddComponent(new TransformComponent{});
			sink->OnScriptAttached(reporter, StringView{ kProbeType }, {});

			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			const TransformComponent* const reporterTransform{
				world.GetEntity(reporter)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(reporterTransform, nullptr);
			// 255 = 全境界が期待どおり(内訳は DynamicMaterialProbeScript のコメント)。
			EXPECT_EQ(static_cast<int>(reporterTransform->GetLocalTranslation().GetX()), 255);

			// C++ 側から見える結果: slot 0 の上書きが動的インスタンス(親 = kParentGuid)で、値は Copy 後の 1.0。
			const StaticMeshComponent* const mesh{ world.GetEntity(meshId)->FindComponentByType<StaticMeshComponent>() };
			ASSERT_NE(mesh, nullptr);
			ASSERT_EQ(mesh->OverrideMaterials().Num(), 1u);
			const TResourcePtr<ResMaterial> slot{ resources.TryGet<ResMaterial>(ResourceId{ mesh->OverrideMaterials()[0].GetResourceId() }) };
			ASSERT_TRUE(slot.IsValid());
			EXPECT_TRUE(slot->IsDynamicInstance());
			EXPECT_EQ(slot->DynamicParentId(), kParentGuid);
			float roughness{};
			ASSERT_TRUE(slot->GetScalarParameterValue(StringView{ u8"Roughness" }, roughness));
			EXPECT_FLOAT_EQ(roughness, 1.0f);
			// 親は不変。
			ASSERT_TRUE(parent->GetScalarParameterValue(StringView{ u8"Roughness" }, roughness));
			EXPECT_FLOAT_EQ(roughness, 0.5f);

			sink->OnScriptDetached(reporter, StringView{ kProbeType });
		}
		host.Shutdown();
		std::error_code ec{};
		std::filesystem::remove_all(dir, ec);
	}
}
