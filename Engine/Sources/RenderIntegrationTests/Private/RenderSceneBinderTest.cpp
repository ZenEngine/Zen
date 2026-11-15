#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneApplier.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/MeshFeature.h> // 姿勢だけの変更の観測(SetMesh / SetTransform の回数・インスタンスの transform)
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/DirectionalLightComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/WindComponent.h>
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
		h.binder.FlushChangedEntities(); // 「外す」は積まれるだけ。同期点で適用される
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
			PointLightState light{};
			light.object = RenderObjectId{ 0, 1 }; // index 0 は世代 2 以上が占有(または空き)= 旧世代
			stale.pointLights.push_back(light);
			const RenderSceneUpdateResult result{ applier.Apply(stale) };
			EXPECT_FALSE(result.rejected);
		}
		EXPECT_EQ(applier.TrackedObjectCount(), 1u);

		// 宛先世代の不一致は丸ごと捨てる。
		{
			RenderSceneUpdate wrongScene{};
			wrongScene.sequence = 0;
			wrongScene.sceneEpoch = h.scene.Epoch() + 1000;
			PointLightState light{};
			light.object = RenderObjectId{ 50, 1 };
			wrongScene.pointLights.push_back(light);
			EXPECT_TRUE(applier.Apply(wrongScene).rejected);
		}
		EXPECT_EQ(h.PointLights(), 1u);

		// Reset で全解放(Applier の対応表も空になる)。
		h.binder.Reset();
		EXPECT_EQ(h.PointLights(), 0u);
		EXPECT_EQ(applier.TrackedObjectCount(), 0u);
	}

	// フレームパケット経由の適用(§7-5 の段 1): Deferred の flush は所有 packet を適用せずに残し、呼び手が取り出して
	// フレームパケットへ載せ、適用した後に結果を返す(フレーム駆動側 = EngineLoop の経路)。
	TEST(RenderSceneBinder, DeferredFlushHandsTheUpdateToTheFramePacket)
	{
		Fixture fixture{};
		if (!fixture.Available())
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(fixture.device) };
		RenderSceneApplier& applier{ h.scene.Applier() };

		const EntityHandle id{ h.world.CreateEntity("light") };
		h.world.GetEntity(id)->AddComponent(new PointLightComponent());
		h.world.NotifyEntityReady(id);
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		EXPECT_EQ(h.PointLights(), 0u) << "Deferred は適用しない(積んだまま)";

		// 取り出す: 連番が付き、宛先の世代を持つ。2 回目は無い。
		RenderSceneUpdate update{};
		ASSERT_TRUE(h.binder.TakePendingUpdate(update));
		EXPECT_GE(update.sequence, 1u);
		EXPECT_EQ(update.sceneEpoch, h.scene.Epoch());
		EXPECT_EQ(update.pointLights.size(), 1u);
		EXPECT_TRUE(update.spotLights.empty());
		EXPECT_TRUE(update.directionalLights.empty());
		RenderSceneUpdate none{};
		EXPECT_FALSE(h.binder.TakePendingUpdate(none)) << "取り出した後は積んだ物が無い";
		EXPECT_EQ(h.PointLights(), 0u) << "取り出しただけでは適用されない";

		// フレームパケットに載せて適用する(公開 → 適用 → 結果を binder へ)。
		FrameHandoff handoff{};
		{
			FramePacketSet& packets{ handoff.BeginBuild(1, 0.0, 0.0f) };
			FramePacketWriter<SceneUpdateFramePacket> sceneUpdate{ packets.Create<SceneUpdateFramePacket>(FrameSceneKey::Of(&h.scene)) };
			sceneUpdate->scene = &h.scene;
			sceneUpdate->update = std::move(update);
		}
		handoff.Publish();
		const FramePacketSet* const packets{ handoff.Published() };
		ASSERT_NE(packets, nullptr);
		const SceneUpdateFramePacket* const published{ packets->Find<SceneUpdateFramePacket>(FrameSceneKey::Of(&h.scene)) };
		ASSERT_NE(published, nullptr);
		const RenderSceneUpdateResult result{ ApplyFrameSceneUpdate(h.system, *published) };
		packets->MarkApplied(*published); // 変更は適用の印を付けてから退役させる
		EXPECT_FALSE(result.rejected);
		h.binder.CompleteUpdate(result);
		EXPECT_EQ(h.PointLights(), 1u);
		EXPECT_EQ(applier.TrackedObjectCount(), 1u);
		handoff.Retire();

		// 次のフレームは空から始まる(前の scene の更新を引き継がない)。
		(void)handoff.BeginBuild(2, 0.0, 0.0f);
		handoff.Publish();
		EXPECT_EQ(handoff.Published()->Find<SceneUpdateFramePacket>(FrameSceneKey::Of(&h.scene)), nullptr);
		handoff.Retire();

		// 宛先の scene が生きていない更新は捨てる(破棄済みの scene には触らない)。
		{
			SceneUpdateFramePacket stale{};
			stale.scene = &h.scene;
			stale.update.sequence = 0;
			stale.update.sceneEpoch = h.scene.Epoch() + 1000; // 別の世代 = 同じアドレスに作られた別の scene 宛て
			EXPECT_TRUE(ApplyFrameSceneUpdate(h.system, stale).rejected);
		}
		EXPECT_EQ(h.PointLights(), 1u);

		// 破棄: 「外す」もその場では適用されず、次の同期点の packet に載る(窓の外の即時適用は無い)。
		h.world.DestroyEntity(id);
		h.world.FlushPendingDestroys();
		EXPECT_EQ(h.PointLights(), 1u) << "破棄の通知だけでは描画シーンは変わらない";
		h.binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
		RenderSceneUpdate afterDestroy{};
		ASSERT_TRUE(h.binder.TakePendingUpdate(afterDestroy));
		EXPECT_EQ(afterDestroy.removes.size(), 1u);
		EXPECT_TRUE(afterDestroy.pointLights.empty());
		{
			const RenderSceneSyncWindowScope applyWindow{};
			h.binder.CompleteUpdate(applier.Apply(afterDestroy));
		}
		EXPECT_EQ(h.PointLights(), 0u);
		RenderSceneUpdate none2{};
		EXPECT_FALSE(h.binder.TakePendingUpdate(none2));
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
}
