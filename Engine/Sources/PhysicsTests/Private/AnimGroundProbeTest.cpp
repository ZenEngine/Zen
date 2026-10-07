#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <gtest/gtest.h>

// Foot IK の接地レイの口(Docs/Design/AnimationLayersIk.md §2-9): WorldPhysicsAttachment が WorldAnimationAttachment へ
// PhysicsWorld::CastRay の口を差し込み、実ボディの床・段の上に足が乗ること。
namespace zen
{
	namespace
	{
		EntityHandle SpawnStaticBox(World& world, const Vector3f& center, const Vector3f& halfExtents)
		{
			const EntityHandle id{ world.CreateEntity("Box") };
			Entity* const entity{ world.GetEntity(id) };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(center, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* const collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(halfExtents);
			entity->AddComponent(collider);
			world.NotifyEntityReady(id);
			return id;
		}

		void AddJoint(SkeletonData& skeleton, const char8_t* path, const int32_t parent, const Vector3f& translation)
		{
			SkeletonJointData joint{};
			joint.pathHash = HashJointPath(path);
			joint.parentIndex = parent;
			joint.bindTranslation = translation;
			skeleton.joints.push_back(joint);
		}

		/** 骨盤と 2 本の脚(model の原点 = 足元・足首は地面から 0.1)。 */
		[[nodiscard]] SkeletonData MakeLegs()
		{
			SkeletonData skeleton{};
			AddJoint(skeleton, u8"root", -1, Vector3f{ 0.0f, 0.0f, 0.0f });
			AddJoint(skeleton, u8"root/pelvis", 0, Vector3f{ 0.0f, 1.0f, 0.0f });
			AddJoint(skeleton, u8"root/pelvis/thigh_l", 1, Vector3f{ 0.1f, 0.0f, 0.0f });
			AddJoint(skeleton, u8"root/pelvis/thigh_l/calf_l", 2, Vector3f{ 0.0f, -0.45f, 0.03f });
			AddJoint(skeleton, u8"root/pelvis/thigh_l/calf_l/foot_l", 3, Vector3f{ 0.0f, -0.45f, -0.03f });
			AddJoint(skeleton, u8"root/pelvis/thigh_r", 1, Vector3f{ -0.1f, 0.0f, 0.0f });
			AddJoint(skeleton, u8"root/pelvis/thigh_r/calf_r", 5, Vector3f{ 0.0f, -0.45f, 0.03f });
			AddJoint(skeleton, u8"root/pelvis/thigh_r/calf_r/foot_r", 6, Vector3f{ 0.0f, -0.45f, -0.03f });
			return skeleton;
		}
	}

	TEST(AnimGroundProbeTest, PhysicsPlugsTheGroundProbeIntoAnimation)
	{
		ResourceManager resources{};
		World world{};
		// 登録順は物理が先でも、依存宣言(Optional)でアニメが先に初期化され、口が差し込まれる。
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
		ASSERT_TRUE(world.Subsystems().Initialize());
		const WorldAnimationAttachment& animation{ *world.Subsystems().Get<WorldAnimationAttachment>() };
		ASSERT_NE(animation.GroundProbe(), nullptr);

		SpawnStaticBox(world, Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 5.0f, 0.5f, 5.0f }); // 床(上面 y = 0)
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		physics.Step(1.0f / 60.0f);
		AnimGroundHit hit{};
		ASSERT_TRUE(animation.GroundProbe()->CastGroundRay(Vector3f{ 1.0f, 2.0f, 1.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 5.0f,
			AnimGroundTraceFilter{}, hit));
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 1.0e-3f);
		EXPECT_NEAR(hit.normal.GetY(), 1.0f, 1.0e-3f);
		EXPECT_FALSE(animation.GroundProbe()->CastGroundRay(Vector3f{ 1.0f, 2.0f, 1.0f }, Vector3f{ 0.0f, -1.0f, 0.0f }, 1.0f,
			AnimGroundTraceFilter{}, hit)); // 届かない

		// 物理が先に終了する(アニメは後に終了する)= 口は物理の終了で外れ、アニメに宙ぶらりんの口が残らない。
		physics.Deinitialize();
		EXPECT_EQ(animation.GroundProbe(), nullptr);
		world.Subsystems().Deinitialize(); // 2 回目の Deinitialize は何もしない

		// 物理の無い World には口が無い。
		World bare{};
		bare.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
		ASSERT_TRUE(bare.Subsystems().Initialize());
		EXPECT_EQ(bare.Subsystems().Get<WorldAnimationAttachment>()->GroundProbe(), nullptr);
		bare.Subsystems().Deinitialize();
	}

	TEST(AnimGroundProbeTest, FootIkStandsOnARealStep)
	{
		constexpr Guid kSkeletonGuid{ 0x6A1, 0x3 };
		constexpr Guid kMeshGuid{ 0x6A2, 0x3 };
		ResourceManager resources{};
		{
			ResSkeleton skeleton{ ResSkeleton::FromSkeletonData(MakeLegs()) };
			skeleton.SetSourceGuid(kSkeletonGuid);
			(void)resources.AddProcedural<ResSkeleton>(std::move(skeleton));
		}
		ResSkinnedMesh meshResource{ ResSkinnedMesh::FromSkeletonBinding(kSkeletonGuid) };
		meshResource.SetSourceGuid(kMeshGuid);
		const TResourcePtr<ResSkinnedMesh> mesh{ resources.AddProcedural<ResSkinnedMesh>(std::move(meshResource)) };

		World world{};
		world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
		world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
		ASSERT_TRUE(world.Subsystems().Initialize());
		WorldPhysicsAttachment& physics{ world.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		WorldAnimationAttachment& animation{ world.Subsystems().GetRequired<WorldAnimationAttachment>() };

		SpawnStaticBox(world, Vector3f{ 0.0f, -0.5f, 0.0f }, Vector3f{ 5.0f, 0.5f, 5.0f });  // 床(上面 0)
		SpawnStaticBox(world, Vector3f{ 0.5f, 0.1f, 0.0f }, Vector3f{ 0.45f, 0.1f, 0.5f });  // 左足の下の段(上面 0.2)
		physics.Step(1.0f / 60.0f);

		const EntityHandle player{ world.CreateEntity("Player") };
		{
			Entity* const entity{ world.GetEntity(player) };
			entity->AddComponent(new TransformComponent{});
			auto* const meshComponent{ new SkinnedMeshComponent{} };
			meshComponent->SetMesh(mesh);
			entity->AddComponent(meshComponent);
			world.NotifyEntityReady(player);
		}
		AnimFootIkSettings settings{};
		settings.legs[0].ankleJoint = HashJointPath(u8"root/pelvis/thigh_l/calf_l/foot_l");
		settings.legs[1].ankleJoint = HashJointPath(u8"root/pelvis/thigh_r/calf_r/foot_r");
		settings.legCount = 2;
		settings.pelvisJoint = HashJointPath(u8"root/pelvis");
		animation.SetFootIk(player, settings);
		animation.EvaluatePoses(1.0f / 60.0f);

		AnimTransform footL{};
		AnimTransform footR{};
		ASSERT_TRUE(animation.TryGetSocketTransform(player, HashJointPath(u8"root/pelvis/thigh_l/calf_l/foot_l"), footL));
		ASSERT_TRUE(animation.TryGetSocketTransform(player, HashJointPath(u8"root/pelvis/thigh_r/calf_r/foot_r"), footR));
		EXPECT_NEAR(footL.translation.GetY(), 0.1f + 0.2f, 2.0e-3f); // 段の上 + 足首の高さ
		EXPECT_NEAR(footR.translation.GetY(), 0.1f, 2.0e-3f);
		world.Subsystems().Deinitialize();
	}
}
