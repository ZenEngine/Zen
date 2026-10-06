#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Misc/Guid.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// C# の生成コンポーネントアクセサ(NativeComponents.g.cs)を実 CoreCLR 経由で検証する。
// スクリプト(ComponentAccessProbeScript)が GetComponent<T> の型付きプロパティで native コンポーネントを
// 書き換え、C++ 側の typed アクセサで観測する ── typeId/fieldId(FNV-1a32)と値レイアウトが
// C++/C#/生成器の 3 者で一致していることの端から端の証明。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.ComponentAccessProbeScript" };

		class ScriptComponentAccessTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_host = std::make_unique<ScriptHost>(_world, _scheduler);
				if (!_host->Initialize(zen::test::ScriptTestHostDesc()))
				{
					_host.reset();
					FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
				}
				_sink = _host->CreateSink();
			}

			void TearDown() override
			{
				_sink.reset();
				if (_host)
				{
					_host->Shutdown();
					_host.reset();
				}
			}

			void TickUpdate(float deltaSeconds)
			{
				_scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = ++_frame });
			}

			World _world{};
			TickScheduler _scheduler{};
			std::unique_ptr<ScriptHost> _host{};
			std::unique_ptr<ScriptComponentSink> _sink{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(ScriptComponentAccessTest, GeneratedAccessorsReadAndWriteNativeComponents)
	{
		const EntityHandle id{ _world.CreateEntity("component-access") };
		Entity* entity{ _world.GetEntity(id) };
		entity->AddComponent(new TransformComponent());
		auto* light{ new PointLightComponent() };
		auto* probe{ new ReflectionProbeComponent() };
		auto* mesh{ new StaticMeshComponent() };
		entity->AddComponent(light);
		entity->AddComponent(probe);
		entity->AddComponent(mesh);
		const float baseIntensity{ light->GetIntensity() };

		_sink->OnScriptAttached(id, StringView{ kProbeType }, {});
		TickUpdate(1.0f / 60.0f);

		// C#: light.Intensity += 100(get→加算→set の往復=読みと書きの両方が正しい)。
		EXPECT_FLOAT_EQ(light->GetIntensity(), baseIntensity + 100.0f);
		// C#: GetComponent<LightComponent>()(基底型の多相一致)経由で PointLight の基底フィールドへ書けた。
		EXPECT_FLOAT_EQ(light->GetColor().GetG(), 0.5f);
		// C#: enum(uint8 基底)と Vector3f struct の書き込み。
		EXPECT_EQ(probe->GetShape(), ReflectionProbeShape::Box);
		EXPECT_FLOAT_EQ(probe->GetBoxExtents().GetY(), 8.0f);
		// C#: BoxExtents.X = GetComponents().Length(native 4: Transform/PointLight/Probe/StaticMesh + script 1)。
		EXPECT_FLOAT_EQ(probe->GetBoxExtents().GetX(), 5.0f);
		// C#: AssetRef(ResourceRef 専用経路=SetResourceId 経由)。
		EXPECT_EQ(mesh->Mesh().GetResourceId(), (Guid{ 0xAB, 0xCD }));

		// 2 フレーム目: Intensity はさらに +100、Mesh は IsValid ガードで再代入されない。
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(light->GetIntensity(), baseIntensity + 200.0f);
		EXPECT_EQ(mesh->Mesh().GetResourceId(), (Guid{ 0xAB, 0xCD }));

		_sink->OnScriptDetached(id, StringView{ kProbeType });
	}

	TEST_F(ScriptComponentAccessTest, RequireComponentAttributeAutoAddsAcrossBoundary)
	{
		// C# [RequireComponent<PointLightComponent>] → native PointLight 自動追加 → C++
		// ZNCLASS(RequireComponent = TransformComponent) がカスケードして Transform も生える 2 段連鎖。
		const EntityHandle id{ _world.CreateEntity("require-probe") };
		Entity* entity{ _world.GetEntity(id) };
		ASSERT_EQ(entity->FindComponentByType<TransformComponent>(), nullptr); // 素のエンティティから開始

		_sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.RequireComponentProbeScript" }, {});

		PointLightComponent* light{ entity->FindComponentByType<PointLightComponent>() };
		ASSERT_NE(light, nullptr);
		EXPECT_FLOAT_EQ(light->GetIntensity(), 777.0f); // OnAddedToWorld 時点で解決済み=書けた
		EXPECT_NE(entity->FindComponentByType<TransformComponent>(), nullptr);

		_sink->OnScriptDetached(id, StringView{ u8"ZenManaged.SelfTest.RequireComponentProbeScript" });
	}
}
