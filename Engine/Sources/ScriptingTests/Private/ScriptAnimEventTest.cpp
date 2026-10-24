#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnMeshCook/SkinnedMesh.h>

#include <memory>
#include <utility>
#include "ScriptTestManagedDirectory.h"

// ClipMarker → AnimEventRecord → Dispatcher → C#(§3-6)の実 CoreCLR 往復:
// procedural な骨格/スキンメッシュ/マーカー付きクリップを ResourceManager へ登録し、
// AnimationEventProbeScript が Play → 毎フレーム PollEvents(前フレーム PreRender の評価結果)。
// ループ 2 周目の再発火まで観測し、重複配送が無いこと(受信総数=2)を確認する。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.AnimationEventProbeScript" };
		constexpr Guid kSkeletonGuid{ 0x5E1, 0x1 };
		constexpr Guid kMeshGuid{ 0x5E2, 0x1 };
		constexpr Guid kClipGuid{ 0xA71E, 0x1 }; // C# AnimationEventProbeScript.ClipRef と一致
		constexpr uint64_t kMarkerHash{ 0xBEEF };  // 同 MarkerHash と一致

		[[nodiscard]] SkeletonData MakeSkeleton()
		{
			SkeletonData skeleton{};
			SkeletonJointData root{};
			root.pathHash = HashJointPath(u8"root");
			root.parentIndex = -1;
			skeleton.joints.push_back(root);
			return skeleton;
		}

		/** duration=1s(frameRate=1, 2 フレーム)・マーカー {kMarkerHash, 0.5s} のクリップ。 */
		[[nodiscard]] AnimClipData MakeClip()
		{
			AnimClipData clip{};
			clip.frameRate = 1.0f;
			clip.frameCount = 2;
			clip.duration = 1.0f;
			clip.jointPathHashes = { HashJointPath(u8"root") };
			for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
			{
				clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
				clip.translations.insert(clip.translations.end(), { 0.0f, 0.0f, 0.0f });
				clip.scales.push_back(1.0f);
			}
			clip.markers = { AnimClipMarker{ .markerHash = kMarkerHash, .time = 0.5f } };
			return clip;
		}
	}

	TEST(ScriptAnimEventTest, ClipMarkerRoundTripsToScript)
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

		// procedural リソース(骨格/骨格結合のみのメッシュ/マーカー付きクリップ)。
		{
			ResSkeleton skeleton{ ResSkeleton::FromSkeletonData(MakeSkeleton()) };
			skeleton.SetSourceGuid(kSkeletonGuid);
			(void)resources.AddProcedural<ResSkeleton>(std::move(skeleton));
			ResAnimClip clip{ ResAnimClip::FromClipData(MakeClip()) };
			clip.SetSourceGuid(kClipGuid);
			(void)resources.AddProcedural<ResAnimClip>(std::move(clip));
		}
		ResSkinnedMesh meshResource{ ResSkinnedMesh::FromSkeletonBinding(kSkeletonGuid) };
		meshResource.SetSourceGuid(kMeshGuid);
		const TResourcePtr<ResSkinnedMesh> mesh{
			resources.AddProcedural<ResSkinnedMesh>(std::move(meshResource)) };

		// アニメーションアスペクト(PreRender tick 有効=Gather→Evaluate→Commit が回る)。
		world.Subsystems().Register<WorldAnimationAttachment>(&scheduler, resources);
		ASSERT_TRUE(world.Subsystems().Initialize());

		const EntityHandle target{ world.CreateEntity("anim-events") };
		{
			Entity* const entity{ world.GetEntity(target) };
			entity->AddComponent(new TransformComponent{});
			auto* const meshComponent{ new SkinnedMeshComponent{} };
			meshComponent->SetMesh(mesh);
			entity->AddComponent(meshComponent);
			world.NotifyEntityReady(target);
		}

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			sink->OnScriptAttached(target, StringView{ kProbeType }, {});

			// dt=0.2s × 10 フレーム(Update → PreRender)。マーカー 0.5s は評価 #3(0.4→0.6)と
			// 2 周目の #8(1.4→1.6)で発火し、それぞれ翌フレームの Update で観測される。
			for (uint64_t frame = 1; frame <= 10; ++frame)
			{
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 0.2f, .frameNumber = frame });
				scheduler.Tick(TickGroup::PreRender, TickInfo{ .deltaSeconds = 0.2f, .frameNumber = frame });
			}

			const TransformComponent* const transform{
				world.GetEntity(target)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(transform, nullptr);
			// X=フラグ(1=ハンドル有効 | 2=イベント受信 | 4=hash/clipTime/weight 一致)。
			EXPECT_EQ(static_cast<int>(transform->GetLocalTranslation().GetX()), 7);
			// Y=受信総数: ループ 2 周で 2(重複配送なし・取りこぼしなし)。
			EXPECT_EQ(static_cast<int>(transform->GetLocalTranslation().GetY()), 2);

			sink->OnScriptDetached(target, StringView{ kProbeType });
		}
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
