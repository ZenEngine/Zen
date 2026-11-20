// World Partition の静的ジオメトリの受け手(WorldPartitionRenderSink)が、StaticMeshComponent の結線と同じ経路
// (コマンド = RenderCommandList)で描画に出ることを、資産の読み込みを通して実デバイスで確かめる
// (Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6):
//  - セルの準備は、資産が読めて、メッシュの GPU への準備が済むまで待つ
//  - AddCell / RemoveCell は描画シーンへ直接書かない(packet に積むだけ。次の同期点の packet が適用されて出る / 消える)
//  - セルを放して資産が外れると、その世代の GPU 実体が退役する
// 2 つの経路で回す: その場で適用する経路(プレビュー・ツール)と、フレーム駆動の経路(準備と適用を描画側の段へ出す)。
#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/WorldPartitionRenderSink.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZenTesting/TempDirectory.h>
#include <gtest/gtest.h>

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
		/** World + 描画の添付(scene / bridge / 結線 / WP の受け手)+ 資産を書く一時フォルダ。破棄は宣言の逆順。 */
		struct SinkHarness final
		{
			explicit SinkHarness(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
				, attachment{ world, system, resources }
			{
				RegisterEngineResourceTypes(resources);
			}

			~SinkHarness()
			{
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}

			[[nodiscard]] WorldPartitionRenderSink& Sink() { return attachment.PartitionSink(); }
			[[nodiscard]] RenderMeshSystem& RenderMeshes() { return system.GetRenderMeshSystem(); }

			/** フレーム駆動を 1 回ぶん回す(StaticMeshBindingTest の Harness::PumpFrame と同じ段)。 */
			void PumpFrame()
			{
				resources.PumpLoads();
				system.BeginRenderFrame(); // 準備待ちの GPU 実体はここで作られる
				RenderSceneBinder& binder{ attachment.Binding() };
				if (deferred)
				{
					FrameResults results{};
					CollectMeshPreparationResults(system, results);
					binder.OnMeshPreparationResults(
						Span<const RenderMeshSystem::PrepareResult>{ results.preparedMeshes.data(), results.preparedMeshes.size() });
					binder.FlushChangedEntities(RenderSceneBinder::SyncPointApply::Deferred);
					HandOff();
				}
				else
				{
					binder.FlushChangedEntities();
				}
				binder.BeginFrame(++frame);
				system.GetUploads().Flush();
				system.EndRenderFrame();
				resources.CollectGarbage();
			}

			/** 積まれた要求・scene の更新・退役をフレームパケットへ載せて公開し、描画側へ渡す(EngineLoop と同じ順)。 */
			void HandOff()
			{
				RenderScene& scene{ attachment.Scene() };
				RenderResourceBridge& bridge{ attachment.Bridge() };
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
				{
					const RenderSceneSyncWindowScope applyWindow{};
					(void)ApplyRenderCommands(system, published); // 積んだ順に(資産の退役より前)
				}
				for (const MeshPrepareFramePacket& prepare : published.All<MeshPrepareFramePacket>())
				{
					ApplyMeshPrepare(system, prepare);
					published.MarkApplied(prepare);
				}
				for (const MeshRetireFramePacket& retire : published.All<MeshRetireFramePacket>())
				{
					ApplyMeshRetire(system, retire);
					published.MarkApplied(retire);
				}
				handoff.Retire();
			}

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

			/** 三角形 1 枚のメッシュを cooked .znasset として書いて登録する(ロードはしない)。 */
			[[nodiscard]] bool RegisterMesh(const Guid& guid, const char* const name)
			{
				RenderMeshData mesh{};
				mesh.vertices.push_back(StaticMeshVertex{ { -0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.0f, 0.0f } });
				mesh.vertices.push_back(StaticMeshVertex{ { 0.5f, -0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f } });
				mesh.vertices.push_back(StaticMeshVertex{ { 0.0f, 0.5f, 0.0f }, { 0.0f, 0.0f, 1.0f }, { 0.5f, 1.0f } });
				mesh.indices = { 0, 1, 2 };
				mesh.subMeshes.push_back(StaticMeshSubMesh{ 0, 3, 0 });
				mesh.boundsMin = Vector3f{ -0.5f, -0.5f, -0.5f };
				mesh.boundsMax = Vector3f{ 0.5f, 0.5f, 0.5f };
				const std::u8string path{ (scratch / name).u8string() };
				if (!WriteMeshAssetFile(path.c_str(), guid, mesh))
				{
					return false;
				}
				resources.RegisterAssetPath(ResourceId{ guid }, path);
				return true;
			}

			[[nodiscard]] uint32_t InstanceCount()
			{
				uint32_t count{ 0 };
				for (const MeshInstance& instance : attachment.Scene().GetMeshFeature().Instances())
				{
					(void)instance;
					++count;
				}
				return count;
			}

			TempDirectory scratch{ "zen_wp_render_sink" };
			ResourceManager resources{};
			RenderSystem system;
			World world{};
			WorldRenderAttachment attachment; // world・system より先に死ぬ
			FrameHandoff handoff{};
			uint64_t frame{ 0 };
			bool deferred{ false };
		};

		void RunCellAppearsAfterPreparationAndDisappearsOnRemove(const bool deferred)
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			if (!device)
			{
				GTEST_SKIP() << "RHI デバイスを生成できません。";
			}
			RegisterEngineComponentRenderBinders();
			SinkHarness h{ std::move(device) };
			h.deferred = deferred;
			h.PumpFrame();

			const Guid meshGuid{ 0x5F01, 0x1 };
			ASSERT_TRUE(h.RegisterMesh(meshGuid, "mesh.znasset"));
			wp::StaticGeometryChunk chunk{};
			chunk.assets.push_back(meshGuid);
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				wp::StaticGeometryInstance instance{};
				instance.mesh = 0;
				instance.translation = Vector3f{ static_cast<float>(i) * 10.0f, 0.0f, 0.0f };
				chunk.instances.push_back(instance);
			}
			constexpr uint32_t kCell{ 7 };

			// 準備: 資産が読めて、GPU への準備が済むまで false。その間は描画に何も出ない。
			EXPECT_FALSE(h.Sink().PrepareCell(kCell, chunk)) << "読めていない資産で準備が済んだ";
			ASSERT_TRUE(h.PumpUntil([&]() { return h.Sink().PrepareCell(kCell, chunk); })) << "セルの準備が終わらない";
			EXPECT_EQ(h.InstanceCount(), 0u);
			const TResourcePtr<ResStaticMesh> mesh{ h.resources.TryGet<ResStaticMesh>(ResourceId{ meshGuid }, LoadPolicy::SelfOnly) };
			ASSERT_TRUE(mesh.IsValid());
			const RenderAssetKey key{ meshGuid, mesh->Generation() };
			EXPECT_NE(h.RenderMeshes().Find(key), nullptr) << "準備が済んだのに GPU 実体が無い";
			EXPECT_EQ(h.attachment.Bridge().PreparingMeshCount(), 0u);

			// 公開: 描画シーンへは直接書かない。次の同期点の packet が適用されて出る。
			h.Sink().AddCell(kCell, chunk);
			EXPECT_EQ(h.Sink().GetRegisteredInstanceCount(), 3u);
			EXPECT_EQ(h.InstanceCount(), 0u) << "AddCell が描画シーンへ直接書いた";
			h.PumpFrame();
			ASSERT_EQ(h.InstanceCount(), 3u);
			{
				float maxX{ 0.0f };
				uint32_t seeds[3]{};
				uint32_t index{ 0 };
				for (const MeshInstance& instance : h.attachment.Scene().GetMeshFeature().Instances())
				{
					EXPECT_EQ(instance.mesh, h.RenderMeshes().Find(key));
					EXPECT_EQ(instance.pickingId, 0u) << "Entity の無い個体は選択の対象外";
					ASSERT_EQ(instance.slotMaterials.size(), 1u);
					const float x{ instance.transform.GetColumn(3).GetX() }; // 平行移動 = 列 3
					maxX = x > maxX ? x : maxX;
					seeds[index++] = instance.randomSeed;
				}
				EXPECT_FLOAT_EQ(maxX, 20.0f) << "個体の姿勢が渡っていない";
				EXPECT_TRUE(seeds[0] != seeds[1] && seeds[1] != seeds[2] && seeds[0] != seeds[2]) << "個体ごとの乱数の種が同じ";
			}

			// 取り下げ: これも packet に積むだけ。次の同期点で消える。
			h.Sink().RemoveCell(kCell);
			EXPECT_EQ(h.Sink().GetRegisteredInstanceCount(), 0u);
			EXPECT_EQ(h.InstanceCount(), 3u) << "RemoveCell が描画シーンへ直接書いた";
			h.Sink().ReleaseCell(kCell);
			h.PumpFrame();
			EXPECT_EQ(h.InstanceCount(), 0u);
			EXPECT_NE(h.RenderMeshes().Find(key), nullptr) << "資産が生きている間は GPU 実体も残る";
		}

		void RunUnloadedAssetRetiresItsGpuMesh(const bool deferred)
		{
			std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
			if (!device)
			{
				GTEST_SKIP() << "RHI デバイスを生成できません。";
			}
			RegisterEngineComponentRenderBinders();
			SinkHarness h{ std::move(device) };
			h.deferred = deferred;
			h.PumpFrame();

			const Guid meshGuid{ 0x5F02, 0x1 };
			ASSERT_TRUE(h.RegisterMesh(meshGuid, "mesh.znasset"));
			wp::StaticGeometryChunk chunk{};
			chunk.assets.push_back(meshGuid);
			chunk.instances.push_back(wp::StaticGeometryInstance{});
			constexpr uint32_t kCell{ 3 };
			ASSERT_TRUE(h.PumpUntil([&]() { return h.Sink().PrepareCell(kCell, chunk); }));
			h.Sink().AddCell(kCell, chunk);
			h.PumpFrame();
			ASSERT_EQ(h.InstanceCount(), 1u);
			const RenderAssetKey key{ meshGuid,
				h.resources.TryGet<ResStaticMesh>(ResourceId{ meshGuid }, LoadPolicy::SelfOnly)->Generation() };
			ASSERT_NE(h.RenderMeshes().Find(key), nullptr);

			// セルが資産を掴んでいる間は外れない(描いている GPU 実体が消えない)。
			EXPECT_TRUE(h.resources.UnloadUnreferenced(Span<const Guid>{ &meshGuid, 1 }).empty()) << "使っている資産が外れた";

			// セルを取り下げて放す → 資産を外す → その世代の GPU 実体が退役する(描画物の「外す」が適用された後)。
			h.Sink().RemoveCell(kCell);
			h.Sink().ReleaseCell(kCell);
			EXPECT_EQ(h.resources.UnloadUnreferenced(Span<const Guid>{ &meshGuid, 1 }).size(), 1u);
			EXPECT_NE(h.RenderMeshes().Find(key), nullptr) << "同期点を待たずに退役した";
			ASSERT_TRUE(h.PumpUntil([&]() { return h.RenderMeshes().Find(key) == nullptr; })) << "外れた資産の GPU 実体が残っている";
			EXPECT_EQ(h.InstanceCount(), 0u);
		}
	}

	TEST(WorldPartitionRenderSink, CellAppearsAfterPreparationAndDisappearsOnRemove) { RunCellAppearsAfterPreparationAndDisappearsOnRemove(false); }
	TEST(WorldPartitionRenderSink, CellAppearsAfterPreparationAndDisappearsOnRemove_Deferred) { RunCellAppearsAfterPreparationAndDisappearsOnRemove(true); }
	TEST(WorldPartitionRenderSink, UnloadedAssetRetiresItsGpuMesh) { RunUnloadedAssetRetiresItsGpuMesh(false); }
	TEST(WorldPartitionRenderSink, UnloadedAssetRetiresItsGpuMesh_Deferred) { RunUnloadedAssetRetiresItsGpuMesh(true); }
}
