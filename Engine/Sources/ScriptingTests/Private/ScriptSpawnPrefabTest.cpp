#include <ZnEngine/Entity/ComponentValues.h> // WriteComponentValues(cooked の値 = ZTFS v2)
#include <ZnEngine/Entity/PrefabInstantiator.h> // kCookedEntitiesMagic / Version
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>

#include <memory>
#include <vector>
#include <utility>
#include "ScriptTestManagedDirectory.h"

// C# の ZWorld.SpawnPrefab を実 CoreCLR 経由で検証する: スクリプトが AssetRef(固定 Guid)で spawn し、
// C++ 側が World に実体化されたエンティティ(名前+ルート TRS)を観測する。
// prefab は procedural ResPrefab(cooked 'ZPFB' をテストが書く)として ResourceManager へ登録する。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.SpawnPrefabProbeScript" };
		constexpr Guid kPrefabGuid{ 0xFAB, 0x1 }; // C# SpawnPrefabProbeScript.PrefabRef と一致

		[[nodiscard]] std::vector<std::byte> BuildCookedPrefab()
		{
			BinaryWriter writer{ 3 };
			uint32_t magic{ kCookedEntitiesMagic }; // 'ZPFB'
			uint32_t version{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2(PrefabInstantiator.h)
			uint32_t dependencyCount{ 0 };
			uint32_t entityCount{ 1 };
			writer(magic, version, dependencyCount, entityCount);
			uint64_t localId{ 1 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{ u8"spawned-from-script" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 1 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String transformType{ u8"TransformComponent" };
			uint64_t componentLocalId{ 0 }; // 参照されない
			writer(transformType, componentLocalId);
			TransformComponent transform{};
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
			const Span<const std::byte> data{ writer.GetData() };
			return std::vector<std::byte>{ data.begin(), data.end() };
		}
	}

	TEST(ScriptSpawnPrefabTest, ScriptSpawnsCookedPrefabIntoWorld)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		ResourceManager resources{};
		host.SetResourceManager(resources);
		{
			ResPrefab prefab{};
			prefab.SetSourceGuid(kPrefabGuid);
			const std::vector<std::byte> cooked{ BuildCookedPrefab() };
			prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });
			(void)resources.AddProcedural<ResPrefab>(std::move(prefab)); // 行は Ready(LoadSync 即時)
		}

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle scriptEntity{ world.CreateEntity("spawner") };
			sink->OnScriptAttached(scriptEntity, StringView{ kProbeType }, {});
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			// spawn されたルートが World に居て、渡した TRS が適用されている。
			Entity* spawned{ nullptr };
			for (const EntityHandle rootId : world.Roots())
			{
				Entity* root{ world.GetEntity(rootId) };
				if (root != nullptr && root->GetName() == "spawned-from-script")
				{
					spawned = root;
				}
			}
			ASSERT_NE(spawned, nullptr);
			EXPECT_FLOAT_EQ(spawned->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX(), 5.0f);

			// 2 フレーム目は spawn しない(_spawned ガード)。
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 2 });
			int spawnedCount{ 0 };
			for (const EntityHandle rootId : world.Roots())
			{
				Entity* root{ world.GetEntity(rootId) };
				if (root != nullptr && root->GetName() == "spawned-from-script")
				{
					++spawnedCount;
				}
			}
			EXPECT_EQ(spawnedCount, 1);

			sink->OnScriptDetached(scriptEntity, StringView{ kProbeType });
		}
		host.Shutdown();
	}
}
