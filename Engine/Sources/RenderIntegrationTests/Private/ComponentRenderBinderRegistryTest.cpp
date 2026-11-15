#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Components/LightComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <gtest/gtest.h>

// binder 登録簿の型解決: 完全一致優先 → 基底チェーン。登録の無い型は -1。
// グローバル登録簿を触るので、各テストの末尾でエンジン標準登録へ戻す。
namespace zen::test
{
	namespace
	{
		std::unique_ptr<IComponentRenderBinder> NullFactory(const RenderBindContext&)
		{
			return nullptr;
		}

		struct RestoreEngineRegistry final
		{
			~RestoreEngineRegistry()
			{
				ComponentRenderBinderRegistry::Get().Clear();
				RegisterEngineComponentRenderBinders();
			}
		};
	}

	TEST(ComponentRenderBinderRegistry, ResolvesDerivedTypesThroughBaseRegistration)
	{
		RestoreEngineRegistry restore{};
		ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		registry.Clear();
		registry.Register(LightComponent::StaticTypeInfo(), &NullFactory);

		// 基底で 1 件登録 → 派生 3 種が全て同じ index に解決する。
		EXPECT_EQ(registry.FindIndex(LightComponent::StaticTypeInfo()), 0);
		EXPECT_EQ(registry.FindIndex(PointLightComponent::StaticTypeInfo()), 0);
		EXPECT_EQ(registry.FindIndex(SpotLightComponent::StaticTypeInfo()), 0);
		// 無関係の型は未登録。
		EXPECT_EQ(registry.FindIndex(StaticMeshComponent::StaticTypeInfo()), -1);
		EXPECT_EQ(registry.FindIndex(TransformComponent::StaticTypeInfo()), -1);
	}

	TEST(ComponentRenderBinderRegistry, ExactMatchWinsOverBaseMatch)
	{
		RestoreEngineRegistry restore{};
		ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		registry.Clear();
		registry.Register(LightComponent::StaticTypeInfo(), &NullFactory);      // index 0
		registry.Register(PointLightComponent::StaticTypeInfo(), &NullFactory); // index 1(専用)

		EXPECT_EQ(registry.FindIndex(PointLightComponent::StaticTypeInfo()), 1); // 専用が勝つ
		EXPECT_EQ(registry.FindIndex(SpotLightComponent::StaticTypeInfo()), 0);  // 基底へフォールバック
	}

	TEST(ComponentRenderBinderRegistry, ReRegisteringSameTypeOverwritesInPlaceAndBumpsGeneration)
	{
		RestoreEngineRegistry restore{};
		ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		registry.Clear();
		const uint32_t base{ registry.Generation() };
		registry.Register(LightComponent::StaticTypeInfo(), &NullFactory);
		EXPECT_EQ(registry.Count(), 1u);
		EXPECT_GT(registry.Generation(), base);
		const uint32_t afterFirst{ registry.Generation() };
		registry.Register(LightComponent::StaticTypeInfo(), &NullFactory); // 上書き(件数不変・世代は進む)
		EXPECT_EQ(registry.Count(), 1u);
		EXPECT_GT(registry.Generation(), afterFirst);
	}

	TEST(ComponentRenderBinderRegistry, EngineRegistrationCoversAllRenderableComponentTypes)
	{
		RestoreEngineRegistry restore{};
		ComponentRenderBinderRegistry& registry{ ComponentRenderBinderRegistry::Get() };
		registry.Clear();
		RegisterEngineComponentRenderBinders();
		EXPECT_EQ(registry.Count(), 23u); // Groom/StaticMesh/Skinned/Light/Sky/SkyLight(SkyLight.md)/Wind(Foliage.md M4)/Clouds/Fog/FogVolume/Probe/Decal/Effect/Terrain/TerrainSpline(川/道)/Ocean/FoliageScatter/FoliagePainted/PlacedInstances/Biome + PostProcessVolume/Camera/PostProcessEffect
		EXPECT_GE(registry.FindIndex(PointLightComponent::StaticTypeInfo()), 0);
		EXPECT_GE(registry.FindIndex(StaticMeshComponent::StaticTypeInfo()), 0);
		EXPECT_GE(registry.FindIndex(EffectComponent::StaticTypeInfo()), 0);
		EXPECT_EQ(registry.FindIndex(TransformComponent::StaticTypeInfo()), -1);
		// 冪等: もう一度呼んでも増えない。
		RegisterEngineComponentRenderBinders();
		EXPECT_EQ(registry.Count(), 23u);
	}
}
