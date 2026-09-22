#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneApplier.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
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
				// Ready はマークのみ(単一 writer 契約)。結線は同期点 = フレーム駆動側の flush。
				binder.FlushChangedEntities();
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
		EXPECT_EQ(h.SpotLights(), 0u); // Ready は描画シーンを触らない(マークのみ)
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.SpotLights(), 1u);
		EXPECT_EQ(h.DirectionalLights(), 1u);
		EXPECT_EQ(h.binder.TrackedComponentCount(), 3u);

		// 変更駆動: セッター → MarkChanged → flush で追従(件数は不変)。
		h.world.GetEntity(a)->FindComponentByType<PointLightComponent>()->SetAttenuationRadius(5.0f);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 1u);

		// component 除去 → WorldObserver 経由で解放。
		Entity* entityA{ h.world.GetEntity(a) };
		entityA->DestroyComponent(entityA->FindComponentByType<PointLightComponent>()->GetComponentHandle());
		h.world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		EXPECT_EQ(h.PointLights(), 0u);
		h.binder.FlushChangedEntities();
		EXPECT_FALSE(h.binder.IsEntityBound(a));

		// entity 破棄 → 全 binding 解放。
		h.world.DestroyEntity(b);
		h.world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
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

	// 所有 packet 経路(§7-4 段 1): ライトは binder が feature を呼ばず RenderSceneUpdate を積み、Applier が適用する。
	//  - 同一同期点で Remove と再 Upsert が並んでも index は再利用されない(Release → 次の同期点まで保留)
	//  - 破棄済み scene 世代宛ての packet は捨てられる(rejected)
	//  - 旧世代 ID への遅着 Upsert は無視される
	TEST(RenderSceneBinder, LightPacketsApplyThroughSceneApplier)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };
		RenderSceneApplier& applier{ h.scene.Applier() };

		const EntityHandle a{ h.AddPointLightEntity("a") };
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(applier.TrackedObjectCount(), 1u);
		const uint64_t firstSequence{ applier.LastAppliedSequence() };
		EXPECT_GE(firstSequence, 1u);

		// 破棄 → Remove → 再生成 → Upsert。同じ tick 内でも index は再利用されず、件数は 1 で安定する。
		h.world.DestroyEntity(a);
		h.world.FlushPendingDestroys();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(applier.TrackedObjectCount(), 0u);
		(void)h.AddPointLightEntity("b");
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(applier.TrackedObjectCount(), 1u);
		EXPECT_GT(applier.LastAppliedSequence(), firstSequence);

		// 遅着: 存在しない旧世代 ID への Upsert は無視され、件数が増えない。
		{
			// テストが手で作る packet は sequence=0(順序主張なし)。binder(唯一の正規 producer)の連番を追い越さない。
			RenderSceneUpdate stale{};
			stale.sequence = 0;
			stale.sceneEpoch = h.scene.Epoch();
			LightUpsert light{};
			light.object = RenderObjectId{ 0, 1 }; // index 0 は世代 2 以上が占有(または空き)= 旧世代
			light.kind = RenderLightKind::Point;
			stale.lights.push_back(light);
			const RenderSceneUpdateResult result{ applier.Apply(stale) };
			EXPECT_FALSE(result.rejected);
		}
		EXPECT_EQ(applier.TrackedObjectCount(), 1u);

		// 宛先世代の不一致は丸ごと捨てる。
		{
			RenderSceneUpdate wrongScene{};
			wrongScene.sequence = 0;
			wrongScene.sceneEpoch = h.scene.Epoch() + 1000;
			LightUpsert light{};
			light.object = RenderObjectId{ 50, 1 };
			light.kind = RenderLightKind::Point;
			wrongScene.lights.push_back(light);
			EXPECT_TRUE(applier.Apply(wrongScene).rejected);
		}
		EXPECT_EQ(h.PointLights(), 1u);

		// Reset で全解放(Applier の対応表も空になる)。
		h.binder.Reset();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(applier.TrackedObjectCount(), 0u);
	}

	// 単一 writer / freeze 契約(RenderSceneWriteGate): 同期点の外の書き込みは数えられ、窓の中は数えられない。
	TEST(RenderSceneBinder, WriteGateCountsOutOfWindowWritesOnly)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		const EntityHandle a{ h.AddPointLightEntity("a") };
		const EntityHandle b{ h.AddPointLightEntity("b") };
		RenderSceneWriteGate::SiteCount sites[32]{};
		(void)RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)); // ここまでの分を捨てる

		// 同期点の中の破棄通知 → 窓内 = 数えない。
		{
			const RenderSceneSyncWindowScope syncWindow{};
			h.world.DestroyEntity(a);
			h.world.FlushPendingDestroys();
		}
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u);

		// 窓の外の破棄通知 → 解放は行われる(寿命に縛られる)が、窓外書き込みとして現れる。
		h.world.DestroyEntity(b);
		h.world.FlushPendingDestroys();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_GE(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 1u);
		EXPECT_GE(sites[0].count, 1u);
	}

#if ZEN_ENABLE_ASSERT
	namespace
	{
		// アサーションを致命化せず回数だけ数える(契約違反検出の実証用。TickSchedulerTest と同形)。
		struct ScopedAssertCounter final
		{
			int count{ 0 };
			zen::AssertionHandler previous{};
			static inline ScopedAssertCounter* s_active{ nullptr };
			ScopedAssertCounter()
			{
				s_active = this;
				previous = zen::SetAssertionHandler([](const zen::AssertionFailure&) noexcept -> zen::AssertionAction
					{
						if (s_active != nullptr) { ++s_active->count; }
						return zen::AssertionAction::Continue;
					});
			}
			~ScopedAssertCounter()
			{
				(void)zen::SetAssertionHandler(previous);
				s_active = nullptr;
			}
		};
	}

	// 描画がシーンを読んでいる間(freeze)のゲーム側書き込みは assert。繰り延べ API(Ready / 選択)は
	// freeze 中に呼ばれても描画シーンを触らない = assert しない。
	TEST(RenderSceneBinder, WritesDuringRenderFreezeAssert)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };
		const EntityHandle a{ h.AddPointLightEntity("a") };

		{
			const RenderSceneFreezeScope freeze{};
			ScopedAssertCounter counter{};

			// 繰り延べ系: キュー/マークへ積むだけ。
			const EntityHandle late{ h.world.CreateEntity("late") };
			h.world.GetEntity(late)->AddComponent(new PointLightComponent());
			h.world.NotifyEntityReady(late);
			const uint64_t selected[]{ static_cast<uint64_t>(a) };
			h.binder.SetSelectedEntities(Span<const uint64_t>{ selected, 1 });
			EXPECT_EQ(counter.count, 0);
			EXPECT_EQ(h.PointLights(), 1u);

			// 即時系: 破棄通知による解放は freeze 中なら契約違反。
			h.world.DestroyEntity(a);
			h.world.FlushPendingDestroys();
			EXPECT_GE(counter.count, 1);
		}

		h.binder.FlushChangedEntities(); // freeze 解除後の同期点で late が載る
		EXPECT_EQ(h.PointLights(), 1u);
	}
#endif
}
