// 静的メッシュの結線の「今の挙動」を、資産の読み込みを通して実デバイスで固定する
// (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6 の段 1。GPU への準備の経路を移す前の基準):
//  - 資産がまだ読めていない参照は描画に出ず、読めた通知で現れる(結線層が資産へ解決したポインタを Component へ書き戻す)
//  - 参照を外す / entity を壊すと、描画から消える
//  - 再読み込み(同じ Guid の新しい世代)で、描画が新しい世代のメッシュへ差し替わる
//  - マテリアルのスロットは「上書き → メッシュの既定 → fallback」の順で決まり、まだ読めていない既定は読めた時に入る
// 途中のフレームの見え方(再読み込みの間に一度消えるか)は、ここでは固定しない(§7-6 で変える予定の所)。
// 各テストは 2 つの経路で回す: その場で GPU 実体を作る経路(プレビュー・ツール)と、準備を描画側の段へ出す経路
// (フレーム駆動。§7-6 の段 2)。後者では、同期点の中で GPU 実体が作られないこと・準備中の資産が生かされることも確かめる。
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRhi/Rhi.h>
#include <ZenTesting/TempDirectory.h>
#include <gtest/gtest.h>
#include "TestMaterialAssets.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zen::test
{
	namespace
	{
		/** WorldRenderAttachment と同じ構成(宣言順 = 初期化順・逆順破棄)+ 資産を書く一時フォルダ。 */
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
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}

			/**
			* フレーム駆動を 1 回ぶん回す: 資産の読み込みの進行 → 描画フレームを開く → 同期点(結線)→ 転送の submit → 描画フレームを閉じる
			* (閉じる時に、退役した GPU 実体が破棄される)。
			*/
			void PumpFrame()
			{
				resources.PumpLoads();
				system.BeginRenderFrame(); // 準備待ちの GPU 実体はここで作られる(RenderMeshSystem::BeginFrame)
				if (deferred)
				{
					DeliverResults();
					Sync();
					HandOff();
				}
				else
				{
					binder.FlushChangedEntities();
				}
				binder.BeginFrame(++frame);
				system.GetUploads().Flush();
				system.EndRenderFrame();
				resources.CollectGarbage(); // フレーム末: 参照 0 になった古い世代の資産が消える(→ その世代の GPU 実体の退役)
			}

			// ---- フレーム駆動(EngineLoop)と同じ段を 1 つずつ(deferred のテストが間を観測する)----
			/** 描画側で終わった準備の結果を結線層へ配る(tick の頭)。 */
			void DeliverResults()
			{
				FrameResults results{};
				CollectMeshPreparationResults(system, results);
				binder.OnMeshPreparationResults(Span<const RenderMeshSystem::PrepareResult>{ results.preparedMeshes.data(), results.preparedMeshes.size() });
			}
			/** 同期点(結線)。フレーム駆動の経路 = 準備の要求と scene の更新は積んだまま残る。 */
			void Sync() { binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred); }
			/** 積まれた要求と scene の更新をフレームパケットへ載せて公開し、描画側へ渡して退役させる。 */
			void HandOff()
			{
				FramePacketSet& packets{ handoff.BeginBuild(frame, 0.0, 0.0f) };
				std::vector<RenderMeshSystem::PrepareRequest> requests{};
				std::vector<RenderMeshSystem::SkinnedPrepareRequest> skinnedRequests{};
				const bool hasRequests{ bridge.TakePendingMeshPreparations(requests) };
				const bool hasSkinnedRequests{ bridge.TakePendingSkinnedMeshPreparations(skinnedRequests) };
				if (hasRequests || hasSkinnedRequests)
				{
					FramePacketWriter<MeshPrepareFramePacket> prepare{ packets.Create<MeshPrepareFramePacket>(FrameSceneKey::Of(&scene)) };
					prepare->requests = std::move(requests);
					prepare->skinnedRequests = std::move(skinnedRequests);
				}
				std::vector<RenderAssetKey> retires{};
				std::vector<RenderAssetKey> skinnedRetires{};
				if (bridge.TakePendingMeshRetires(retires, skinnedRetires))
				{
					FramePacketWriter<MeshRetireFramePacket> retire{ packets.Create<MeshRetireFramePacket>(FrameSceneKey::Of(&scene)) };
					retire->keys = std::move(retires);
					retire->skinnedKeys = std::move(skinnedRetires);
				}
				PublishRenderCommands(system, packets);
				handoff.Publish();
				const FramePacketSet& published{ *handoff.Published() };
				for (const MeshPrepareFramePacket& prepare : published.All<MeshPrepareFramePacket>())
				{
					ApplyMeshPrepare(system, prepare);
					published.MarkApplied(prepare);
				}
				{
					const RenderSceneSyncWindowScope applyWindow{};
					(void)ApplyRenderCommands(system, published); // 積んだ順に(資産の退役より前)
				}
				for (const MeshRetireFramePacket& retire : published.All<MeshRetireFramePacket>())
				{
					ApplyMeshRetire(system, retire); // scene の更新の後
					published.MarkApplied(retire);
				}
				handoff.Retire();
			}

			/** 条件が成り立つまでフレームを回す(資産の読み込みは非同期)。成り立たなければ false。 */
			template<class Predicate>
			[[nodiscard]] bool PumpUntil(Predicate&& predicate)
			{
				for (int32_t attempt{ 0 }; attempt < 2000; ++attempt)
				{
					PumpFrame();
					if (predicate())
					{
						return true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
				}
				return false;
			}

			[[nodiscard]] std::u8string PathOf(const char* const name) const { return (scratch / name).u8string(); }

			/** 三角形 triangleCount 枚のメッシュを cooked .znasset として書く(各三角形 = 1 submesh。slot は三角形の番号)。 */
			[[nodiscard]] bool WriteMesh(const std::u8string& path, const Guid& guid, const uint32_t triangleCount,
				const std::vector<Guid>& defaultMaterials = {})
			{
				RenderMeshData mesh{};
				for (uint32_t t{ 0 }; t < triangleCount; ++t)
				{
					const float x{ static_cast<float>(t) };
					mesh.vertices.push_back(StaticMeshVertex{ { x - 0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } });
					mesh.vertices.push_back(StaticMeshVertex{ { x + 0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } });
					mesh.vertices.push_back(StaticMeshVertex{ { x, 0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 1.0f } });
					mesh.indices.push_back(t * 3);
					mesh.indices.push_back(t * 3 + 1);
					mesh.indices.push_back(t * 3 + 2);
					mesh.subMeshes.push_back(StaticMeshSubMesh{ t * 3, 3, t });
				}
				mesh.boundsMin = Vector3f{ -0.5f, -0.5f, -0.5f };
				mesh.boundsMax = Vector3f{ static_cast<float>(triangleCount), 0.5f, 0.5f };
				mesh.defaultMaterials = defaultMaterials;
				return WriteMeshAssetFile(path.c_str(), guid, mesh);
			}

			/** golden のマテリアルを書いて登録する(ロードはしない)。 */
			[[nodiscard]] bool RegisterMaterial(const Guid& guid, const char* const name)
			{
				const std::u8string path{ PathOf(name) };
				if (!WriteGoldenMaterialFile(path.c_str(), guid))
				{
					return false;
				}
				resources.RegisterAssetPath(ResourceId{ guid }, path);
				return true;
			}

			/** Transform + StaticMesh(資産は Guid だけで指す = 未解決の参照)の entity を作って完成通知する。 */
			[[nodiscard]] EntityHandle AddMeshEntity(const char* const name, const Guid& meshGuid,
				const std::vector<Guid>& overrideMaterials = {})
			{
				const EntityHandle id{ world.CreateEntity(name) };
				Entity* const entity{ world.GetEntity(id) };
				entity->AddComponent(new TransformComponent{});
				auto* const meshComponent{ new StaticMeshComponent{} };
				for (const Guid& material : overrideMaterials)
				{
					meshComponent->OverrideMaterials().Add(TResourcePtr<ResMaterial>{ material });
				}
				meshComponent->SetMesh(TResourcePtr<ResStaticMesh>{ meshGuid });
				entity->AddComponent(meshComponent);
				world.NotifyEntityReady(id);
				return id;
			}

			/** entity の描画インスタンス(ピッキング ID → entity の対応で引く)。無ければ null。 */
			[[nodiscard]] const MeshInstance* FindInstance(const EntityHandle id)
			{
				for (const MeshInstance& instance : scene.GetMeshFeature().Instances())
				{
					if (instance.pickingId != 0 && binder.ResolvePickingId(instance.pickingId) == static_cast<uint64_t>(id))
					{
						return &instance;
					}
				}
				return nullptr;
			}

			[[nodiscard]] uint32_t InstanceCount()
			{
				uint32_t count{ 0 };
				for (const MeshInstance& instance : scene.GetMeshFeature().Instances())
				{
					(void)instance;
					++count;
				}
				return count;
			}

			/** 読み込みを要求する(ゲーム側の「この資産が要る」)。 */
			void Request(const Guid& guid)
			{
				const ResourceId id{ guid };
				resources.RequestRoots(Span<const ResourceId>{ &id, 1 });
			}

			TempDirectory scratch{ "zen_static_mesh_binding" };
			World world{};
			ResourceManager resources{};
			RenderSystem system;
			RenderScene scene;
			RenderResourceBridge bridge;
			RenderSceneBinder binder;
			FrameHandoff handoff{};
			uint64_t frame{ 0 };
			bool deferred{ false }; // true = フレーム駆動の経路(準備を描画側の段へ出す)
		};

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateTestDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}
	}

	namespace
	{
	void RunUnresolvedMeshAppearsWhenTheAssetBecomesReadyAndDisappearsWhenUnbound(const bool deferred)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = deferred;
		h.PumpFrame(); // 初回の同期点(サンプラ設定の初回確認)を先に済ませる

		const Guid meshGuid{ 0x5E01, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 1));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);

		// まだ読めていない資産を指す entity: 描画には出ない(未解決のまま待つ)。
		const EntityHandle entity{ h.AddMeshEntity("mesh", meshGuid) };
		h.PumpFrame();
		h.PumpFrame();
		EXPECT_EQ(h.FindInstance(entity), nullptr) << "資産が読めていないのに描画に出た";
		EXPECT_EQ(h.InstanceCount(), 0u);
		StaticMeshComponent* const component{ h.world.GetEntity(entity)->FindComponentByType<StaticMeshComponent>() };
		ASSERT_NE(component, nullptr);
		EXPECT_EQ(component->Mesh().Get(), nullptr) << "まだ解決していない";

		// 読み込みを要求する → 読めた通知で結線し直され、描画に出る。
		h.Request(meshGuid);
		ASSERT_TRUE(h.PumpUntil([&]() { return h.FindInstance(entity) != nullptr; })) << "資産が読めても描画に出ない(state="
			<< static_cast<int32_t>(h.resources.GetState(ResourceId{ meshGuid })) << ")";
		{
			const MeshInstance* const instance{ h.FindInstance(entity) };
			ASSERT_NE(instance->mesh, nullptr);
			ASSERT_EQ(instance->mesh->SubMeshes().size(), 1u);
			EXPECT_EQ(instance->mesh->SubMeshes()[0].indexCount, 3u);
			ASSERT_EQ(instance->slotMaterials.size(), 1u);
			EXPECT_EQ(instance->slotMaterials[0].paramOffset, h.bridge.FallbackMaterial().paramOffset) << "既定のマテリアルが無い slot は fallback";
		}
		// 結線層は、資産へ解決したポインタを Component へ書き戻している(Component の参照が資産を生かす)。
		ASSERT_NE(component->Mesh().Get(), nullptr);
		EXPECT_EQ(component->Mesh().Get(), h.resources.TryGet<ResStaticMesh>(ResourceId{ meshGuid }).Get());
		EXPECT_EQ(h.InstanceCount(), 1u);

		// 参照を外す → 描画から消える。
		component->SetMesh(TResourcePtr<ResStaticMesh>{});
		h.PumpFrame();
		EXPECT_EQ(h.FindInstance(entity), nullptr);
		EXPECT_EQ(h.InstanceCount(), 0u);

		// 指し直す(資産は読めている)→ 次の同期点で出る。
		component->SetMesh(TResourcePtr<ResStaticMesh>{ meshGuid });
		h.PumpFrame();
		ASSERT_NE(h.FindInstance(entity), nullptr);

		// entity を壊す → 描画から消える。
		h.world.DestroyEntity(entity);
		h.world.FlushPendingDestroys();
		h.PumpFrame();
		EXPECT_EQ(h.InstanceCount(), 0u);
	}
	}

	TEST(StaticMeshBinding, UnresolvedMeshAppearsWhenTheAssetBecomesReadyAndDisappearsWhenUnbound) { RunUnresolvedMeshAppearsWhenTheAssetBecomesReadyAndDisappearsWhenUnbound(false); }
	TEST(StaticMeshBinding, UnresolvedMeshAppearsWhenTheAssetBecomesReadyAndDisappearsWhenUnbound_DeferredPreparation) { RunUnresolvedMeshAppearsWhenTheAssetBecomesReadyAndDisappearsWhenUnbound(true); }

	namespace
	{
	void RunReloadSwapsTheInstanceToTheNewGeneration(const bool deferred)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = deferred;
		h.PumpFrame();

		const Guid meshGuid{ 0x5E02, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 1));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		const EntityHandle entity{ h.AddMeshEntity("mesh", meshGuid) };
		h.Request(meshGuid);
		ASSERT_TRUE(h.PumpUntil([&]() { return h.FindInstance(entity) != nullptr; }));
		const auto triangleCountOf = [&]() -> size_t
		{
			const MeshInstance* const instance{ h.FindInstance(entity) };
			return instance != nullptr && instance->mesh != nullptr ? instance->mesh->SubMeshes().size() : 0u;
		};
		ASSERT_EQ(triangleCountOf(), 1u);
		const uint32_t generation0{ h.resources.TryGet<ResStaticMesh>(ResourceId{ meshGuid })->Generation() };

		// 同じ Guid のファイルを、三角形 2 枚のメッシュで書き直して登録し直す(エディタの再インポートと同じ入口)。
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 2));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		h.binder.OnAssetPathRegistered(meshGuid);

		// 新しい世代が読めたら、描画は新しい世代のメッシュへ差し替わる。それまでの間は、古い世代で描き続ける(消えない。§7-6)。
		RenderMeshSystem& renderMeshes{ h.system.GetRenderMeshSystem() };
		const RenderAssetKey oldKey{ meshGuid, generation0 };
		ASSERT_NE(renderMeshes.Find(oldKey), nullptr);
		uint32_t framesWithoutInstance{ 0 };
		uint32_t framesOnOldGeneration{ 0 };
		ASSERT_TRUE(h.PumpUntil([&]()
		{
			const size_t triangles{ triangleCountOf() };
			framesWithoutInstance += triangles == 0u ? 1u : 0u;
			framesOnOldGeneration += triangles == 1u ? 1u : 0u;
			return triangles == 2u;
		})) << "再読み込みしても描画が新しい世代へ差し替わらない(三角形 " << triangleCountOf() << " 枚のまま)";
		EXPECT_EQ(framesWithoutInstance, 0u) << "再読み込みの間に描画から消えたフレームがある";
		EXPECT_GT(framesOnOldGeneration, 0u) << "新しい世代を待つ間は古い世代で描くはず";
		const TResourcePtr<ResStaticMesh> reloaded{ h.resources.TryGet<ResStaticMesh>(ResourceId{ meshGuid }) };
		ASSERT_TRUE(reloaded.IsValid());
		EXPECT_GT(reloaded->Generation(), generation0) << "再読み込みは新しい世代を作る";
		StaticMeshComponent* const component{ h.world.GetEntity(entity)->FindComponentByType<StaticMeshComponent>() };
		ASSERT_NE(component, nullptr);
		EXPECT_EQ(component->Mesh().Get(), reloaded.Get()) << "Component の参照も新しい世代へ向き直る";
		EXPECT_EQ(h.InstanceCount(), 1u) << "差し替えで描画インスタンスが増えていない";

		// 差し替えの後も安定している(数フレーム回しても同じ)。
		for (int32_t i{ 0 }; i < 4; ++i)
		{
			h.PumpFrame();
		}
		EXPECT_EQ(triangleCountOf(), 2u);
		EXPECT_EQ(h.InstanceCount(), 1u);
		// 古い世代の GPU 実体は、使う物がなくなって資産が消えた後に退役している(新しい世代は残る)。
		EXPECT_EQ(renderMeshes.Find(oldKey), nullptr) << "古い世代の GPU 実体が残っている";
		EXPECT_NE(renderMeshes.Find(RenderAssetKey{ meshGuid, reloaded->Generation() }), nullptr);
	}
	}

	TEST(StaticMeshBinding, ReloadSwapsTheInstanceToTheNewGeneration) { RunReloadSwapsTheInstanceToTheNewGeneration(false); }
	TEST(StaticMeshBinding, ReloadSwapsTheInstanceToTheNewGeneration_DeferredPreparation) { RunReloadSwapsTheInstanceToTheNewGeneration(true); }

	namespace
	{
	void RunMaterialSlotsResolveOverrideThenMeshDefaultThenFallback(const bool deferred)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = deferred;
		h.PumpFrame();

		// マテリアル 4 つ: 上書き用・既定(読み込み済み)・既定(上書きで隠れる)・既定(まだ読めていない)。
		const Guid overrideMaterial{ 0x5E03, 0x10 };
		const Guid shadowedDefault{ 0x5E04, 0x10 };
		const Guid loadedDefault{ 0x5E05, 0x10 };
		const Guid lateDefault{ 0x5E06, 0x10 };
		ASSERT_TRUE(h.RegisterMaterial(overrideMaterial, "override.znasset"));
		ASSERT_TRUE(h.RegisterMaterial(shadowedDefault, "shadowed.znasset"));
		ASSERT_TRUE(h.RegisterMaterial(loadedDefault, "loaded.znasset"));
		ASSERT_TRUE(h.RegisterMaterial(lateDefault, "late.znasset"));
		const TResourcePtr<ResMaterial> overrideLoaded{ h.resources.LoadSync<ResMaterial>(ResourceId{ overrideMaterial }) };
		const TResourcePtr<ResMaterial> shadowedLoaded{ h.resources.LoadSync<ResMaterial>(ResourceId{ shadowedDefault }) };
		const TResourcePtr<ResMaterial> defaultLoaded{ h.resources.LoadSync<ResMaterial>(ResourceId{ loadedDefault }) };
		ASSERT_TRUE(overrideLoaded.IsValid());
		ASSERT_TRUE(shadowedLoaded.IsValid());
		ASSERT_TRUE(defaultLoaded.IsValid());

		// メッシュは slot 4 つ。既定 = { 隠れる既定, 読み込み済みの既定, まだ読めていない既定, なし }。
		const Guid meshGuid{ 0x5E07, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 4, { shadowedDefault, loadedDefault, lateDefault, Guid{} }));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		// Component の上書きは slot 0 だけ。
		const EntityHandle entity{ h.AddMeshEntity("mesh", meshGuid, { overrideMaterial }) };
		h.Request(meshGuid);
		ASSERT_TRUE(h.PumpUntil([&]() { return h.FindInstance(entity) != nullptr; }));

		// マテリアルの結線(パラメータブロックの位置)は、参照するテクスチャの状態が変わると作り直されて位置が変わりうる。
		// だから「どのマテリアルか」は、比べる時点の結線で見る(前に控えた位置と比べない)。
		const uint32_t fallbackOffset{ h.bridge.FallbackMaterial().paramOffset };
		const auto offsetOf = [&](const TResourcePtr<ResMaterial>& material) { return h.bridge.ResolveMaterial(*material).paramOffset; };
		const uint32_t overrideOffset{ offsetOf(overrideLoaded) };
		const uint32_t shadowedOffset{ offsetOf(shadowedLoaded) };
		const uint32_t defaultOffset{ offsetOf(defaultLoaded) };
		// 見分けられる前提(違うマテリアルは違うパラメータブロック)。
		ASSERT_NE(overrideOffset, fallbackOffset);
		ASSERT_NE(overrideOffset, shadowedOffset);
		ASSERT_NE(defaultOffset, shadowedOffset);
		ASSERT_NE(defaultOffset, fallbackOffset);
		{
			const MeshInstance* const instance{ h.FindInstance(entity) };
			ASSERT_EQ(instance->slotMaterials.size(), 4u);
			EXPECT_EQ(instance->slotMaterials[0].paramOffset, overrideOffset) << "slot 0: 上書きが既定より優先";
			EXPECT_EQ(instance->slotMaterials[1].paramOffset, defaultOffset) << "slot 1: 上書きが無ければメッシュの既定";
			EXPECT_EQ(instance->slotMaterials[2].paramOffset, fallbackOffset) << "slot 2: 既定がまだ読めていない間は fallback";
			EXPECT_EQ(instance->slotMaterials[3].paramOffset, fallbackOffset) << "slot 3: 上書きも既定も無ければ fallback";
		}

		// まだ読めていなかった既定が読めたら、その slot に入る(ほかの slot は変わらない)。
		h.Request(lateDefault);
		ASSERT_TRUE(h.PumpUntil([&]()
		{
			const MeshInstance* const instance{ h.FindInstance(entity) };
			return instance != nullptr && instance->slotMaterials.size() == 4u && instance->slotMaterials[2].paramOffset != fallbackOffset;
		})) << "既定のマテリアルが読めても slot に入らない";
		{
			const TResourcePtr<ResMaterial> lateLoaded{ h.resources.TryGet<ResMaterial>(ResourceId{ lateDefault }) };
			ASSERT_TRUE(lateLoaded.IsValid());
			const MeshInstance* const instance{ h.FindInstance(entity) };
			EXPECT_EQ(instance->slotMaterials[2].paramOffset, offsetOf(lateLoaded));
			EXPECT_EQ(instance->slotMaterials[0].paramOffset, offsetOf(overrideLoaded));
			EXPECT_EQ(instance->slotMaterials[1].paramOffset, offsetOf(defaultLoaded));
			EXPECT_EQ(instance->slotMaterials[3].paramOffset, fallbackOffset);
		}

		// 上書きを外すと、slot 0 はメッシュの既定へ戻る。
		StaticMeshComponent* const component{ h.world.GetEntity(entity)->FindComponentByType<StaticMeshComponent>() };
		ASSERT_NE(component, nullptr);
		component->OverrideMaterials().Resize(0);
		component->MarkChanged();
		h.PumpFrame();
		{
			const MeshInstance* const instance{ h.FindInstance(entity) };
			ASSERT_NE(instance, nullptr);
			ASSERT_EQ(instance->slotMaterials.size(), 4u);
			EXPECT_EQ(instance->slotMaterials[0].paramOffset, offsetOf(shadowedLoaded)) << "上書きを外したら、隠れていた既定が出る";
			EXPECT_NE(instance->slotMaterials[0].paramOffset, offsetOf(overrideLoaded));
		}
	}
	}

	TEST(StaticMeshBinding, MaterialSlotsResolveOverrideThenMeshDefaultThenFallback) { RunMaterialSlotsResolveOverrideThenMeshDefaultThenFallback(false); }
	TEST(StaticMeshBinding, MaterialSlotsResolveOverrideThenMeshDefaultThenFallback_DeferredPreparation) { RunMaterialSlotsResolveOverrideThenMeshDefaultThenFallback(true); }

	namespace
	{
	void RunSelectionFollowsTheRenderObject(const bool deferred)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = deferred;
		h.PumpFrame();

		const Guid meshGuid{ 0x5E0A, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 1));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		const EntityHandle first{ h.AddMeshEntity("first", meshGuid) };
		const EntityHandle second{ h.AddMeshEntity("second", meshGuid) };
		h.Request(meshGuid);
		ASSERT_TRUE(h.PumpUntil([&]() { return h.FindInstance(first) != nullptr && h.FindInstance(second) != nullptr; }));
		EXPECT_FALSE(h.FindInstance(first)->selected);

		// 選択する → 次の同期点の後で印が付く(選んでいない方には付かない)。
		const uint64_t selectFirst[]{ static_cast<uint64_t>(first) };
		h.binder.SetSelectedEntities(Span<const uint64_t>{ selectFirst, 1 });
		h.PumpFrame();
		EXPECT_TRUE(h.FindInstance(first)->selected);
		EXPECT_FALSE(h.FindInstance(second)->selected);

		// 選択中の物体を、まだ読めていない別の資産へ指し替える(描画物は外れて待つ)→ 読めたら描画物は作り直される
		// (新しい ID)。結線は続いているので、選択は付いたまま出る。
		const Guid otherGuid{ 0x5E0B, 0x1 };
		const std::u8string otherPath{ h.PathOf("other.znasset") };
		ASSERT_TRUE(h.WriteMesh(otherPath, otherGuid, 2));
		h.resources.RegisterAssetPath(ResourceId{ otherGuid }, otherPath);
		StaticMeshComponent* const component{ h.world.GetEntity(first)->FindComponentByType<StaticMeshComponent>() };
		ASSERT_NE(component, nullptr);
		component->SetMesh(TResourcePtr<ResStaticMesh>{ otherGuid });
		h.PumpFrame();
		ASSERT_EQ(h.FindInstance(first), nullptr) << "別の資産へ指し替えたら、読めるまでは描かない";
		h.Request(otherGuid);
		ASSERT_TRUE(h.PumpUntil([&]() { return h.FindInstance(first) != nullptr; }));
		EXPECT_EQ(h.FindInstance(first)->mesh->SubMeshes().size(), 2u);
		EXPECT_TRUE(h.FindInstance(first)->selected) << "描画物を作り直したら選択の印が落ちた";
		EXPECT_FALSE(h.FindInstance(second)->selected);

		// 選択を入れ替える → 前の印は外れ、新しい方に付く。
		const uint64_t selectSecond[]{ static_cast<uint64_t>(second) };
		h.binder.SetSelectedEntities(Span<const uint64_t>{ selectSecond, 1 });
		h.PumpFrame();
		EXPECT_FALSE(h.FindInstance(first)->selected);
		EXPECT_TRUE(h.FindInstance(second)->selected);

		// 選択を外す。
		h.binder.SetSelectedEntities(Span<const uint64_t>{});
		h.PumpFrame();
		EXPECT_FALSE(h.FindInstance(first)->selected);
		EXPECT_FALSE(h.FindInstance(second)->selected);
	}
	}

	TEST(StaticMeshBinding, SelectionFollowsTheRenderObject) { RunSelectionFollowsTheRenderObject(false); }
	TEST(StaticMeshBinding, SelectionFollowsTheRenderObject_DeferredPreparation) { RunSelectionFollowsTheRenderObject(true); }

	// 準備を描画側の段へ出す経路(§7-6 の段 2)を、フレーム駆動の段を 1 つずつ進めて確かめる:
	// 同期点の中では GPU 実体を作らない → 要求が描画側の待ち行列へ渡る → 描画フレームの頭で作られる → 結果で結び直される。
	TEST(StaticMeshBinding, DeferredPreparationCreatesTheGpuMeshOutsideTheSyncPoint)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = true;
		h.PumpFrame();
		RenderMeshSystem& renderMeshes{ h.system.GetRenderMeshSystem() };

		const Guid meshGuid{ 0x5E08, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 1));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		const TResourcePtr<ResStaticMesh> mesh{ h.resources.LoadSync<ResStaticMesh>(ResourceId{ meshGuid }) };
		ASSERT_TRUE(mesh.IsValid());
		const RenderAssetKey key{ meshGuid, mesh->Generation() };
		ASSERT_NE(mesh->MeshData(), nullptr);
		ASSERT_FALSE(mesh->MeshData()->vertices.empty() && mesh->MeshData()->packedVertexStream.empty()) << "読んだ直後は CPU の描画データがある";
		const EntityHandle entity{ h.AddMeshEntity("mesh", meshGuid) };

		// (1) 同期点: 資産は読めているが、GPU 実体は作られない。準備が要求され、物体は未解決のまま待つ。
		h.resources.PumpLoads();
		h.system.BeginRenderFrame();
		h.DeliverResults();
		h.Sync();
		EXPECT_EQ(renderMeshes.Find(key), nullptr) << "同期点の中で GPU 実体が作られた";
		EXPECT_EQ(h.FindInstance(entity), nullptr);
		EXPECT_EQ(h.bridge.PreparingMeshCount(), 1u) << "準備待ちの表が資産を掴んでいる";
		EXPECT_EQ(renderMeshes.PendingPreparationCount(), 0u) << "まだ描画側へ渡していない";

		// 同じ同期点でもう 1 回結線しても、要求は増えない(同じ資産の要求は 1 回だけ)。
		h.world.GetEntity(entity)->FindComponentByType<StaticMeshComponent>()->MarkChanged();
		h.Sync();
		EXPECT_EQ(h.bridge.PreparingMeshCount(), 1u);

		// (2) 公開して描画側へ渡す: 待ち行列に入るだけで、まだ作られない。
		h.HandOff();
		EXPECT_EQ(renderMeshes.PendingPreparationCount(), 1u) << "要求は 1 件だけ渡る";
		EXPECT_EQ(renderMeshes.Find(key), nullptr);
		h.binder.BeginFrame(++h.frame);
		h.system.GetUploads().Flush();
		h.system.EndRenderFrame();

		// (3) 次の描画フレームの頭: ここで GPU 実体が作られる(同期点の外)。
		h.resources.PumpLoads();
		h.system.BeginRenderFrame();
		EXPECT_NE(renderMeshes.Find(key), nullptr) << "描画フレームの頭で準備されていない";
		EXPECT_EQ(renderMeshes.PendingPreparationCount(), 0u);
		EXPECT_EQ(h.FindInstance(entity), nullptr) << "結果を受け取るまでは結ばれない";
		EXPECT_EQ(h.bridge.PreparingMeshCount(), 1u) << "結果が返るまでピンを持つ";

		// (4) 結果を配る: ピンが外れ、CPU の bulk が捨てられる。
		h.DeliverResults();
		EXPECT_EQ(h.bridge.PreparingMeshCount(), 0u);
		EXPECT_TRUE(mesh->MeshData()->vertices.empty() && mesh->MeshData()->packedVertexStream.empty()) << "GPU 化の後は CPU の bulk を捨てる";

		// (5) 同じ tick の同期点: 準備ができた通知で結び直され、状態が packet に積まれる(GPU 実体はもう作られない = 引くだけ)。
		const size_t meshCount{ renderMeshes.Count() };
		h.Sync();
		EXPECT_EQ(renderMeshes.Count(), meshCount) << "同期点の中で GPU 実体が増えた";
		EXPECT_EQ(h.FindInstance(entity), nullptr) << "同期点の中で描画シーンへ書いた(静的メッシュは packet に積むだけ)";
		// (6) packet を描画側へ渡して適用: ここで描画に出る。
		h.HandOff();
		ASSERT_NE(h.FindInstance(entity), nullptr) << "準備ができても結び直されない";
		EXPECT_EQ(h.FindInstance(entity)->mesh, renderMeshes.Find(key));
		h.binder.BeginFrame(++h.frame);
		h.system.GetUploads().Flush();
		h.system.EndRenderFrame();

		// 準備済みの資産を使う 2 つ目の物体は、待たずに次の同期点で出る。
		const EntityHandle second{ h.AddMeshEntity("second", meshGuid) };
		h.PumpFrame();
		EXPECT_NE(h.FindInstance(second), nullptr);
		EXPECT_EQ(h.bridge.PreparingMeshCount(), 0u);
	}

	// マテリアルの PSO の準備(§7-6 の段 3a): 同期点の中では PSO を作らずに生成を頼むだけで、作るのは描画フレームの頭。
	// PSO が揃うまで物は出ない(既定のマテリアルで一瞬出ることが無い)。
	TEST(StaticMeshBinding, DeferredMaterialPipelinesAreRequestedInTheSyncPointAndCreatedOutside)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = true;
		h.PumpFrame();
		MaterialShaderCache& pipelines{ h.system.GetMaterialShaderCache() };

		const Guid material{ 0x5E10, 0x10 };
		ASSERT_TRUE(h.RegisterMaterial(material, "material.znasset"));
		ASSERT_TRUE(h.resources.LoadSync<ResMaterial>(ResourceId{ material }).IsValid());
		const Guid meshGuid{ 0x5E11, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 1));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		ASSERT_TRUE(h.resources.LoadSync<ResStaticMesh>(ResourceId{ meshGuid }).IsValid());
		const EntityHandle entity{ h.AddMeshEntity("mesh", meshGuid, { material }) };
		const uint32_t fallbackOffset{ h.bridge.FallbackMaterial().paramOffset };

		// フレーム駆動の段を 1 つずつ進める。同期点が PSO の生成を頼むのを見届け、その要求が次の描画フレームの頭で片付くことを確かめる。
		bool sawRequest{ false };
		bool appeared{ false };
		for (int32_t frame{ 0 }; frame < 200 && !appeared; ++frame)
		{
			h.resources.PumpLoads();
			h.system.BeginRenderFrame();
			EXPECT_EQ(pipelines.PendingDeferredCreationCount(), 0u) << "描画フレームの頭で、頼まれた PSO が片付いていない";
			h.DeliverResults();
			const uint64_t createdBefore{ pipelines.CreatedPipelineCount() };
			h.Sync();
			EXPECT_EQ(pipelines.CreatedPipelineCount(), createdBefore) << "同期点の中で PSO を作った";
			if (pipelines.PendingDeferredCreationCount() != 0)
			{
				sawRequest = true;
				EXPECT_EQ(h.bridge.PreparingMaterialCount(), 1u) << "PSO を待っているマテリアルとして数えられていない";
			}
			h.HandOff();
			if (const MeshInstance* const instance{ h.FindInstance(entity) })
			{
				appeared = true;
				ASSERT_EQ(instance->slotMaterials.size(), 1u);
				EXPECT_NE(instance->slotMaterials[0].paramOffset, fallbackOffset) << "PSO を待つ間に、既定のマテリアルで出た";
			}
			h.binder.BeginFrame(++h.frame);
			h.system.GetUploads().Flush();
			h.system.EndRenderFrame();
			h.resources.CollectGarbage();
		}
		EXPECT_TRUE(appeared) << "PSO が片付いても物が出ない";
		EXPECT_TRUE(sawRequest) << "同期点が PSO の生成を頼んでいない(その場で作った / 何も頼まなかった)";
		EXPECT_EQ(h.bridge.PreparingMaterialCount(), 0u);
	}

	// 準備の途中で再読み込みが来ても、古い世代の準備は取り消さない(準備待ちの表が資産を生かしている)。最後は新しい世代で描き、
	// 古い世代の GPU 実体は、資産が消えた後に退役する。
	TEST(StaticMeshBinding, ReloadWhilePreparingEndsOnTheNewGenerationAndRetiresTheOld)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RegisterEngineComponentRenderBinders();
		Harness h{ std::move(device) };
		h.deferred = true;
		h.PumpFrame();
		RenderMeshSystem& renderMeshes{ h.system.GetRenderMeshSystem() };

		const Guid meshGuid{ 0x5E09, 0x1 };
		const std::u8string meshPath{ h.PathOf("mesh.znasset") };
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 1));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		const uint32_t generation0{ h.resources.LoadSync<ResStaticMesh>(ResourceId{ meshGuid })->Generation() };
		const EntityHandle entity{ h.AddMeshEntity("mesh", meshGuid) };

		// 同期点で準備を要求し、描画側の待ち行列へ渡す(まだ作られていない)。
		h.resources.PumpLoads();
		h.system.BeginRenderFrame();
		h.DeliverResults();
		h.Sync();
		h.HandOff();
		ASSERT_EQ(renderMeshes.PendingPreparationCount(), 1u);
		h.binder.BeginFrame(++h.frame);
		h.system.GetUploads().Flush();
		h.system.EndRenderFrame();

		// 作られる前に再読み込み: 三角形 2 枚で書き直して登録し直す。
		ASSERT_TRUE(h.WriteMesh(meshPath, meshGuid, 2));
		h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
		h.binder.OnAssetPathRegistered(meshGuid);

		const auto triangleCountOf = [&]() -> size_t
		{
			const MeshInstance* const instance{ h.FindInstance(entity) };
			return instance != nullptr && instance->mesh != nullptr ? instance->mesh->SubMeshes().size() : 0u;
		};
		ASSERT_TRUE(h.PumpUntil([&]() { return triangleCountOf() == 2u; })) << "再読み込みの後、新しい世代で出ない(三角形 " << triangleCountOf() << " 枚)";
		ASSERT_TRUE(h.PumpUntil([&]() { return renderMeshes.Find(RenderAssetKey{ meshGuid, generation0 }) == nullptr; }))
			<< "古い世代の資産が消えても GPU 実体が残っている";
		EXPECT_EQ(triangleCountOf(), 2u);
		EXPECT_EQ(h.bridge.PreparingMeshCount(), 0u);
		EXPECT_EQ(renderMeshes.PendingPreparationCount(), 0u);
		EXPECT_EQ(h.InstanceCount(), 1u);
	}

	// ---- スキンメッシュの結線(所有 packet 経路。§7-6): 静的メッシュと同じ規則で、準備済みの資産だけを結び、再読み込みの間は古い世代で描く ----
	namespace
	{
		/** joint 2 つのスキンメッシュ(三角形 triangleCount 枚)を cooked .znasset として書く。 */
		[[nodiscard]] bool WriteSkinnedMesh(const std::u8string& path, const Guid& guid, const uint32_t triangleCount)
		{
			SkinnedRenderMeshData mesh{};
			for (uint32_t t{ 0 }; t < triangleCount; ++t)
			{
				const float x{ static_cast<float>(t) };
				mesh.base.vertices.push_back(StaticMeshVertex{ { x - 0.4f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } });
				mesh.base.vertices.push_back(StaticMeshVertex{ { x + 0.4f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } });
				mesh.base.vertices.push_back(StaticMeshVertex{ { x, 1.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 1.0f } });
				for (uint32_t corner{ 0 }; corner < 3; ++corner)
				{
					SkinWeight weight{};
					weight.joints[0] = corner == 2 ? uint16_t{ 1 } : uint16_t{ 0 };
					weight.weights[0] = 65535;
					mesh.weights.push_back(weight);
					mesh.base.indices.push_back(t * 3 + corner);
				}
			}
			mesh.base.subMeshes.push_back(StaticMeshSubMesh{ 0, triangleCount * 3, 0 });
			mesh.base.boundsMin = Vector3f{ -0.5f, 0.0f, -0.5f };
			mesh.base.boundsMax = Vector3f{ static_cast<float>(triangleCount), 1.5f, 0.5f };
			mesh.skinJointPathHashes = { HashJointPath(u8"root"), HashJointPath(u8"root/spine") };
			mesh.inverseBind.assign(24, 0.0f);
			mesh.inverseBind[0] = mesh.inverseBind[5] = mesh.inverseBind[10] = 1.0f;
			mesh.inverseBind[12] = mesh.inverseBind[17] = mesh.inverseBind[22] = 1.0f;
			mesh.jointBounds = { 1.0f, 1.5f };
			mesh.quantBoundsMin = Vector3f{ -2.0f, -1.0f, -2.0f };
			mesh.quantBoundsMax = Vector3f{ static_cast<float>(triangleCount) + 2.0f, 3.0f, 2.0f };
			return WriteSkinnedMeshAssetFile(path.c_str(), guid, mesh);
		}

		void RunSkinnedMeshAppearsReloadsAndDisappears(const bool deferred)
		{
			std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
			if (!device)
			{
				GTEST_SKIP() << "RHI デバイスを生成できません。";
			}
			RegisterEngineComponentRenderBinders();
			Harness h{ std::move(device) };
			h.deferred = deferred;
			h.PumpFrame();
			RenderMeshSystem& renderMeshes{ h.system.GetRenderMeshSystem() };
			SkinningFeature& skinning{ h.scene.GetSkinningFeature() };

			const Guid meshGuid{ 0x5E20, 0x1 };
			const std::u8string meshPath{ h.PathOf("skinned.znasset") };
			ASSERT_TRUE(WriteSkinnedMesh(meshPath, meshGuid, 1));
			h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);

			// まだ読めていない資産を指す entity: 描画には出ない。
			const EntityHandle entity{ h.world.CreateEntity("skinned") };
			h.world.GetEntity(entity)->AddComponent(new TransformComponent{});
			auto* const component{ new SkinnedMeshComponent{} };
			component->SetMesh(TResourcePtr<ResSkinnedMesh>{ meshGuid });
			h.world.GetEntity(entity)->AddComponent(component);
			h.world.NotifyEntityReady(entity);
			h.PumpFrame();
			EXPECT_EQ(h.FindInstance(entity), nullptr);
			EXPECT_EQ(skinning.ObjectCount(), 0u);

			// 読み込みを要求する → 読めて、GPU への準備が済んでから出る。
			h.Request(meshGuid);
			ASSERT_TRUE(h.PumpUntil([&]() { return h.FindInstance(entity) != nullptr; })) << "スキンメッシュが読めても描画に出ない(state="
				<< static_cast<int32_t>(h.resources.GetState(ResourceId{ meshGuid })) << ")";
			EXPECT_EQ(skinning.ObjectCount(), 1u);
			const auto indexCountOf = [&]() -> uint32_t
			{
				const MeshInstance* const instance{ h.FindInstance(entity) };
				return instance != nullptr && instance->mesh != nullptr && !instance->mesh->SubMeshes().empty()
					? instance->mesh->SubMeshes()[0].indexCount : 0u;
			};
			EXPECT_EQ(indexCountOf(), 3u);
			// 世代だけ控える(資産への参照をここで持ち続けない = 古い世代が消えるのを妨げない)。
			RenderAssetKey oldKey{ meshGuid, 0 };
			{
				const TResourcePtr<ResSkinnedMesh> loaded{ h.resources.TryGet<ResSkinnedMesh>(ResourceId{ meshGuid }, LoadPolicy::SelfOnly) };
				ASSERT_TRUE(loaded.IsValid());
				oldKey.generation = loaded->Generation();
			}
			ASSERT_NE(renderMeshes.FindSkinned(oldKey), nullptr);
			EXPECT_EQ(h.bridge.PreparingMeshCount(), 0u);
			// 毎フレームの入力(ポーズ・境界・LOD)が同じ描画物へ届いている(スキン済みの頂点の供給元が入る)。
			h.PumpFrame();
			ASSERT_NE(h.FindInstance(entity), nullptr);
			EXPECT_TRUE(h.FindInstance(entity)->skinning != SkinningHandle{}) << "毎フレームのスキニングの入力が描画物へ届いていない";

			// 再読み込み(三角形 2 枚): 新しい世代が使えるまで古い世代で描き続け(消えない)、その後に差し替わる。
			ASSERT_TRUE(WriteSkinnedMesh(meshPath, meshGuid, 2));
			h.resources.RegisterAssetPath(ResourceId{ meshGuid }, meshPath);
			h.binder.OnAssetPathRegistered(meshGuid);
			uint32_t framesWithoutInstance{ 0 };
			ASSERT_TRUE(h.PumpUntil([&]()
			{
				const uint32_t indexCount{ indexCountOf() };
				framesWithoutInstance += indexCount == 0u ? 1u : 0u;
				return indexCount == 6u;
			})) << "再読み込みしても新しい世代へ差し替わらない(index " << indexCountOf() << ")";
			EXPECT_EQ(framesWithoutInstance, 0u) << "再読み込みの間に描画から消えたフレームがある";
			EXPECT_EQ(skinning.ObjectCount(), 1u) << "差し替えで描画物が増えていない";
			EXPECT_EQ(h.InstanceCount(), 1u);
			// 古い世代の GPU 実体は、資産が消えた後に退役する。
			ASSERT_TRUE(h.PumpUntil([&]() { return renderMeshes.FindSkinned(oldKey) == nullptr; })) << "古い世代の GPU 実体が残っている";
			EXPECT_EQ(indexCountOf(), 6u);

			// 参照を外す → 描画から消える(メッシュのインスタンスもスキニングのインスタンスも)。
			component->SetMesh(TResourcePtr<ResSkinnedMesh>{});
			h.PumpFrame();
			EXPECT_EQ(h.FindInstance(entity), nullptr);
			EXPECT_EQ(skinning.ObjectCount(), 0u);
			EXPECT_EQ(h.InstanceCount(), 0u);
		}
	}

	TEST(SkinnedMeshBinding, AppearsAfterPreparationKeepsOldGenerationOnReloadAndDisappears) { RunSkinnedMeshAppearsReloadsAndDisappears(false); }
	TEST(SkinnedMeshBinding, AppearsAfterPreparationKeepsOldGenerationOnReloadAndDisappears_Deferred) { RunSkinnedMeshAppearsReloadsAndDisappears(true); }
}
