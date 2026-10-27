#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <gtest/gtest.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <utility>
#include <cstdint>

// WorldAnimationAttachment がどの経路で足されたスキンメッシュを評価対象にするか(#88)。
using namespace zen;

namespace
{
	constexpr Guid kSkeletonGuid{ 0xB1D, 0x1 };
	constexpr Guid kMeshGuid{ 0xB1D, 0x2 };
	constexpr Guid kClipGuid{ 0xB1D, 0x3 };
	constexpr float kClipRootX{ 2.5f };

	/** root だけの骨格・root.x が一定のクリップ・その骨格を指すスキンメッシュを資源に積む。 */
	[[nodiscard]] TResourcePtr<ResSkinnedMesh> AddProceduralRig(ResourceManager& resources)
	{
		SkeletonData skeletonData{};
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		skeletonData.joints.push_back(root);
		ResSkeleton skeleton{ ResSkeleton::FromSkeletonData(skeletonData) };
		skeleton.SetSourceGuid(kSkeletonGuid);
		(void)resources.AddProcedural<ResSkeleton>(std::move(skeleton));

		AnimClipData clipData{};
		clipData.frameRate = 30.0f;
		clipData.frameCount = 2;
		clipData.duration = 1.0f / 30.0f;
		clipData.jointPathHashes = { HashJointPath(u8"root") };
		for (uint32_t frame = 0; frame < clipData.frameCount; ++frame)
		{
			clipData.rotations.insert(clipData.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clipData.translations.insert(clipData.translations.end(), { kClipRootX, 0.0f, 0.0f });
			clipData.scales.push_back(1.0f);
		}
		ResAnimClip clip{ ResAnimClip::FromClipData(clipData) };
		clip.SetSourceGuid(kClipGuid);
		(void)resources.AddProcedural<ResAnimClip>(std::move(clip));

		ResSkinnedMesh mesh{ ResSkinnedMesh::FromSkeletonBinding(kSkeletonGuid) };
		mesh.SetSourceGuid(kMeshGuid);
		return resources.AddProcedural<ResSkinnedMesh>(std::move(mesh));
	}

	/** スクリプトの World.CreateEntity(ScriptHost の NativeCreateEntity)と同じ: Transform 付きで作り、その場で完成を通知する。 */
	EntityHandle CreateEntityLikeScript(World& world, const char* const name)
	{
		const EntityHandle id{ world.CreateEntity(name) };
		world.GetEntity(id)->AddComponent(new TransformComponent{});
		world.NotifyEntityReady(id);
		return id;
	}
}

TEST(AnimAttachmentBindingTest, SkinnedMeshAddedAfterScriptCreateEntityIsAnimated)
{
	ResourceManager resources{};
	const TResourcePtr<ResSkinnedMesh> mesh{ AddProceduralRig(resources) };
	World world{};
	world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
	ASSERT_TRUE(world.Subsystems().Initialize());

	// スクリプトの World.CreateEntity + AddComponent と同じ経路: 作った時点で完成、スキンメッシュは完成後に足す(#88)。
	const EntityHandle actor{ CreateEntityLikeScript(world, "Actor") };
	{
		Entity* const entity{ world.GetEntity(actor) };
		auto* const meshComponent{ new SkinnedMeshComponent{} };
		meshComponent->SetMesh(mesh);
		entity->AddComponent(meshComponent);
	}
	WorldAnimationAttachment& animation{ *world.Subsystems().Get<WorldAnimationAttachment>() };

	AnimPlayRequest request{};
	request.clip = TResourcePtr<ResAnimClip>{ kClipGuid };
	request.loop = true;
	const AnimPlaybackHandle handle{ animation.Play(actor, request) };
	ASSERT_TRUE(handle.IsValid()) << "後から足したスキンメッシュが評価対象になっていない";

	animation.EvaluatePoses(1.0f / 60.0f);
	AnimTransform root{};
	ASSERT_TRUE(animation.TryGetSocketTransform(actor, HashJointPath(u8"root"), root));
	EXPECT_NEAR(root.translation.GetX(), kClipRootX, 1e-4f);
	world.Subsystems().Deinitialize();
}

TEST(AnimAttachmentBindingTest, MeshSetAfterAddComponentIsPickedUpAtEvaluation)
{
	// スクリプトの実際の順序: AddComponent(メッシュ未設定)→ Play → 評価 → Mesh を入れる → 評価。
	ResourceManager resources{};
	const TResourcePtr<ResSkinnedMesh> mesh{ AddProceduralRig(resources) };
	World world{};
	world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
	ASSERT_TRUE(world.Subsystems().Initialize());

	const EntityHandle actor{ CreateEntityLikeScript(world, "Actor") };
	auto* const meshComponent{ new SkinnedMeshComponent{} };
	world.GetEntity(actor)->AddComponent(meshComponent);
	WorldAnimationAttachment& animation{ *world.Subsystems().Get<WorldAnimationAttachment>() };

	AnimPlayRequest request{};
	request.clip = TResourcePtr<ResAnimClip>{ kClipGuid };
	request.loop = true;
	const AnimPlaybackHandle handle{ animation.Play(actor, request) };
	ASSERT_TRUE(handle.IsValid());
	animation.EvaluatePoses(1.0f / 60.0f); // メッシュが無い間は評価を見送る(落ちない)

	meshComponent->SetMesh(mesh);
	animation.EvaluatePoses(1.0f / 60.0f);
	AnimTransform root{};
	ASSERT_TRUE(animation.TryGetSocketTransform(actor, HashJointPath(u8"root"), root));
	EXPECT_NEAR(root.translation.GetX(), kClipRootX, 1e-4f);

	// メッシュの差し替え(変更 → 結線し直し)でも状態を作り直さず再生を保つ。
	EXPECT_TRUE(animation.IsPlaying(handle));
	world.Subsystems().Deinitialize();
}

TEST(AnimAttachmentBindingTest, EntityWithoutSkinnedMeshIsNotBound)
{
	ResourceManager resources{};
	(void)AddProceduralRig(resources);
	World world{};
	world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
	ASSERT_TRUE(world.Subsystems().Initialize());

	const EntityHandle prop{ CreateEntityLikeScript(world, "Prop") };
	WorldAnimationAttachment& animation{ *world.Subsystems().Get<WorldAnimationAttachment>() };

	AnimPlayRequest request{};
	request.clip = TResourcePtr<ResAnimClip>{ kClipGuid };
	EXPECT_FALSE(animation.Play(prop, request).IsValid()); // スキンメッシュの無い GameObject は対象にしない
	world.Subsystems().Deinitialize();
}
