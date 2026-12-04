#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderIntegration/PreviewScene.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/MeshFeature.h> // 姿勢だけの変更の観測(SetMesh / SetTransform の回数・インスタンスの transform)
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/WindComponent.h>
#include <ZnEngine/Components/FogVolumeComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/OceanComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnMeshCook/RenderMesh.h> // 手続き生成のメッシュ → cooked .znasset(ランタイムと同じ復号経路で ResStaticMesh に)
#include <ZnAsset/AssetFile.h>
#include <ZnRhi/Rhi.h>
#include <ZenTesting/TempDirectory.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string_view>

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

			/** 同じく足すが、適用しない(Deferred。ApplyDeferred で適用する)。 */
			EntityHandle AddPointLightEntityDeferred(const char* name)
			{
				const EntityHandle id{ world.CreateEntity(name) };
				world.GetEntity(id)->AddComponent(new PointLightComponent());
				world.NotifyEntityReady(id);
				binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
				return id;
			}

			/** Deferred で積んだコマンドを、積んだ順に適用する。 */
			void ApplyDeferred()
			{
				const RenderSceneSyncWindowScope applyWindow{};
				(void)system.ApplyPendingCommandsNow();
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

		// 平行光源の影の範囲(場面の値)は、コンポーネントから描画側へ届く。既定はコンポーネントと描画側で同じ値。
		{
			const DirectionalLightShadowSettings defaults{};
			const DirectionalLightShadowSettings bound{ h.scene.GetDirectionalLightFeature().FirstLightShadowSettings() };
			EXPECT_FLOAT_EQ(bound.distance, defaults.distance);
			EXPECT_FLOAT_EQ(bound.farDistance, defaults.farDistance);
			EXPECT_FLOAT_EQ(bound.farReceiverHeight, defaults.farReceiverHeight);
			EXPECT_FLOAT_EQ(bound.farCasterReach, defaults.farCasterReach);

			DirectionalLightComponent* const sun{ h.world.GetEntity(b)->FindComponentByType<DirectionalLightComponent>() };
			sun->SetShadowDistance(300.0f);
			sun->SetFarShadowDistance(900.0f);
			sun->SetFarShadowReceiverHeight(50.0f);
			sun->SetFarShadowCasterReach(-1.0f); // 負は 0 に丸める
			h.binder.FlushChangedEntities();
			const DirectionalLightShadowSettings changed{ h.scene.GetDirectionalLightFeature().FirstLightShadowSettings() };
			EXPECT_FLOAT_EQ(changed.distance, 300.0f);
			EXPECT_FLOAT_EQ(changed.farDistance, 900.0f);
			EXPECT_FLOAT_EQ(changed.farReceiverHeight, 50.0f);
			EXPECT_FLOAT_EQ(changed.farCasterReach, 0.0f);
		}

		// component 除去 → WorldObserver 経由で解放。同期点の窓の外の通知は描画シーンへ書かず、次の flush で外れる。
		Entity* entityA{ h.world.GetEntity(a) };
		entityA->DestroyComponent(entityA->FindComponentByType<PointLightComponent>()->GetComponentHandle());
		h.world.FlushPendingDestroys(); // 破棄は遅延。テストは World の所有者として明示する
		EXPECT_EQ(h.PointLights(), 1u) << "窓の外の通知では描画シーンへ書かない";
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_FALSE(h.binder.IsEntityBound(a));

		// entity 破棄 → 全 binding 解放(呼んだ直後から結線なしの扱い。描画シーンからは次の flush で外れる)。
		h.world.DestroyEntity(b);
		h.world.FlushPendingDestroys();
		EXPECT_FALSE(h.binder.IsEntityBound(b));
		h.binder.FlushChangedEntities();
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

	// コマンドの経路(§7-7): ライトは binder が feature を呼ばず、Feature のメソッドと値をコマンドとして積み、描画側が積んだ順に適用する。
	//  - 外す → 作り直す(番号の再利用)が並んでも、件数は安定する
	//  - 旧世代 ID への遅着の Set は無視される
	//  - 破棄済み / 別の世代の scene 宛てのコマンドは、適用せずに捨てられる
	TEST(RenderSceneBinder, LightCommandsApplyInPushOrder)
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
		EXPECT_EQ(h.scene.UpdateObjectCount(), 1u);
		EXPECT_TRUE(h.system.PendingCommands().IsEmpty()) << "その場の適用(Immediate)は、積んだ列を同期点の末尾で適用して空にする";

		// 破棄 → Remove → 再生成 → Set。件数は 1 で安定する。
		h.world.DestroyEntity(a);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities(); // 「外す」は積まれるだけ。同期点で適用される
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), 0u);
		(void)h.AddPointLightEntity("b");
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), 1u);

		// 遅着: 旧世代 ID への Set は無視され、件数が増えない(index 0 は世代 2 以上が占有、または空き)。
		h.system.PendingCommands().Push<u8"Test.StaleSet">(h.scene, h.scene.Epoch(), &PointLightFeature::Set,
			PointLightObjectId{ 0, 1 }, GpuPointLight{}, false);
		{
			const RenderSceneSyncWindowScope applyWindow{};
			EXPECT_EQ(h.system.ApplyPendingCommandsNow(), 1u) << "コマンド自体は適用される(Feature が旧世代を弾く)";
		}
		EXPECT_EQ(h.scene.UpdateObjectCount(), 1u);

		// 宛先の世代の不一致(破棄済み / 同じアドレスに作られた別の scene 宛て)は、適用せずに捨てる。
		h.system.PendingCommands().Push<u8"Test.WrongScene">(h.scene, h.scene.Epoch() + 1000, &PointLightFeature::Set,
			PointLightObjectId{ 50, 1 }, GpuPointLight{}, false);
		{
			const RenderSceneSyncWindowScope applyWindow{};
			RenderCommandList commands{ h.system.TakePendingCommands() };
			EXPECT_EQ(h.system.ApplyCommands(commands), 0u);
			EXPECT_EQ(commands.LastDroppedCount(), 1u);
			EXPECT_TRUE(commands.IsEmpty());
		}
		EXPECT_EQ(h.PointLights(), 1u);

		// Reset で全解放(Feature の対応表も空になる)。
		h.binder.Reset();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), 0u);
	}

	// フレームパケット経由の適用(§7-5 の段 1 / §7-7): Deferred の flush はコマンドを適用せずに残し、呼び手が列ごと取り出して
	// フレームパケットへ載せ、公開の後に適用する(フレーム駆動側 = EngineLoop の経路)。
	TEST(RenderSceneBinder, DeferredFlushHandsTheCommandsToTheFramePacket)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		const EntityHandle id{ h.world.CreateEntity("light") };
		h.world.GetEntity(id)->AddComponent(new PointLightComponent());
		h.world.NotifyEntityReady(id);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		EXPECT_EQ(h.PointLights(), 0u) << "Deferred は適用しない(積んだまま)";
		EXPECT_EQ(h.system.PendingCommands().CountNamed(u8"PointLight.Set"), 1u);
		EXPECT_EQ(h.system.PendingCommands().Count(), 1u);
		// フレームパケットに載せて適用する(列を移す → 公開 → 適用)。
		FrameHandoff handoff{};
		{
			FramePacketSet& packets{ handoff.BeginBuild(1, 0.0, 0.0f) };
			PublishRenderCommands(h.system, packets);
		}
		EXPECT_TRUE(h.system.PendingCommands().IsEmpty()) << "移した後、ゲーム側は次の列へ積み始める";
		EXPECT_EQ(h.PointLights(), 0u) << "載せただけでは適用されない";
		handoff.Publish();
		const FramePacketSet* const packets{ handoff.Published() };
		ASSERT_NE(packets, nullptr);
		ASSERT_NE(packets->Find<RenderCommandsFramePacket>(), nullptr);
		{
			const RenderSceneSyncWindowScope applyWindow{};
			EXPECT_EQ(ApplyRenderCommands(h.system, *packets), 1u);
		}
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), 1u);
		handoff.Retire();

		// 次のフレームは空から始まる(積まれた物が無ければ、列のパケットは置かれない)。
		{
			FramePacketSet& next{ handoff.BeginBuild(2, 0.0, 0.0f) };
			PublishRenderCommands(h.system, next);
		}
		handoff.Publish();
		EXPECT_EQ(handoff.Published()->Find<RenderCommandsFramePacket>(), nullptr);
		{
			const RenderSceneSyncWindowScope applyWindow{};
			EXPECT_EQ(ApplyRenderCommands(h.system, *handoff.Published()), 0u);
		}
		handoff.Retire();

		// 破棄: 「外す」もその場では適用されず、次の同期点の列に載る(窓の外の即時適用は無い)。
		h.world.DestroyEntity(id);
		h.world.FlushPendingDestroys();
		EXPECT_EQ(h.PointLights(), 1u) << "破棄の通知だけでは描画シーンは変わらない";
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		EXPECT_EQ(h.system.PendingCommands().CountNamed(u8"PointLight.Remove"), 1u);
		EXPECT_EQ(h.system.PendingCommands().CountNamed(u8"PointLight.Set"), 0u);
		h.ApplyDeferred();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_TRUE(h.system.PendingCommands().IsEmpty());
	}

	namespace
	{
		/** 引数の寿命だけを見るための宛先(宛先の引き方は PointLightFeature のものを借りる。メソッドは呼ばれない = 適用せずに捨てる)。 */
		struct CommandArgumentProbe final
		{
			static constexpr const char8_t* kFeatureName{ u8"PointLightFeature" };
			void Hold(std::shared_ptr<int32_t>) {}
		};
	}

	// コマンド列そのもの: 積んだ順に適用する・引数を move で運ぶ・適用しなかった物の引数も解放する。
	TEST(RenderCommandList, AppliesInPushOrderAndReleasesArguments)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(fixture.device) };
		{
			RenderScene scene{ system };
			RenderCommandList commands{};
			EXPECT_TRUE(commands.IsEmpty());
			// 同じ ID へ Set → Remove → Set(別の値)。積んだ順なら、最後の Set の値で 1 つ残る。
			const PointLightObjectId light{ 3, 1 };
			GpuPointLight first{};
			first.radius = 1.0f;
			GpuPointLight second{};
			second.radius = 7.0f;
			commands.Push<u8"A">(scene, scene.Epoch(), &PointLightFeature::Set, light, first, false);
			commands.Push<u8"B">(scene, scene.Epoch(), &PointLightFeature::Remove, light);
			commands.Push<u8"A">(scene, scene.Epoch(), &PointLightFeature::Set, light, second, false);
			EXPECT_EQ(commands.Count(), 3u);
			EXPECT_EQ(commands.CountNamed(u8"A"), 2u);
			EXPECT_EQ(commands.CountNamed(u8"B"), 1u);
			std::u8string order{};
			commands.ForEach([&order, &scene](const std::u8string_view name, const RenderScene* const target)
			{
				EXPECT_EQ(target, &scene);
				order += name;
			});
			EXPECT_EQ(order, u8"ABA");

			// move しても順序と中身は変わらない(同期点の締めで、列ごとフレームパケットへ移す)。
			RenderCommandList moved{ std::move(commands) };
			EXPECT_TRUE(commands.IsEmpty());
			EXPECT_EQ(moved.Count(), 3u);
			{
				const RenderSceneSyncWindowScope applyWindow{};
				EXPECT_EQ(system.ApplyCommands(moved), 3u);
			}
			EXPECT_TRUE(moved.IsEmpty());
			EXPECT_EQ(scene.GetPointLightFeature().ObjectCount(), 1u);
			GpuPointLight stored{};
			ASSERT_TRUE(scene.GetPointLightFeature().TryGetLight(0, stored));
			EXPECT_FLOAT_EQ(stored.radius, 7.0f);

			// 所有するバッファを引数に積む(move)。適用せずに捨てても、引数は解放される(共有の参照数が戻る)。
			const std::shared_ptr<int32_t> token{ std::make_shared<int32_t>(1) };
			RenderCommandList discarded{};
			discarded.Push<u8"Hold">(scene, scene.Epoch(), &CommandArgumentProbe::Hold, std::shared_ptr<int32_t>{ token });
			EXPECT_EQ(token.use_count(), 2);
			discarded.Discard();
			EXPECT_EQ(token.use_count(), 1);
			EXPECT_TRUE(discarded.IsEmpty());

			// 大きい列(ブロックをまたぐ)でも、積んだ順に全部適用される。
			RenderCommandList many{};
			constexpr uint32_t kCount{ 1200 }; // 1 件 100 B 強 × 1800 件 = 64 KiB のブロックを 3 つ以上使う
			for (uint32_t i{ 0 }; i < kCount; ++i)
			{
				many.Push<u8"Many">(scene, scene.Epoch(), &PointLightFeature::Set, PointLightObjectId{ 100 + i, 1 }, GpuPointLight{}, false);
			}
			for (uint32_t i{ 0 }; i < kCount; i += 2)
			{
				many.Push<u8"ManyRemove">(scene, scene.Epoch(), &PointLightFeature::Remove, PointLightObjectId{ 100 + i, 1 });
			}
			{
				const RenderSceneSyncWindowScope applyWindow{};
				EXPECT_EQ(system.ApplyCommands(many), static_cast<size_t>(kCount + kCount / 2));
			}
			EXPECT_EQ(scene.GetPointLightFeature().ObjectCount(), static_cast<size_t>(1 + kCount / 2));
			system.GetUploads().Flush();
		}
		system.GetDevice().EndFrame();
		system.GetDevice().WaitIdle();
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
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u);

		// 窓の外の破棄通知 → 描画シーンへ書かない(解放は次の同期点へ繰り延べる)= 窓外書き込みは出ない。
		h.world.DestroyEntity(b);
		h.world.FlushPendingDestroys();
		EXPECT_FALSE(h.binder.IsEntityBound(b));
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u);

		// 全消し(Reset)はバリアの中で行う寿命操作 = 窓の外でも数えない。
		(void)h.AddPointLightEntity("c");
		h.binder.Reset();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u);

		// 窓でもバリアでもない所の書き込みは数えられる。
		static constexpr const char8_t* kSite{ u8"RenderSceneBinderTest::OutOfWindow" };
		RenderSceneWriteGate::NoteWrite(kSite);
		ASSERT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 1u);
		EXPECT_EQ(sites[0].site, kSite);
		EXPECT_EQ(sites[0].count, 1u);
		{
			const RenderSceneBarrierScope barrier{};
			RenderSceneWriteGate::NoteWrite(kSite);
		}
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u);
	}

	// 基準 1 の物差し(RenderThread_WorldPartition_FastGeo_Review.md §7-7 の段 B0): 同期点の窓の中でも、ゲーム側が描画側の
	// 持ち物を読み書きした回数を site 別に数える。適用(描画側の仕事)とバリアは数えない。既定は数えない(負荷 0)。
	TEST(RenderSceneBinder, WriteGateCountsGameSideAccessInsideSyncWindow)
	{
		static constexpr const char8_t* kSite{ u8"RenderSceneBinderTest::InWindow" };
		RenderSceneWriteGate::SiteCount sites[96]{};
		(void)RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites));
		(void)RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites));

		// 既定(数えない)。
		{
			const RenderSceneSyncWindowScope syncWindow{};
			RenderSceneWriteGate::NoteRenderSideAccess(kSite);
		}
		EXPECT_EQ(RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)), 0u);

		RenderSceneWriteGate::SetInWindowCounting(true);
		{
			const RenderSceneSyncWindowScope syncWindow{};
			RenderSceneWriteGate::NoteRenderSideAccess(kSite);
			RenderSceneWriteGate::NoteWrite(kSite);
			RenderSceneWriteGate::NoteSharedServiceUse(kSite);
			{
				// 適用 = 描画側の仕事。中の利用は数えない。
				const RenderChainWorkScope renderSideWork{};
				RenderSceneWriteGate::NoteRenderSideAccess(kSite);
			}
			{
				const RenderSceneBarrierScope barrier{};
				RenderSceneWriteGate::NoteRenderSideAccess(kSite);
			}
		}
		ASSERT_EQ(RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)), 1u);
		EXPECT_EQ(sites[0].site, kSite);
		EXPECT_EQ(sites[0].count, 3u);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 0u) << "窓の中の利用は、窓外の表には入らない";

		// 窓の外の利用は、窓外の表に入る。
		RenderSceneWriteGate::NoteRenderSideAccess(kSite);
		EXPECT_EQ(RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)), 0u);
		ASSERT_EQ(RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)), 1u);
		EXPECT_EQ(sites[0].count, 1u);

		// 描画の連鎖が無い(単一スレッド)なら、ゲームスレッドが描画側の仕事を走らせても数えない。
		{
			const RenderSceneSyncWindowScope syncWindow{};
			const RenderChainWorkScope renderSideWork{ kSite };
		}
		EXPECT_EQ(RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)), 0u);
		// 描画の連鎖がある(待つ関数が登録されている)のにゲームスレッドが走らせたら、数える。
		RenderSceneWriteGate::SetRenderChainWaiter([](void*) {}, nullptr);
		{
			const RenderSceneSyncWindowScope syncWindow{};
			const RenderChainWorkScope renderSideWork{ kSite };
		}
		RenderSceneWriteGate::SetRenderChainWaiter(nullptr, nullptr);
		ASSERT_EQ(RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)), 1u);
		EXPECT_EQ(sites[0].count, 1u);
		RenderSceneWriteGate::SetInWindowCounting(false);
	}

	// 結線層の bridge の入口は、窓の中の利用として数えられる(段 B0 の終わりの条件: 「基準 1 に反する経路が、数として出る」)。
	TEST(RenderSceneBinder, BridgeEntryPointsAreCountedAsInWindowAccess)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };
		RenderSceneWriteGate::SiteCount sites[96]{};
		(void)RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites));
		RenderSceneWriteGate::SetInWindowCounting(true);
		h.binder.FlushChangedEntities();
		h.binder.BeginFrame(1);
		const size_t count{ RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)) };
		RenderSceneWriteGate::SetInWindowCounting(false);
		// 何も無い World でも、毎フレームの直接書き込み(サンプラ設定・Material Parameter Collection・Dynamic Material Instance)が出る。
		bool sawSampler{ false };
		bool sawCollections{ false };
		bool sawDynamic{ false };
		for (size_t i{ 0 }; i < count; ++i)
		{
			const std::u8string_view site{ sites[i].site };
			sawSampler = sawSampler || site == u8"RenderResourceBridge::CollectMaterialSamplerChanges";
			sawCollections = sawCollections || site == u8"RenderResourceBridge::SyncMaterialParameterCollections";
			sawDynamic = sawDynamic || site == u8"RenderResourceBridge::SyncDynamicMaterials";
		}
		EXPECT_TRUE(sawSampler);
		EXPECT_TRUE(sawCollections);
		EXPECT_TRUE(sawDynamic);
	}

	// 積んだ順に適用する(§7-7 の最終形)の固定: 「状態を積む → 外す」が、適用の前に同じ列に並んでも、描画物は残らない。
	// (節を「外す → 状態」の固定順で適用していた形では、外すが空振りして、後から状態が描画物を作ってしまう。)
	TEST(RenderSceneBinder, StateThenRemoveBeforeApplyLeavesNoObject)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		const EntityHandle id{ h.world.CreateEntity("light") };
		h.world.GetEntity(id)->AddComponent(new PointLightComponent());
		h.world.NotifyEntityReady(id);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred); // 状態を積む(適用しない)
		h.world.DestroyEntity(id);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred); // 外すを積む(適用しない)
		EXPECT_EQ(h.PointLights(), 0u);

		h.ApplyDeferred();
		EXPECT_EQ(h.PointLights(), 0u) << "外した描画物が、後から適用された状態で作られた";
		EXPECT_EQ(h.scene.UpdateObjectCount(), 0u);

		// 外した後に、同じ entity をもう一度出す(番号の再利用)も、積んだ順で成り立つ。
		const EntityHandle again{ h.world.CreateEntity("light2") };
		h.world.GetEntity(again)->AddComponent(new PointLightComponent());
		h.world.NotifyEntityReady(again);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		h.world.DestroyEntity(again);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		(void)h.AddPointLightEntityDeferred("light3");
		h.ApplyDeferred();
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), 1u);
	}

	// プレビューのステージ(PreviewScene)は、描画シーンへ直接書かない: 標準のライティングと環境の切り替えは、結線と同じ列に積まれ、
	// 同期点で適用される(§7-7 の B1 (4))。描画添付は一覧に載り、フレーム駆動側がエディタ / ゲームの World と同じ手順で流せる。
	TEST(PreviewSceneCommands, StageSetupAndEnvironmentGoThroughCommandList)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		ResourceManager resources{};
		RegisterEngineResourceTypes(resources);
		RenderSystem system{ std::move(fixture.device) };
		const size_t liveBefore{ WorldRenderAttachment::Live().size() };
		{
			PreviewScene preview{ system, resources };
			ASSERT_EQ(WorldRenderAttachment::Live().size(), liveBefore + 1);
			EXPECT_EQ(WorldRenderAttachment::Live().back(), &preview.RenderAttachment());
			RenderScene& scene{ preview.Scene() };

			// 作っただけでは、描画シーンは変わらない(積まれているだけ)。
			EXPECT_EQ(scene.GetDirectionalLightFeature().LightCount(), 0u);
			EXPECT_TRUE(scene.VolumetricCloudsEnabled());
			EXPECT_TRUE(scene.GiProbeBakeEnabled());
			EXPECT_EQ(system.PendingCommands().CountNamed(u8"DirectionalLight.Set"), 1u);
			EXPECT_EQ(system.PendingCommands().CountNamed(u8"SkyAtmosphere.SetParameters"), 1u);

			preview.SetEnvironmentCube(7);
			preview.SetEnvironmentTransform(0.5f, 2.0f);
			EXPECT_FALSE(scene.GetSkyLightFeature().HasCubeSource()) << "環境の切り替えが、その場で描画シーンへ書かれた";

			{
				const RenderSceneSyncWindowScope applyWindow{};
				(void)system.ApplyPendingCommandsNow();
			}
			EXPECT_EQ(scene.GetDirectionalLightFeature().LightCount(), 1u);
			EXPECT_FALSE(scene.VolumetricCloudsEnabled());
			EXPECT_FALSE(scene.GiProbeBakeEnabled());
			EXPECT_EQ(scene.GetSkyLightFeature().CubeSourceSrv(), 7u);
			EXPECT_FLOAT_EQ(scene.GetSkyLightFeature().CubeSourceYaw(), 0.5f);
			EXPECT_FLOAT_EQ(scene.GetSkyLightFeature().CubeSourceIntensity(), 2.0f);

			// スキニングの入力の要求は、1 回の同期点が使って忘れる(頼まないフレームは求めない)。
			WorldRenderAttachment::SkinFrameRequest request{};
			EXPECT_FALSE(preview.RenderAttachment().TakeSkinFrameRequest(request));
			SkinnedLodView lodView{};
			lodView.valid = true;
			preview.RenderAttachment().RequestSkinFrame(nullptr, lodView);
			EXPECT_TRUE(preview.RenderAttachment().TakeSkinFrameRequest(request));
			EXPECT_TRUE(request.lodView.valid);
			EXPECT_FALSE(preview.RenderAttachment().TakeSkinFrameRequest(request));

			// scene の生成(海洋テクスチャ / アイコンアトラス)が積んだ転送は、scene が生きている間に流す(Harness の dtor と同じ)。
			system.GetUploads().Flush();
		}
		EXPECT_EQ(WorldRenderAttachment::Live().size(), liveBefore) << "破棄した描画添付が一覧に残った";
		system.GetDevice().EndFrame();
		system.GetDevice().WaitIdle();
	}

	// 値だけの種類(局所の霧)も、積んだ順に適用される。節(RenderSceneUpdate)の頃は「外す → 状態」の固定順で、
	// 「外す時に、まだ適用されていない状態を捨てる」後始末に頼っていた。コマンドは積んだ順なので、後始末は要らない。
	TEST(RenderSceneBinder, FogVolumeStateThenRemoveBeforeApplyLeavesNoObject)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };
		const auto fogVolumes = [&h]() { return h.scene.GetVolumetricFogFeature().SceneObjectCount(); };

		const EntityHandle id{ h.world.CreateEntity("fog") };
		h.world.GetEntity(id)->AddComponent(new FogVolumeComponent());
		h.world.NotifyEntityReady(id);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred); // 状態を積む(適用しない)
		EXPECT_EQ(h.system.PendingCommands().CountNamed(u8"FogVolume.Set"), 1u);
		h.world.DestroyEntity(id);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred); // 外すを積む(適用しない)
		EXPECT_EQ(h.system.PendingCommands().CountNamed(u8"FogVolume.Remove"), 1u);
		EXPECT_EQ(fogVolumes(), 0u);

		h.ApplyDeferred();
		EXPECT_EQ(fogVolumes(), 0u) << "外した描画物が、後から適用された状態で作られた";

		// 外した番号は、すぐ次の描画物に使い回される(世代が進む)。「外す → 同じ番号で作る」も、積んだ順で成り立つ。
		const EntityHandle a{ h.world.CreateEntity("fogA") };
		h.world.GetEntity(a)->AddComponent(new FogVolumeComponent());
		h.world.NotifyEntityReady(a);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		h.world.DestroyEntity(a);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		const EntityHandle b{ h.world.CreateEntity("fogB") };
		h.world.GetEntity(b)->AddComponent(new FogVolumeComponent());
		h.world.NotifyEntityReady(b);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		h.ApplyDeferred();
		EXPECT_EQ(fogVolumes(), 1u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), 1u);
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

			// 破棄通知も繰り延べ系: freeze 中でも描画シーンへ書かない(解放は次の同期点)。
			h.world.DestroyEntity(a);
			h.world.FlushPendingDestroys();
			EXPECT_EQ(counter.count, 0);
			EXPECT_EQ(h.PointLights(), 1u);

			// 即時系: 全消し(バリアの中で行う寿命操作)は freeze 中なら契約違反。
			h.binder.Reset();
			EXPECT_GE(counter.count, 1);
		}

		h.binder.FlushChangedEntities(); // freeze 解除後の同期点で late が載る(a は破棄済み)
		EXPECT_EQ(h.PointLights(), 1u);
	}
#endif

	namespace
	{
		/** RenderMeshData をテンポラリ .znasset 経由で cooked ResStaticMesh にする(ランタイムと同じ復号経路)。失敗は null。 */
		[[nodiscard]] ResStaticMesh* CreateMeshResource(const RenderMeshData& mesh)
		{
			const zen::test::TempDirectory scratch{ "ZenRenderSceneBinderMeshTest" };
			const std::u8string path{ (scratch / "ZenRenderSceneBinderMeshTest.znasset").u8string() };
			const Guid guid{ Guid::Generate() };
			if (!WriteMeshAssetFile(path.c_str(), guid, mesh))
			{
				return nullptr;
			}
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			ProductStorage payload{};
			if (!header || !ReadAssetPayload(path.c_str(), *header, payload))
			{
				return nullptr;
			}
			auto* resource{ new ResStaticMesh{} };
			resource->AddRef();
			resource->SetSourceGuid(guid);
			ResourceLoadContext loadCtx{ std::move(payload), *header, path.c_str() };
			const bool loaded{ resource->LoadProduct(loadCtx) };
			std::filesystem::remove(path);
			if (!loaded)
			{
				resource->Release();
				return nullptr;
			}
			return resource;
		}

		/** 三角形 1 枚の最小メッシュ(描画データあり。材質は既定無し = fallback)。 */
		[[nodiscard]] ResStaticMesh* MakeTriangleMeshResource()
		{
			RenderMeshData mesh{};
			mesh.vertices = {
				StaticMeshVertex{ { -0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } },
				StaticMeshVertex{ { 0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } },
				StaticMeshVertex{ { 0.0f, 0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 1.0f } } };
			mesh.indices = { 0, 1, 2 };
			mesh.subMeshes = { StaticMeshSubMesh{ 0, 3, 0 } };
			mesh.boundsMin = Vector3f{ -0.5f, -0.5f, -0.5f };
			mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
			return CreateMeshResource(mesh);
		}

		/** Transform + StaticMesh の entity を作って完成通知する(結線は呼び手の flush)。 */
		[[nodiscard]] EntityHandle AddMeshEntity(Harness& h, const char* name, const TResourcePtr<ResStaticMesh>& mesh,
			const Vector3f& localTranslation, const EntityHandle parent = EntityHandle{})
		{
			const EntityHandle id{ h.world.CreateEntity(name) };
			if (parent != EntityHandle{})
			{
				(void)h.world.SetParent(id, parent);
			}
			Entity* entity{ h.world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(localTranslation, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* meshComponent{ new StaticMeshComponent{} };
			meshComponent->SetMesh(mesh);
			entity->AddComponent(meshComponent);
			h.world.NotifyEntityReady(id);
			return id;
		}

		/** entity の描画インスタンス(ピッキング ID → entity の対応で引く)。無ければ null。 */
		[[nodiscard]] const MeshInstance* FindInstance(Harness& h, const EntityHandle id)
		{
			for (const MeshInstance& instance : h.scene.GetMeshFeature().Instances())
			{
				if (instance.pickingId != 0 && h.binder.ResolvePickingId(instance.pickingId) == static_cast<uint64_t>(id))
				{
					return &instance;
				}
			}
			return nullptr;
		}

		/** 描画側のインスタンスの transform が World の階層合成(SyncEntity と同じ式)と一致する。 */
		void ExpectInstanceFollowsWorld(Harness& h, const EntityHandle id, const char* label)
		{
			const MeshInstance* instance{ FindInstance(h, id) };
			ASSERT_NE(instance, nullptr) << label;
			const Matrix44f expected{ ComputeWorldTransform(h.world, id).ToMatrix() };
			EXPECT_TRUE(instance->transform == expected) << label << ": 描画側の transform が World の階層合成と違う";
		}
	}

	// 変更の種類(ChangeKind)を binder へ渡す経路(Docs/Design/ComponentBinding.md R2 / §2.2 / §5 の RenderSceneBinderTransformOnlyPath):
	//  - 姿勢だけの変更では StaticMesh binder が SetMesh(upsert)を呼ばず、SetTransform だけで描画側の姿勢が新しい値になる
	//  - 値の変更(Fields)では upsert が走り、子孫へは波及しない
	//  - 混合(同じ親の Transform と Fields を同フレーム)でも、直接は変えていない子・孫の描画姿勢が親に追従する
	//    (子孫は Transform として受ける = 伝播範囲は Kind と独立)
	//  - 親替え(SetParent)でも孫まで追従し、upsert は走らない
	TEST(RenderSceneBinder, TransformOnlyChangesSkipMeshUpsertAndPropagateToDescendants)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		ResStaticMesh* meshResource{ MakeTriangleMeshResource() };
		ASSERT_NE(meshResource, nullptr);
		{
			Harness h{ std::move(fixture.device) };
			const TResourcePtr<ResStaticMesh> mesh{ meshResource };
			MeshFeature& meshes{ h.scene.GetMeshFeature() };

			const EntityHandle parent{ AddMeshEntity(h, "parent", mesh, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			const EntityHandle child{ AddMeshEntity(h, "child", mesh, Vector3f{ 0.0f, 1.0f, 0.0f }, parent) };
			const EntityHandle grandchild{ AddMeshEntity(h, "grandchild", mesh, Vector3f{ 0.0f, 0.0f, 1.0f }, child) };
			h.binder.FlushChangedEntities();
			ASSERT_NE(FindInstance(h, parent), nullptr);
			ASSERT_NE(FindInstance(h, child), nullptr);
			ASSERT_NE(FindInstance(h, grandchild), nullptr);
			TransformComponent* parentTransform{ h.world.GetEntity(parent)->FindComponentByType<TransformComponent>() };
			StaticMeshComponent* parentMesh{ h.world.GetEntity(parent)->FindComponentByType<StaticMeshComponent>() };
			ASSERT_NE(parentTransform, nullptr);
			ASSERT_NE(parentMesh, nullptr);

			// (1) 姿勢だけ: 親の TransformComponent を動かす → 親・子・孫の 3 つが SetTransform、SetMesh(upsert)は 0。
			{
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				parentTransform->SetLocalTransform(Vector3f{ 1.0f, 2.0f, 3.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 0u) << "姿勢だけの変更で upsert が走った";
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 3u) << "親と子孫の姿勢更新";
				ExpectInstanceFollowsWorld(h, parent, "parent");
				ExpectInstanceFollowsWorld(h, child, "child");
				ExpectInstanceFollowsWorld(h, grandchild, "grandchild");
				const MeshInstance* instance{ FindInstance(h, grandchild) };
				ASSERT_NE(instance, nullptr);
				const Vector4f translation{ instance->transform.GetColumn(3) };
				EXPECT_FLOAT_EQ(translation.GetX(), 1.0f);
				EXPECT_FLOAT_EQ(translation.GetY(), 3.0f);
				EXPECT_FLOAT_EQ(translation.GetZ(), 4.0f);
			}

			// (2) 値の変更: 親のメッシュ参照を設定し直す(セッター = Fields)→ 親だけ upsert。子孫へは波及しない。
			{
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				parentMesh->SetMesh(mesh);
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 1u) << "値の変更は upsert";
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 1u) << "Fields は当該 entity だけ(子孫は触らない)";
			}

			// (3) 混合: 同じフレームに親の Transform と Fields → 親は upsert 1 回、子・孫は姿勢更新だけで追従する。
			{
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				parentTransform->SetLocalTransform(Vector3f{ -4.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				parentMesh->SetMesh(mesh);
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 1u) << "親だけ upsert(子孫は Transform として受ける)";
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 3u);
				ExpectInstanceFollowsWorld(h, parent, "parent(mixed)");
				ExpectInstanceFollowsWorld(h, child, "child(mixed)");
				ExpectInstanceFollowsWorld(h, grandchild, "grandchild(mixed)");
			}

			// (4) 親替え: 子を別の根の下へ → 子と孫の描画姿勢が新しい親に追従し、upsert は 0。
			{
				const EntityHandle otherRoot{ h.world.CreateEntity("otherRoot") };
				auto* rootTransform{ new TransformComponent{} };
				rootTransform->SetLocalTransform(Vector3f{ 10.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				h.world.GetEntity(otherRoot)->AddComponent(rootTransform);
				h.world.NotifyEntityReady(otherRoot);
				h.binder.FlushChangedEntities();
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				ASSERT_TRUE(h.world.SetParent(child, otherRoot));
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 0u) << "親替えは姿勢の変更";
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 2u) << "子と孫";
				ExpectInstanceFollowsWorld(h, child, "child(reparented)");
				ExpectInstanceFollowsWorld(h, grandchild, "grandchild(reparented)");
				const MeshInstance* instance{ FindInstance(h, grandchild) };
				ASSERT_NE(instance, nullptr);
				const Vector4f translation{ instance->transform.GetColumn(3) };
				EXPECT_FLOAT_EQ(translation.GetX(), 10.0f);
				EXPECT_FLOAT_EQ(translation.GetY(), 1.0f);
				EXPECT_FLOAT_EQ(translation.GetZ(), 1.0f);
			}
		}
		meshResource->Release();
	}

	/**
	* 記録は部品ごと(ComponentBinding.md R3): 同じ entity に乗る部品のうち、変わった部品の binder だけが Fields を受ける。
	* 2 つの StaticMesh のうち片方を設定し直せば upsert は 1 回、ライトの強度を変えればメッシュは触られない(upsert も姿勢更新も 0)。
	* Transform の変更は従来どおり全部品の姿勢更新。
	*/
	TEST(RenderSceneBinder, FieldChangesReachOnlyTheChangedComponentsBinder)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		ResStaticMesh* meshResource{ MakeTriangleMeshResource() };
		ASSERT_NE(meshResource, nullptr);
		{
			Harness h{ std::move(fixture.device) };
			const TResourcePtr<ResStaticMesh> mesh{ meshResource };
			MeshFeature& meshes{ h.scene.GetMeshFeature() };

			const EntityHandle id{ AddMeshEntity(h, "pair", mesh, Vector3f{ 0.0f, 0.0f, 0.0f }) };
			Entity* entity{ h.world.GetEntity(id) };
			auto* secondMesh{ new StaticMeshComponent{} };
			secondMesh->SetMesh(mesh);
			entity->AddComponent(secondMesh);
			auto* light{ new PointLightComponent{} };
			entity->AddComponent(light);
			h.binder.FlushChangedEntities();
			StaticMeshComponent* firstMesh{ entity->FindComponentByType<StaticMeshComponent>() };
			TransformComponent* transform{ entity->FindComponentByType<TransformComponent>() };
			ASSERT_NE(firstMesh, nullptr);
			ASSERT_NE(transform, nullptr);
			ASSERT_NE(FindInstance(h, id), nullptr);

			// (1) 片方のメッシュだけ Fields → upsert は 1 回(もう片方は触られない)。
			{
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				firstMesh->SetMesh(mesh);
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 1u) << "変わった部品の binder だけ";
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 1u) << "upsert は姿勢も書く(1 部品ぶん。もう片方は触られない)";
			}

			// (2) ライトの強度だけ → メッシュの binder は呼ばれない。
			{
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				light->SetIntensity(5.0f);
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 0u) << "他の部品の Fields でメッシュを upsert した";
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 0u);
				EXPECT_NE(FindInstance(h, id), nullptr) << "触られていない部品の結線は保たれる";
			}

			// (3) Transform → 両方のメッシュが姿勢更新(upsert 0)。
			{
				const uint64_t setMesh0{ meshes.SetMeshCallCount() };
				const uint64_t setTransform0{ meshes.SetTransformCallCount() };
				transform->SetLocalTransform(Vector3f{ 3.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				h.binder.FlushChangedEntities();
				EXPECT_EQ(meshes.SetMeshCallCount() - setMesh0, 0u);
				EXPECT_EQ(meshes.SetTransformCallCount() - setTransform0, 2u) << "同じ entity の 2 つのメッシュ";
				ExpectInstanceFollowsWorld(h, id, "pair");
			}

			// (4) 片方のメッシュを外す(Removing = 即解放)+ 残りは Structure の diff で保たれる。
			{
				entity->DestroyComponent(secondMesh->GetComponentHandle());
				h.world.FlushPendingDestroys();
				h.binder.FlushChangedEntities();
				EXPECT_NE(FindInstance(h, id), nullptr) << "残った部品の結線は保たれる";
				uint32_t instancesOfEntity{ 0 };
				for (const MeshInstance& instance : meshes.Instances())
				{
					if (instance.pickingId != 0 && h.binder.ResolvePickingId(instance.pickingId) == static_cast<uint64_t>(id))
					{
						++instancesOfEntity;
					}
				}
				EXPECT_EQ(instancesOfEntity, 1u) << "外した部品のインスタンスは解放";
			}
		}
		meshResource->Release();
	}

	// 場面の風(WindComponent → RenderScene::WindSettings。Foliage.md M4): 部品が無ければ既定の風、置けば部品の値、
	// 風向は Entity の向き(前方 = −Z を水平面へ落とした向き)、外せば既定へ戻る。
	TEST(RenderSceneBinder, WindComponentDrivesTheSceneWindSettings)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };

		// 部品なし: 既定(強さ 1・速さ 1・+X・ガスト 0.5)。
		const RenderScene::WindSettings defaults{};
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().strength, 1.0f);
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().direction[0], 1.0f);

		const EntityHandle id{ h.world.CreateEntity("wind") };
		Entity* const entity{ h.world.GetEntity(id) };
		auto* const wind{ new WindComponent() };
		wind->SetStrength(2.5f);
		wind->SetSpeed(0.75f);
		wind->SetGust(3.0f); // 範囲外 → 1 へ丸める
		entity->AddComponent(wind); // RequireComponent で Transform が先に付く
		h.world.NotifyEntityReady(id);
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().strength, defaults.strength) << "Ready だけでは描画シーンへ書かない";
		h.binder.FlushChangedEntities();
		{
			const RenderScene::WindSettings& settings{ h.scene.GetWindSettings() };
			EXPECT_FLOAT_EQ(settings.strength, 2.5f);
			EXPECT_FLOAT_EQ(settings.speed, 0.75f);
			EXPECT_FLOAT_EQ(settings.gust, 1.0f);
			// 回転なし = 前方 −Z。
			EXPECT_NEAR(settings.direction[0], 0.0f, 1.0e-5f);
			EXPECT_NEAR(settings.direction[2], -1.0f, 1.0e-5f);
		}

		// 向きを変える(Y 軸まわりに −90° = 前方が +X)。姿勢だけの変更でも風向が追従する。
		entity->FindComponentByType<TransformComponent>()->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f },
			Quaternion::FromRotationY(-1.5707964f), Vector3f{ 1.0f, 1.0f, 1.0f });
		h.binder.FlushChangedEntities();
		EXPECT_NEAR(h.scene.GetWindSettings().direction[0], 1.0f, 1.0e-4f);
		EXPECT_NEAR(h.scene.GetWindSettings().direction[2], 0.0f, 1.0e-4f);
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().direction[1], 0.0f);

		// 真下を向く(水平成分なし)→ 既定の +X。
		entity->FindComponentByType<TransformComponent>()->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f },
			Quaternion::FromRotationX(-1.5707964f), Vector3f{ 1.0f, 1.0f, 1.0f });
		h.binder.FlushChangedEntities();
		EXPECT_NEAR(h.scene.GetWindSettings().direction[0], 1.0f, 1.0e-3f);
		EXPECT_NEAR(h.scene.GetWindSettings().direction[2], 0.0f, 1.0e-3f);

		// 値の変更(セッター → MarkChanged → flush)。
		wind->SetStrength(0.0f);
		h.binder.FlushChangedEntities();
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().strength, 0.0f);

		// 外す → 既定の風へ戻る。
		h.world.DestroyEntity(id);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities();
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().strength, defaults.strength);
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().speed, defaults.speed);
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().gust, defaults.gust);
		EXPECT_FLOAT_EQ(h.scene.GetWindSettings().direction[0], defaults.direction[0]);
	}

	// 静的メッシュ・スキン・ライト以外の種類(局所の霧 / 反射プローブ / デカール / 海)も、所有 packet 経路で結線される
	// (RenderThread_WorldPartition_FastGeo_Review.md §7-6 の「残りの結線」): 同期点で状態を積み、適用で描画物ができる。
	// 隠す / 戻す / 破棄で外れ、選択の差分が届き、同じ同期点の中で「作って壊した」物は描画物を残さない。
	TEST(RenderSceneBinder, ValueObjectKindsBindThroughThePacketPath)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };
		const auto add = [&h](const char* name, EntityComponent* component)
		{
			const EntityHandle id{ h.world.CreateEntity(name) };
			h.world.GetEntity(id)->AddComponent(component);
			h.world.NotifyEntityReady(id);
			return id;
		};
		const auto fogVolumes = [&h]() { return h.scene.GetVolumetricFogFeature().Volumes().size(); };
		const auto probes = [&h]() { return h.scene.GetReflectionProbeFeature().SceneObjectCount(); };
		const auto decals = [&h]() { return static_cast<size_t>(h.scene.GetDecalFeature().DecalCount()); };
		const size_t baseline{ h.scene.UpdateObjectCount() };

		const EntityHandle fog{ add("fog", new FogVolumeComponent()) };
		const EntityHandle probe{ add("probe", new ReflectionProbeComponent()) };
		const EntityHandle decal{ add("decal", new DecalComponent()) };
		const EntityHandle ocean{ add("ocean", new OceanComponent()) };
		EXPECT_EQ(fogVolumes(), 0u) << "Ready だけでは描画シーンへ書かない";
		EXPECT_TRUE(h.scene.GetOceanFeature().IsEmpty());
		h.binder.FlushChangedEntities();
		EXPECT_EQ(fogVolumes(), 1u);
		EXPECT_EQ(probes(), 1u);
		EXPECT_EQ(decals(), 1u);
		EXPECT_FALSE(h.scene.GetOceanFeature().IsEmpty());
		EXPECT_EQ(h.scene.UpdateObjectCount(), baseline + 4u);

		// 姿勢の変更は同じ描画物の上書き(数は変わらない)。
		h.world.GetEntity(fog)->FindComponentByType<TransformComponent>()->SetLocalTransform(Vector3f{ 3.0f, 0.0f, 0.0f },
			Quaternion::Identity, Vector3f{ 2.0f, 2.0f, 2.0f });
		h.world.GetEntity(decal)->FindComponentByType<TransformComponent>()->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f },
			Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		h.binder.FlushChangedEntities();
		EXPECT_EQ(fogVolumes(), 1u);
		EXPECT_EQ(decals(), 1u);
		EXPECT_EQ(h.scene.UpdateObjectCount(), baseline + 4u);

		// 選択(差分で届く): 海を選ぶ → 選択中になる。選択を空にする → 外れる。
		{
			const uint64_t selected[]{ static_cast<uint64_t>(ocean) };
			h.binder.SetSelectedEntities(Span<const uint64_t>{ selected, 1 });
			h.binder.FlushChangedEntities();
			EXPECT_TRUE(h.scene.GetOceanFeature().AnySelected());
			h.binder.SetSelectedEntities(Span<const uint64_t>{});
			h.binder.FlushChangedEntities();
			EXPECT_FALSE(h.scene.GetOceanFeature().AnySelected());
		}

		// 隠す → 外れる。戻す → 新しい描画物として戻る。
		h.world.SetEditorHidden(fog, true);
		h.world.SetEditorHidden(ocean, true);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(fogVolumes(), 0u);
		EXPECT_TRUE(h.scene.GetOceanFeature().IsEmpty());
		EXPECT_EQ(h.scene.UpdateObjectCount(), baseline + 2u);
		h.world.SetEditorHidden(fog, false);
		h.world.SetEditorHidden(ocean, false);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(fogVolumes(), 1u);
		EXPECT_FALSE(h.scene.GetOceanFeature().IsEmpty());
		EXPECT_EQ(h.scene.UpdateObjectCount(), baseline + 4u);

		// 同じ同期点の中で「変えて(状態を積む)→ 隠す(外すを積む)」: 節の適用は「外す → 状態」の順なので、
		// 積んだ状態を残すと、外した後に作り直されて描画物が残る。外す時に、残っている状態を捨てているかを見る。
		h.world.GetEntity(decal)->FindComponentByType<TransformComponent>()->SetLocalTransform(Vector3f{ 0.0f, 2.0f, 0.0f },
			Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		h.world.SetEditorHidden(decal, true);
		h.binder.FlushChangedEntities();
		EXPECT_EQ(decals(), 0u);

		// 作ってすぐ壊す(同じ同期点): 描画物を残さない。
		const EntityHandle ghost{ add("ghost", new FogVolumeComponent()) };
		h.world.DestroyEntity(ghost);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities();
		EXPECT_EQ(fogVolumes(), 1u);

		// 同じ事を、先に packet 経路へ移っていたライトでも見る(変えて → 隠す / 作って → 壊す、を 1 つの同期点で)。
		{
			const EntityHandle light{ h.AddPointLightEntity("light") };
			EXPECT_EQ(h.PointLights(), 1u);
			h.world.GetEntity(light)->FindComponentByType<PointLightComponent>()->SetAttenuationRadius(7.0f);
			h.world.SetEditorHidden(light, true);
			h.binder.FlushChangedEntities();
			EXPECT_EQ(h.PointLights(), 0u);
			const EntityHandle ghostLight{ h.world.CreateEntity("ghostLight") };
			h.world.GetEntity(ghostLight)->AddComponent(new PointLightComponent());
			h.world.NotifyEntityReady(ghostLight);
			h.world.DestroyEntity(ghostLight);
			h.world.FlushPendingDestroys();
			h.binder.FlushChangedEntities();
			EXPECT_EQ(h.PointLights(), 0u);
			h.world.DestroyEntity(light);
			h.world.FlushPendingDestroys();
			h.binder.FlushChangedEntities();
		}

		// 破棄 → 全部外れる。
		h.world.DestroyEntity(fog);
		h.world.DestroyEntity(probe);
		h.world.DestroyEntity(decal);
		h.world.DestroyEntity(ocean);
		h.world.FlushPendingDestroys();
		h.binder.FlushChangedEntities();
		EXPECT_EQ(fogVolumes(), 0u);
		EXPECT_EQ(probes(), 0u);
		EXPECT_EQ(decals(), 0u);
		EXPECT_TRUE(h.scene.GetOceanFeature().IsEmpty());
		EXPECT_EQ(h.scene.UpdateObjectCount(), baseline);
	}
}
