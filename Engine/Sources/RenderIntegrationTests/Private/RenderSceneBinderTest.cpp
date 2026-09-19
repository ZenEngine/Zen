#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <memory>

// 結線層 core(RenderSceneBinder)の「型に依らない部分」を実デバイス上で検証する:
//  - 登録 binder 経由の acquire/release(component 追加 → feature に載る / 除去・破棄 → 消える)
//  - 可視性の漏斗(EditorHidden / Visible / 親の非表示 / 隠れた親への付け替え)が feature 側の
//    コードなしに全 binder へ効く(= 後から増える feature も自動で従う性質の固定)
// メッシュ等のアセット依存は使わず、ライト(アセット不要)で結線の往復だけを見る。
namespace zen::test
{
	namespace
	{
		struct Fixture final
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			[[nodiscard]] bool Available() const noexcept { return device != nullptr; }
		};

		/** WorldRenderAttachment と同じ構成(宣言順 = 初期化順・逆順破棄)。 */
		struct Harness final
		{
			explicit Harness(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
				, scene{ system }
				, bridge{ resources, scene, system.GetRenderTextureSystem(), system.GetRenderMeshSystem(), system.GetRenderTerrainSystem() }
				, binder{ world, scene, resources, bridge }
			{
				RegisterEngineResourceTypes(resources);
			}

			~Harness()
			{
				// scene 生成(海洋テクスチャ/アイコンアトラス)が積んだ転送を流してから畳む
				// (GpuUploadManager は Flush 漏れを dtor で検出する契約)。World dtor は観測者が全て外れている
				// 前提で、binder(後段宣言)が先に死ぬので満たされる。
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}

			[[nodiscard]] uint32_t PointLights() const noexcept { return scene.GetPointLightFeature().LightCount(); }
			[[nodiscard]] uint32_t SpotLights() const noexcept { return scene.GetSpotLightFeature().LightCount(); }
			[[nodiscard]] uint32_t DirectionalLights() const noexcept { return scene.GetDirectionalLightFeature().LightCount(); }

			EntityHandle AddPointLightEntity(const char* name, EntityHandle parent = EntityHandle{})
			{
				const EntityHandle id{ world.CreateEntity(name) };
				if (parent != EntityHandle{})
				{
					(void)world.SetParent(id, parent);
				}
				world.GetEntity(id)->AddComponent(new PointLightComponent());
				world.NotifyEntityReady(id);
				return id;
			}

			World world{};
			ResourceManager resources{};
			RenderSystem system;
			RenderScene scene;
			RenderResourceBridge bridge;
			RenderSceneBinder binder;
		};
	}

	TEST(RenderSceneBinder, ComponentsBindThroughRegisteredBindersAndReleaseOnRemoval)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		const EntityHandle a{ h.AddPointLightEntity("a") };
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_TRUE(h.binder.IsEntityBound(a));

		// 3 種のライトが基底 1 binder で解決される。
		const EntityHandle b{ h.world.CreateEntity("b") };
		h.world.GetEntity(b)->AddComponent(new SpotLightComponent());
		h.world.GetEntity(b)->AddComponent(new DirectionalLightComponent());
		h.world.NotifyEntityReady(b);
		EXPECT_EQ(h.SpotLights(), 1u);
		EXPECT_EQ(h.DirectionalLights(), 1u);
		EXPECT_EQ(h.binder.TrackedComponentCount(), 3u);

		// 変更駆動: セッター → MarkChanged → flush で追従(件数は不変)。
		h.world.GetEntity(a)->FindComponentByType<PointLightComponent>()->SetAttenuationRadius(5.0f);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 1u);

		// component 除去 → WorldObserver 経由で解放。
		Entity* entityA{ h.world.GetEntity(a) };
		entityA->DestroyComponent(entityA->FindComponentByType<PointLightComponent>()->GetComponentID());
		EXPECT_EQ(h.PointLights(), 0u);
		h.binder.FlushChangedEntities();
		EXPECT_FALSE(h.binder.IsEntityBound(a));

		// entity 破棄 → 全 binding 解放。
		h.world.DestroyEntity(b);
		EXPECT_EQ(h.SpotLights(), 0u);
		EXPECT_EQ(h.DirectionalLights(), 0u);
		EXPECT_EQ(h.binder.TrackedComponentCount(), 0u);
	}

	TEST(RenderSceneBinder, VisibilityFunnelHidesAndRestoresWithoutFeatureCode)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		const EntityHandle parent{ h.AddPointLightEntity("parent") };
		const EntityHandle child{ h.AddPointLightEntity("child", parent) };
		EXPECT_EQ(h.PointLights(), 2u);

		// 目アイコン(EditorHidden): 自分だけ隠す → 子も階層合成で消える。
		h.world.SetEditorHidden(parent, true);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_FALSE(h.binder.IsEntityBound(parent));
		EXPECT_FALSE(h.binder.IsEntityBound(child));

		// 再表示 → 通常の upsert で両方戻る。
		h.world.SetEditorHidden(parent, false);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 2u);

		// 永続フラグ(Visible)も同じ漏斗を通る。
		h.world.SetVisible(child, false);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_TRUE(h.binder.IsEntityBound(parent));
		EXPECT_FALSE(h.binder.IsEntityBound(child));

		// 隠れている間の変更(セッター)は binding を作らない。
		h.world.GetEntity(child)->FindComponentByType<PointLightComponent>()->SetAttenuationRadius(3.0f);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 1u);

		h.world.SetVisible(child, true);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 2u);
	}

	TEST(RenderSceneBinder, ReparentingIntoHiddenSubtreeHidesAndLeavingRestores)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		const EntityHandle hiddenRoot{ h.world.CreateEntity("hidden") };
		h.world.SetEditorHidden(hiddenRoot, true);
		const EntityHandle light{ h.AddPointLightEntity("light") };
		EXPECT_EQ(h.PointLights(), 1u);

		(void)h.world.SetParent(light, hiddenRoot);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 0u);

		(void)h.world.SetParent(light, EntityHandle{});
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 1u);
	}

	TEST(RenderSceneBinder, ResetReleasesEverythingAndKeepsPickingIdsUnique)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		(void)h.AddPointLightEntity("a");
		(void)h.AddPointLightEntity("b");
		EXPECT_EQ(h.PointLights(), 2u);
		h.binder.Reset();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(h.binder.TrackedComponentCount(), 0u);
		EXPECT_EQ(h.binder.ResolvePickingId(0), 0u);
	}
}
