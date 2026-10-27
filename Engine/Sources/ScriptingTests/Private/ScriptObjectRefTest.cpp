#include <gtest/gtest.h>

#include <algorithm>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/ComponentValues.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnCore/Strings/String.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>
#include "ScriptTestManagedDirectory.h"

// オブジェクト参照プロパティを C# スクリプトで受ける(Docs/Design/EntityReference.md §2)。
// C++ の TComponentHandle<T> / EntityHandle に当たるものを、C# では**オブジェクトの参照**
// (PointLightComponent / Entity)で持つ。値はスクリプトの ZTFS blob の中に wire ObjectRef(16B = id の組)で入り、
// C++ は型を知らずに運ぶので、managed へ渡す前に blob の中の id を実行時ハンドルへ書き換える。
// ここでは cooked の spawn を端から端まで通す: 参照元(スクリプト)が**先**、参照先(ライト)が**後ろ**に並ぶ。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.ObjectRefProbeScript" };

		/** ZTFS v2 の最小ライター(C# StructValueTaggedCodec と同じ wire。参照と参照の配列だけ)。 */
		class ZtfsDoc final
		{
		public:
			ZtfsDoc()
			{
				const uint8_t header[]{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2
				_bytes.insert(_bytes.end(), std::begin(header), std::end(header));
			}

			ZtfsDoc& ObjectRef(const char* name, const uint64_t entityId, const uint64_t componentId)
			{
				Name(name);
				_bytes.push_back(16); // wire ObjectRef
				_bytes.push_back(16); // length
				Ids(entityId, componentId);
				return *this;
			}

			ZtfsDoc& EntityRefArray(const char* name, const std::vector<uint64_t>& entityIds)
			{
				Name(name);
				_bytes.push_back(8); // wire Array
				_bytes.push_back(static_cast<uint8_t>(1 + entityIds.size() * 18)); // count + (wire + length + 16B) × n
				_bytes.push_back(static_cast<uint8_t>(entityIds.size()));
				for (const uint64_t entityId : entityIds)
				{
					_bytes.push_back(16);
					_bytes.push_back(16);
					Ids(entityId, 0);
				}
				return *this;
			}

			[[nodiscard]] const std::vector<uint8_t>& Bytes() const noexcept { return _bytes; }

		private:
			void Name(const char* name)
			{
				const size_t length{ std::strlen(name) };
				_bytes.push_back(static_cast<uint8_t>(length));
				_bytes.insert(_bytes.end(), name, name + length);
			}
			void Ids(const uint64_t entityId, const uint64_t componentId)
			{
				const uint64_t ids[2]{ entityId, componentId };
				const auto* p{ reinterpret_cast<const uint8_t*>(ids) };
				_bytes.insert(_bytes.end(), p, p + sizeof(ids));
			}

			std::vector<uint8_t> _bytes{};
		};

		/**
		* cooked(v4): entity 1 = "switch"(Transform + スクリプト。参照は cooked local id)、entity 2 = "lamp"(PointLight = id 20)。
		* 参照先が後ろに並ぶ = スクリプトを読んだ時点では相手がまだ生成されていない。
		*/
		[[nodiscard]] std::vector<std::byte> BuildCooked()
		{
			BinaryWriter writer{ kCookedEntitiesVersion };
			uint32_t magic{ kCookedEntitiesMagic }; // 'ZPFB'
			uint32_t version{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2(PrefabInstantiator.h)
			uint32_t dependencyCount{ 0 };
			uint32_t entityCount{ 3 };
			writer(magic, version, dependencyCount, entityCount);
			{
				uint64_t localId{ 1 };
				uint64_t parentLocalId{ 0 };
				int32_t index{ 0 };
				String name{ u8"switch" };
				uint8_t visible{ 1 };
				uint32_t componentCount{ 2 };
				writer(localId, parentLocalId, index, name, visible, componentCount);

				String transformType{ u8"TransformComponent" };
				uint64_t transformId{ 10 };
				writer(transformType, transformId);
				TransformComponent transform{};
				{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }

				String anchorType{ u8"ScriptComponent" };
				uint64_t scriptId{ 11 };
				String scriptType{ kProbeType };
				ZtfsDoc doc{};
				doc.ObjectRef("Target", 2, 20)
					.ObjectRef("AnyLight", 2, 20)
					.ObjectRef("Anchor", 2, 0)
					.ObjectRef("Partner", 3, 32) // スクリプト型の参照。相手は**後から**取り付く。同型 2 個のうち **2 個目**(id 32)
					.EntityRefArray("Others", { 1, 2, 99 }); // 99 = cooked に居ない(参照なしになる)
				std::vector<uint8_t> fields{ doc.Bytes() };
				writer(anchorType, scriptId, scriptType, fields);
			}
			{
				uint64_t localId{ 2 };
				uint64_t parentLocalId{ 0 };
				int32_t index{ 1 };
				String name{ u8"lamp" };
				uint8_t visible{ 1 };
				uint32_t componentCount{ 1 };
				writer(localId, parentLocalId, index, name, visible, componentCount);

				String lightType{ u8"PointLightComponent" };
				uint64_t lightId{ 20 };
				writer(lightType, lightId);
				PointLightComponent light{};
				{ std::vector<std::byte> cookedFields{ WriteComponentValues(light) }; writer(cookedFields); }
			}
			{
				// entity 3 = "partner": Transform + 相手のスクリプト **× 2(同じ型。id 31 / 32)**。参照元(entity 1)より後ろ = 取り付けも後。
				uint64_t localId{ 3 };
				uint64_t parentLocalId{ 0 };
				int32_t index{ 2 };
				String name{ u8"partner" };
				uint8_t visible{ 1 };
				uint32_t componentCount{ 3 };
				writer(localId, parentLocalId, index, name, visible, componentCount);

				String transformType{ u8"TransformComponent" };
				uint64_t transformId{ 30 };
				writer(transformType, transformId);
				TransformComponent transform{};
				{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }

				for (const uint64_t scriptId : { uint64_t{ 31 }, uint64_t{ 32 } })
				{
					String anchorType{ u8"ScriptComponent" };
					uint64_t id{ scriptId };
					String scriptType{ u8"ZenManaged.SelfTest.ObjectRefPartnerScript" };
					std::vector<uint8_t> fields{};
					writer(anchorType, id, scriptType, fields);
				}
			}
			const Span<const std::byte> data{ writer.GetData() };
			return std::vector<std::byte>{ data.begin(), data.end() };
		}
	}

	TEST(ScriptObjectRefTest, TranslatesIdsInsideAnOpaqueDocument)
	{
		// アンカー(スクリプトの部品)の値を読む入口が、不透明な blob の中の参照だけを書き換える(managed 抜き):
		// id → { EntityHandle の raw, ComponentHandle の serial }。長さは変わらない。
		World world{};
		const EntityHandle lamp{ world.CreateEntity("lamp") };
		auto* light{ new PointLightComponent() };
		world.GetEntity(lamp)->AddComponent(light);
		EntityComponent* const anchor{ world.GetEntity(lamp)->CreateComponent(ComponentClass::Script(StringView{ u8"Game.Probe" })) };
		ASSERT_NE(anchor, nullptr);

		ObjectRefResolver lookup{};
		lookup.RegisterEntity(2, lamp);
		lookup.RegisterComponent(20, light->GetComponentHandle());

		ZtfsDoc doc{};
		doc.ObjectRef("Target", 2, 20).ObjectRef("Missing", 7, 70).EntityRefArray("Others", { 2, 99 });
		const std::vector<uint8_t> source{ doc.Bytes() };
		ASSERT_TRUE(ReadComponentValues(anchor, anchor->GetTypeInfo(),
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(source.data()), source.size() }, ComponentValueSource{ &lookup, nullptr }));
		const Span<const std::byte> stored{ static_cast<ScriptComponent*>(anchor)->GetFields() };
		std::vector<uint8_t> bytes(stored.size());
		std::memcpy(bytes.data(), stored.data(), stored.size());
		EXPECT_EQ(bytes.size(), source.size());

		const auto readIds = [&bytes](const size_t valueOffset)
		{
			uint64_t ids[2]{ 0, 0 };
			std::memcpy(ids, bytes.data() + valueOffset, sizeof(ids));
			return std::pair<uint64_t, uint64_t>{ ids[0], ids[1] };
		};
		// "Target": header 6 + nameLen 1 + name 6 + wire 1 + length 1 = 15
		EXPECT_EQ(readIds(15), (std::pair<uint64_t, uint64_t>{ lamp.raw, light->GetComponentHandle().serial }));
		// "Missing": 15 + 16 + (1 + 7 + 1 + 1) = 41 → 知らない id は 0(参照なし)
		EXPECT_EQ(readIds(41), (std::pair<uint64_t, uint64_t>{ 0, 0 }));

		// 読めない document は書き換えずにそのまま持たせる(不透明。読めるかは managed が決める)。
		const std::vector<std::byte> garbage(9, std::byte{ 0xFF });
		ASSERT_TRUE(ReadComponentValues(anchor, anchor->GetTypeInfo(), Span<const std::byte>{ garbage.data(), garbage.size() },
			ComponentValueSource{ &lookup, nullptr }));
		const Span<const std::byte> kept{ static_cast<ScriptComponent*>(anchor)->GetFields() };
		EXPECT_TRUE(std::equal(kept.begin(), kept.end(), garbage.begin(), garbage.end()));
	}

	TEST(ScriptObjectRefTest, CookedSpawnGivesScriptsObjectReferences)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.Subsystems().RegisterInstance<ScriptComponentSink>(host.CreateSink());
		ASSERT_TRUE(world.Subsystems().Initialize());

		ResourceManager resources{};
		ResPrefab prefab{};
		const std::vector<std::byte> cooked{ BuildCooked() };
		prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });

		// 同じ cooked を 2 回 spawn する: 各個体のスクリプトは**自分の側の**ライトを指す(cooked local id は個体間で同じ値)。
		const PrefabSpawnResult first{ SpawnLevel(world, resources, prefab) };
		const PrefabSpawnResult second{ SpawnLevel(world, resources, prefab) };
		ASSERT_EQ(first.entities.size(), 3u);
		ASSERT_EQ(second.entities.size(), 3u);

		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

		for (const PrefabSpawnResult* spawned : { &first, &second })
		{
			Entity* switchEntity{ world.GetEntity(spawned->entities[0]) };
			Entity* lampEntity{ world.GetEntity(spawned->entities[1]) };
			ASSERT_NE(switchEntity, nullptr);
			ASSERT_NE(lampEntity, nullptr);
			PointLightComponent* light{ lampEntity->FindComponentByType<PointLightComponent>() };
			ASSERT_NE(light, nullptr);

			// C#: `PointLightComponent? Target`(= TComponentHandle<PointLightComponent>)へラッパーが入り、書き込めた。
			EXPECT_FLOAT_EQ(light->GetIntensity(), 777.0f);
			// C#: `LightComponent? AnyLight`(基底型の制約)にも派生の PointLight が入る。
			EXPECT_FLOAT_EQ(light->GetColor().GetG(), 0.25f);
			// C#: `Entity Anchor`(= EntityHandle)。
			EXPECT_FALSE(lampEntity->IsVisible());
			EXPECT_TRUE(switchEntity->IsVisible());
			// C#: `ObjectRefPartnerScript? Partner`(スクリプト型の参照)。相手は参照元より**後に**取り付くが、取り付いた時点で
			// 結び直される(取り付け順に依らない)。各個体は自分の側の partner を呼ぶ。
			Entity* partnerEntity{ world.GetEntity(spawned->entities[2]) };
			ASSERT_NE(partnerEntity, nullptr);
			EXPECT_FLOAT_EQ(partnerEntity->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY(), 42.0f);
			// C#: `List<Entity> Others` = { 自分, lamp, 居ない } → 有効な参照は 2 つ。
			EXPECT_FLOAT_EQ(switchEntity->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX(), 2.0f);
			// C#: 値適用の 2 実装(reflection フォールバック / 生成コード)が参照について同じ意味論 = 各 4 項目すべて通過で 255。
			// 「変換した結果が null(相手が居ない)」は null を代入し、「変換できない」はメンバを触らない。
			EXPECT_FLOAT_EQ(switchEntity->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY(), 255.0f);
			// C#: 参照だけの結び直し(ComponentDescriptor.Rebind)の 2 実装の照合 = 255。空いている参照スロットだけが入り、
			// 参照でない値・構造体の隣の値・別の相手を指す参照・生きた相手を持つスロット・組み替えた List は触らない。
			EXPECT_FLOAT_EQ(switchEntity->FindComponentByType<TransformComponent>()->GetLocalScale().GetX(), 255.0f);
			// C#: 同じ Entity に同じスクリプト型が 2 個(個体として 2 個取れる / 参照は 2 個目を指す)+ ライフサイクル開始時点で
			// 後ろに並ぶ相手への参照が入っていた(全個体を作り、値と参照を入れてからライフサイクル)= 7。
			EXPECT_FLOAT_EQ(switchEntity->FindComponentByType<TransformComponent>()->GetLocalScale().GetY(), 7.0f);
			// C#: `Target.IsAlive()`(null でも消えた相手でもない)= 1。
			EXPECT_FLOAT_EQ(switchEntity->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 1.0f);
		}

		// 相手(lamp)を破棄する: C# の参照は **null にはならない**(破棄済みを null に見せる仕組みは持たない)が、
		// `IsAlive()` は偽になる。消えた相手への書き込みは無視される(例外にならない)。もう片方の個体は影響を受けない。
		world.DestroyEntityImmediate(first.entities[1]);
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 2 });
		EXPECT_FLOAT_EQ(world.GetEntity(first.entities[0])->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 0.0f);
		EXPECT_FLOAT_EQ(world.GetEntity(second.entities[0])->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 1.0f);

		// 後始末の順序はエンジンと同じ: sink を World から外す → ホストを止める(World の dtor は未 Deinitialize を check する)。
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
	TEST(ScriptObjectRefTest, PlayWorldRemapsReferencesToTheClonedEntities)
	{
		// 二世界 PIE: editor world のスクリプトが持つ参照(editor world のハンドル)は、game world へ移送されるとき
		// 複製先のハンドルへ付け替えられる。付け替えないと、play 中のスクリプトが editor world のライトを書き換えてしまう
		// (二つの World は別々の slot_map なので、同じ raw 値が game world の無関係な個体を指すこともあり得る)。
		World editorWorld{};
		TickScheduler scheduler{};
		ScriptHost host{ editorWorld, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };

			// 参照元を先に作る = 複製でも先に並ぶ。
			const EntityHandle switchId{ editorWorld.CreateEntity("switch") };
			editorWorld.GetEntity(switchId)->AddComponent(new TransformComponent());
			const EntityHandle padding{ editorWorld.CreateEntity("padding") }; // game world とハンドルの並びをずらす
			editorWorld.DestroyEntityImmediate(padding);
			const EntityHandle lampId{ editorWorld.CreateEntity("lamp") };
			auto* editorLight{ new PointLightComponent() };
			editorWorld.GetEntity(lampId)->AddComponent(editorLight);
			const float baseIntensity{ editorLight->GetIntensity() };

			// managed へ届く blob は**実行時ハンドル**(id からの変換は済んでいる前提 = SceneSync / cooked の受け側がやる)。
			ZtfsDoc doc{};
			doc.ObjectRef("Target", lampId.raw, editorLight->GetComponentHandle().serial);
			const std::vector<uint8_t>& bytes{ doc.Bytes() };
			sink->OnScriptAttached(switchId, StringView{ kProbeType },
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(bytes.data()), bytes.size() });

			World gameWorld{};
			const std::vector<EntityHandleRemap> remap{ CloneWorld(editorWorld, gameWorld) };
			EntityHandle gameLampId{};
			for (const EntityHandleRemap& pair : remap)
			{
				if (pair.src == lampId) { gameLampId = pair.dst; }
			}
			ASSERT_NE(gameLampId, EntityHandle{});
			PointLightComponent* gameLight{ gameWorld.GetEntity(gameLampId)->FindComponentByType<PointLightComponent>() };
			ASSERT_NE(gameLight, nullptr);

			host.EnterPlay(gameWorld, remap);
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			EXPECT_FLOAT_EQ(gameLight->GetIntensity(), 777.0f);            // game world のライトへ書いた
			EXPECT_FLOAT_EQ(editorLight->GetIntensity(), baseIntensity);   // editor world のライトは触られない

			host.ExitPlay();
			host.SetPlayMode(true); // managed の play 状態はプロセス内で持ち越される。後続のテストの既定(play)へ戻す
		}
		host.Shutdown();
	}
}
