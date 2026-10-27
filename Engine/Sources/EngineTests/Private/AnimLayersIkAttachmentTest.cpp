#include <ZnEngine/Animation/AnimGroundProbe.h>
#include <ZnEngine/Animation/AnimIk.h>
#include <ZnEngine/Animation/AnimLayers.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResAnimBlendSpace.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/AnimationComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Math/MathUtility.h>
#include <cmath>
#include <gtest/gtest.h>
#include <memory>
#include <vector>

// WorldAnimationAttachment 経由のレイヤーと IK(Docs/Design/AnimationLayersIk.md): PlayLayer のハンドル規則・slot の遷移の連続性・
// ワールド / joint 空間の目標・Foot IK の接地レイ(テスト用の地面の口)。
using namespace zen;

namespace
{
	struct JointDef final
	{
		const char8_t* path;
		int32_t parent;
		Vector3f translation;
	};

	// AnimIkTest と同じ人型(model の原点 = 足元・足首は地面から 0.1)。
	const JointDef kBody[]{
		{ u8"root", -1, Vector3f{ 0.0f, 0.0f, 0.0f } },
		{ u8"root/pelvis", 0, Vector3f{ 0.0f, 1.0f, 0.0f } },
		{ u8"root/pelvis/thigh_l", 1, Vector3f{ 0.1f, 0.0f, 0.0f } },
		{ u8"root/pelvis/thigh_l/calf_l", 2, Vector3f{ 0.0f, -0.45f, 0.03f } },
		{ u8"root/pelvis/thigh_l/calf_l/foot_l", 3, Vector3f{ 0.0f, -0.45f, -0.03f } },
		{ u8"root/pelvis/thigh_r", 1, Vector3f{ -0.1f, 0.0f, 0.0f } },
		{ u8"root/pelvis/thigh_r/calf_r", 5, Vector3f{ 0.0f, -0.45f, 0.03f } },
		{ u8"root/pelvis/thigh_r/calf_r/foot_r", 6, Vector3f{ 0.0f, -0.45f, -0.03f } },
		{ u8"root/pelvis/spine", 1, Vector3f{ 0.0f, 0.2f, 0.0f } },
		{ u8"root/pelvis/spine/neck", 8, Vector3f{ 0.0f, 0.3f, 0.0f } },
		{ u8"root/pelvis/spine/neck/head", 9, Vector3f{ 0.0f, 0.1f, 0.0f } },
		{ u8"root/pelvis/spine/upperarm_r", 8, Vector3f{ -0.2f, 0.2f, 0.0f } },
		{ u8"root/pelvis/spine/upperarm_r/lowerarm_r", 11, Vector3f{ -0.3f, 0.0f, -0.03f } },
		{ u8"root/pelvis/spine/upperarm_r/lowerarm_r/hand_r", 12, Vector3f{ -0.3f, 0.0f, 0.03f } },
	};
	constexpr const char8_t* kPelvisPath{ u8"root/pelvis" };
	constexpr const char8_t* kSpinePath{ u8"root/pelvis/spine" };
	constexpr const char8_t* kNeckPath{ u8"root/pelvis/spine/neck" };
	constexpr const char8_t* kFootLPath{ u8"root/pelvis/thigh_l/calf_l/foot_l" };
	constexpr const char8_t* kFootRPath{ u8"root/pelvis/thigh_r/calf_r/foot_r" };
	constexpr const char8_t* kHandPath{ u8"root/pelvis/spine/upperarm_r/lowerarm_r/hand_r" };

	[[nodiscard]] SkeletonData MakeBody()
	{
		SkeletonData skeleton{};
		for (const JointDef& def : kBody)
		{
			SkeletonJointData joint{};
			joint.pathHash = HashJointPath(def.path);
			joint.parentIndex = def.parent;
			joint.bindTranslation = def.translation;
			skeleton.joints.push_back(joint);
		}
		return skeleton;
	}

	[[nodiscard]] Vector3f BindTranslation(const char8_t* path)
	{
		for (const JointDef& def : kBody)
		{
			if (std::u8string_view{ def.path } == std::u8string_view{ path })
			{
				return def.translation;
			}
		}
		return Vector3f::Zero;
	}

	/** joint 1 本だけのトラックで、フレーム 0 → 1 の回転(30Hz・2 フレーム)。平行移動は bind のまま。 */
	[[nodiscard]] AnimClipData MakeJointClip(const char8_t* path, const Quaternion& frame0, const Quaternion& frame1,
		std::vector<AnimClipMarker> markers = {})
	{
		AnimClipData clip{};
		clip.frameRate = 30.0f;
		clip.frameCount = 2;
		clip.duration = 1.0f / 30.0f;
		clip.jointPathHashes = { HashJointPath(path) };
		const Vector3f bind{ BindTranslation(path) };
		for (const Quaternion& rotation : { frame0, frame1 })
		{
			clip.rotations.insert(clip.rotations.end(), { rotation.GetX(), rotation.GetY(), rotation.GetZ(), rotation.GetW() });
			clip.translations.insert(clip.translations.end(), { bind.GetX(), bind.GetY(), bind.GetZ() });
			clip.scales.push_back(1.0f);
		}
		clip.markers = std::move(markers);
		return clip;
	}

	constexpr Guid kSkeletonGuid{ 0x1A1, 0x7 };
	constexpr Guid kMeshGuid{ 0x1A2, 0x7 };
	constexpr Guid kNeckClipGuid{ 0x1A3, 0x7 };   // neck を Y 90°
	constexpr Guid kSpineClipGuid{ 0x1A4, 0x7 };  // spine を X 60°
	constexpr Guid kAdditiveClipGuid{ 0x1A5, 0x7 }; // spine: フレーム 0 = Z 0.2 → フレーム 1 = Y 0.4 · Z 0.2
	constexpr Guid kBaseClipGuid{ 0x1A6, 0x7 };   // root を少し回す(ベースの再生)
	constexpr uint64_t kMarker{ 0xA11CE };

	const Quaternion kNeckRotation{ Quaternion::FromRotationY(Math::HalfPi) };
	const Quaternion kSpineRotation{ Quaternion::FromRotationX(Math::DegreesToRadians(60.0f)) };

	[[nodiscard]] float AngleBetween(const Quaternion& a, const Quaternion& b)
	{
		return (a.Conjugated() * b).NormalizedOr(Quaternion::Identity).AngleRadians();
	}

	/** テスト用の地面の口: x > 0 は高さ stepHeight、それ以外は 0 の水平な面。撃たれたレイを記録する。 */
	class StepGround final : public IAnimGroundProbe
	{
	public:
		float stepHeight{ 0.2f };
		mutable std::vector<Vector3f> origins{};
		mutable std::vector<Vector3f> directions{};

		bool CastGroundRay(const Vector3f& origin, const Vector3f& unitDirection, const float maxDistance,
			const AnimGroundTraceFilter& /*filter*/, AnimGroundHit& outHit) const override
		{
			origins.push_back(origin);
			directions.push_back(unitDirection);
			if (unitDirection.GetY() >= 0.0f)
			{
				return false;
			}
			const float height{ origin.GetX() > 0.0f ? stepHeight : 0.0f };
			const float distance{ (origin.GetY() - height) / -unitDirection.GetY() };
			if (distance < 0.0f || distance > maxDistance)
			{
				return false;
			}
			outHit.position = origin + unitDirection * distance;
			outHit.normal = Vector3f{ 0.0f, 1.0f, 0.0f };
			return true;
		}
	};

	/** World + アニメの添付 + 人型 1 体の組み立て。 */
	class Fixture final
	{
	public:
		Fixture()
		{
			{
				ResSkeleton skeleton{ ResSkeleton::FromSkeletonData(MakeBody()) };
				skeleton.SetSourceGuid(kSkeletonGuid);
				(void)resources.AddProcedural<ResSkeleton>(std::move(skeleton));
			}
			AddClip(kNeckClipGuid, MakeJointClip(kNeckPath, kNeckRotation, kNeckRotation,
				{ AnimClipMarker{ .markerHash = kMarker, .time = 0.01f } }));
			AddClip(kSpineClipGuid, MakeJointClip(kSpinePath, kSpineRotation, kSpineRotation));
			AddClip(kAdditiveClipGuid, MakeJointClip(kSpinePath, Quaternion::FromRotationZ(0.2f),
				Quaternion::FromRotationY(0.4f) * Quaternion::FromRotationZ(0.2f)));
			AddClip(kBaseClipGuid, MakeJointClip(u8"root", Quaternion::FromRotationY(0.1f), Quaternion::FromRotationY(0.1f)));
			ResSkinnedMesh meshResource{ ResSkinnedMesh::FromSkeletonBinding(kSkeletonGuid) };
			meshResource.SetSourceGuid(kMeshGuid);
			mesh = resources.AddProcedural<ResSkinnedMesh>(std::move(meshResource));

			world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
			EXPECT_TRUE(world.Subsystems().Initialize());
			player = world.CreateEntity("Player");
			Entity* const entity{ world.GetEntity(player) };
			transform = new TransformComponent{};
			entity->AddComponent(transform);
			auto* const meshComponent{ new SkinnedMeshComponent{} };
			meshComponent->SetMesh(mesh);
			entity->AddComponent(meshComponent);
			world.NotifyEntityReady(player);
			animation = world.Subsystems().Get<WorldAnimationAttachment>();
		}

		~Fixture()
		{
			world.Subsystems().Deinitialize();
		}

		Fixture(const Fixture&) = delete;
		Fixture& operator=(const Fixture&) = delete;

		void AddClip(const Guid& guid, AnimClipData data)
		{
			ResAnimClip clip{ ResAnimClip::FromClipData(std::move(data)) };
			clip.SetSourceGuid(guid);
			(void)resources.AddProcedural<ResAnimClip>(std::move(clip));
		}

		[[nodiscard]] AnimTransform Socket(const char8_t* path) const
		{
			AnimTransform model{};
			EXPECT_TRUE(animation->TryGetSocketTransform(player, HashJointPath(path), model)) << "no pose";
			return model;
		}

		/** model 空間の joint の local 回転(親の model 回転の逆 × 自分の model 回転)。 */
		[[nodiscard]] Quaternion LocalRotation(const char8_t* path, const char8_t* parentPath) const
		{
			return (Socket(parentPath).rotation.Conjugated() * Socket(path).rotation).NormalizedOr(Quaternion::Identity);
		}

		[[nodiscard]] Vector3f ToWorld(const Vector3f& model)
		{
			const WorldTransform w{ ComputeWorldTransform(world, player) };
			return w.translation + w.rotation.RotateVector(Vector3f{ model.GetX() * w.scale.GetX(),
				model.GetY() * w.scale.GetY(), model.GetZ() * w.scale.GetZ() });
		}

		ResourceManager resources{};
		TResourcePtr<ResSkinnedMesh> mesh{ nullptr };
		World world{};
		EntityHandle player{};
		TransformComponent* transform{ nullptr };
		WorldAnimationAttachment* animation{ nullptr };
	};

	[[nodiscard]] AnimLayerRequest LayerRequest(const uint32_t layer, const Guid& clip, const char8_t* maskRoot,
		const float fade = 0.0f, const int32_t priority = 0)
	{
		AnimLayerRequest request{};
		request.layer = layer;
		request.play.clip = TResourcePtr<ResAnimClip>{ clip };
		request.play.loop = true;
		request.play.fade = fade;
		request.play.priority = priority;
		if (maskRoot != nullptr)
		{
			request.mask[0] = AnimBoneMaskEntry{ .jointPathHash = HashJointPath(maskRoot), .weight = 1.0f };
			request.maskCount = 1;
		}
		return request;
	}
}

//--- レイヤー ---

TEST(AnimLayersIkAttachmentTest, LayerHandleControlsStatusEventsAndStopFadesContinuously)
{
	Fixture f{};
	const AnimPlaybackHandle handle{ f.animation->PlayLayer(f.player, LayerRequest(1, kNeckClipGuid, kNeckPath)) };
	ASSERT_TRUE(handle.IsValid());
	f.animation->EvaluatePoses(0.02f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-4f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kSpinePath, kPelvisPath), Quaternion::Identity), 1.0e-5f); // マスク外
	EXPECT_TRUE(f.animation->GetStatus(handle).playing);
	EXPECT_EQ(f.animation->PollEvents(handle).size(), 1u); // レイヤーのマーカーはレイヤーのハンドルで読む

	// ベースの再生を変えてもレイヤーは残る。
	AnimPlayRequest base{};
	base.clip = TResourcePtr<ResAnimClip>{ kBaseClipGuid };
	base.loop = true;
	ASSERT_TRUE(f.animation->Play(f.player, base).IsValid());
	f.animation->EvaluatePoses(0.02f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-4f);

	// Stop(fadeOut): ハンドルは即 stale、出力は直前から連続してフェードアウトする。
	f.animation->Stop(handle, 0.5f);
	EXPECT_FALSE(f.animation->IsPlaying(handle));
	EXPECT_TRUE(f.animation->PollEvents(handle).empty());
	f.animation->EvaluatePoses(1.0e-4f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-2f);
	f.animation->EvaluatePoses(0.25f);
	const float half{ AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), Quaternion::Identity) };
	EXPECT_GT(half, 0.2f);
	EXPECT_LT(half, Math::HalfPi - 0.2f);
	f.animation->EvaluatePoses(0.3f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), Quaternion::Identity), 1.0e-5f);
	f.animation->DumpDebug();
}

TEST(AnimLayersIkAttachmentTest, PriorityIsPerSlotAndIgnoresAFadingOutContribution)
{
	Fixture f{};
	const AnimPlaybackHandle high{ f.animation->PlayLayer(f.player, LayerRequest(1, kNeckClipGuid, kNeckPath, 0.0f, 5)) };
	ASSERT_TRUE(high.IsValid());
	EXPECT_FALSE(f.animation->PlayLayer(f.player, LayerRequest(1, kSpineClipGuid, kSpinePath, 0.0f, 1)).IsValid());
	// 別の slot は比べない。
	EXPECT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(2, kSpineClipGuid, kSpinePath, 0.0f, 1)).IsValid());
	f.animation->EvaluatePoses(0.02f);
	f.animation->Stop(high, 0.5f);
	// Stop 済みのフェードアウト中の寄与は誰のものでもない = 低い priority でも置ける。
	EXPECT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(1, kSpineClipGuid, kSpinePath, 0.0f, 1)).IsValid());

	// 不正な要求は無効ハンドル: slot 範囲外・再生源が無い / 2 つ・ブレンドスペースの Additive。
	EXPECT_FALSE(f.animation->PlayLayer(f.player, LayerRequest(0, kNeckClipGuid, nullptr)).IsValid());
	EXPECT_FALSE(f.animation->PlayLayer(f.player, LayerRequest(kMaxAnimLayers + 1, kNeckClipGuid, nullptr)).IsValid());
	AnimLayerRequest none{ LayerRequest(3, kNeckClipGuid, nullptr) };
	none.play.clip = TResourcePtr<ResAnimClip>{ nullptr };
	EXPECT_FALSE(f.animation->PlayLayer(f.player, none).IsValid());
	AnimLayerRequest additiveBlend{ none };
	additiveBlend.play.blendSpace = TResourcePtr<ResAnimBlendSpace>{ Guid{ 0xB5, 0x1 } };
	additiveBlend.mode = AnimLayerMode::Additive;
	EXPECT_FALSE(f.animation->PlayLayer(f.player, additiveBlend).IsValid());
	additiveBlend.mode = AnimLayerMode::Override;
	EXPECT_TRUE(f.animation->PlayLayer(f.player, additiveBlend).IsValid()); // Override ならブレンドスペースも可
}

TEST(AnimLayersIkAttachmentTest, EmptySlotFadesInFromZero)
{
	Fixture f{};
	ASSERT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(1, kNeckClipGuid, kNeckPath, 0.5f)).IsValid());
	f.animation->EvaluatePoses(0.125f); // 経過 1/4
	const float expected{ Quaternion::Nlerp(Quaternion::Identity, kNeckRotation, 0.25f).AngleRadians() };
	EXPECT_NEAR(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), Quaternion::Identity), expected, 1.0e-3f);
	f.animation->EvaluatePoses(0.5f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-4f);
}

TEST(AnimLayersIkAttachmentTest, ReplacingWithADifferentMaskIsContinuous)
{
	Fixture f{};
	ASSERT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(1, kNeckClipGuid, kNeckPath)).IsValid());
	f.animation->EvaluatePoses(0.02f);
	ASSERT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-4f);

	// 置き換え: 前は neck だけ、次は spine だけ。どちらの joint も遷移の始まりで跳ばない。
	ASSERT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(1, kSpineClipGuid, kSpinePath, 0.5f)).IsValid());
	f.animation->EvaluatePoses(1.0e-4f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-2f);          // snapshot から
	EXPECT_LT(AngleBetween(f.LocalRotation(kSpinePath, kPelvisPath), Quaternion::Identity), 1.0e-2f); // 0 から立ち上がる

	// フェード中に Stop → 残っている寄与(neck の snapshot と spine の立ち上がり)を落とさず連続。
	f.animation->EvaluatePoses(0.2f);
	const Quaternion neckMid{ f.LocalRotation(kNeckPath, kSpinePath) };
	const Quaternion spineMid{ f.LocalRotation(kSpinePath, kPelvisPath) };
	EXPECT_GT(AngleBetween(spineMid, Quaternion::Identity), 0.1f);
	ASSERT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(1, kNeckClipGuid, kNeckPath, 0.5f)).IsValid());
	f.animation->EvaluatePoses(1.0e-4f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), neckMid), 1.0e-2f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kSpinePath, kPelvisPath), spineMid), 1.0e-2f);

	f.animation->EvaluatePoses(0.6f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-4f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kSpinePath, kPelvisPath), Quaternion::Identity), 1.0e-4f);
}

TEST(AnimLayersIkAttachmentTest, StopIsNotCancelledByAPlayWaitingForItsClip)
{
	// Stop の直後に、まだ解決できないクリップを同じ slot へ Play しても、Stop した再生は止まる。
	Fixture f{};
	const AnimPlaybackHandle playing{ f.animation->PlayLayer(f.player, LayerRequest(1, kNeckClipGuid, kNeckPath)) };
	f.animation->EvaluatePoses(0.02f);
	ASSERT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), kNeckRotation), 1.0e-4f);
	f.animation->Stop(playing, 0.0f);
	const AnimPlaybackHandle waiting{ f.animation->PlayLayer(f.player, LayerRequest(1, Guid{ 0xDEAD, 0x1 }, kNeckPath)) };
	ASSERT_TRUE(waiting.IsValid());
	f.animation->EvaluatePoses(0.02f);
	EXPECT_LT(AngleBetween(f.LocalRotation(kNeckPath, kSpinePath), Quaternion::Identity), 1.0e-5f);
	EXPECT_TRUE(f.animation->GetStatus(waiting).playing); // 新しい再生は解決待ちのまま生きている
}

TEST(AnimLayersIkAttachmentTest, AdditiveLayerAddsTheDifferenceFromFrameZero)
{
	Fixture f{};
	AnimLayerRequest request{ LayerRequest(1, kAdditiveClipGuid, kSpinePath) };
	request.mode = AnimLayerMode::Additive;
	request.play.loop = false;
	request.play.startTime = 1.0f; // 末端(フレーム 1)で止める
	ASSERT_TRUE(f.animation->PlayLayer(f.player, request).IsValid());
	f.animation->EvaluatePoses(0.02f);
	// 差分 = フレーム 1 · フレーム 0⁻¹ = Y 0.4。ベースの spine(bind = 単位)に左から掛かる。
	EXPECT_LT(AngleBetween(f.LocalRotation(kSpinePath, kPelvisPath), Quaternion::FromRotationY(0.4f)), 1.0e-4f);
}

//--- IK ---

TEST(AnimLayersIkAttachmentTest, WorldSpaceHandIkFollowsTheEntityTransform)
{
	Fixture f{};
	f.transform->SetLocalTransform(Vector3f{ 5.0f, 0.0f, 3.0f }, Quaternion::FromRotationY(Math::HalfPi),
		Vector3f{ 2.0f, 2.0f, 2.0f });
	f.animation->EvaluatePoses(0.0f);
	const Vector3f shoulderWorld{ f.ToWorld(f.Socket(u8"root/pelvis/spine/upperarm_r").translation) };
	const Vector3f target{ shoulderWorld + Vector3f{ 0.3f, -0.5f, 0.4f } };

	AnimTwoBoneIkRequest ik{};
	ik.endJoint = HashJointPath(kHandPath);
	ik.target = AnimIkTarget{ .space = AnimIkSpace::World, .position = target };
	f.animation->SetTwoBoneIk(f.player, ik);
	f.animation->EvaluatePoses(1.0f / 60.0f);
	const Vector3f hand{ f.ToWorld(f.Socket(kHandPath).translation) };
	EXPECT_NEAR((hand - target).Length(), 0.0f, 1.0e-3f);
}

TEST(AnimLayersIkAttachmentTest, JointSpaceTargetFollowsTheLayeredPose)
{
	// 手の目標を「spine の空間」で置く: レイヤーで spine が回っても、回った spine から見た位置に手が付く。
	Fixture f{};
	ASSERT_TRUE(f.animation->PlayLayer(f.player, LayerRequest(1, kSpineClipGuid, kSpinePath)).IsValid());
	AnimTwoBoneIkRequest ik{};
	ik.endJoint = HashJointPath(kHandPath);
	const Vector3f offset{ -0.4f, 0.0f, 0.3f };
	ik.target = AnimIkTarget{ .space = AnimIkSpace::Joint, .jointPathHash = HashJointPath(kSpinePath), .position = offset };
	f.animation->SetTwoBoneIk(f.player, ik);
	f.animation->EvaluatePoses(1.0f / 60.0f);
	const AnimTransform spine{ f.Socket(kSpinePath) };
	EXPECT_GT(AngleBetween(spine.rotation, Quaternion::Identity), 0.5f); // レイヤーが効いている
	const Vector3f expected{ spine.translation + spine.rotation.RotateVector(offset) };
	EXPECT_NEAR((f.Socket(kHandPath).translation - expected).Length(), 0.0f, 1.0e-3f);
}

TEST(AnimLayersIkAttachmentTest, IkWeightBlendsInAndClearBlendsOut)
{
	Fixture f{};
	f.animation->EvaluatePoses(0.0f);
	const Vector3f original{ f.Socket(kHandPath).translation };
	const Vector3f target{ original + Vector3f{ 0.2f, -0.3f, 0.2f } };
	AnimTwoBoneIkRequest ik{};
	ik.endJoint = HashJointPath(kHandPath);
	ik.target = AnimIkTarget{ .position = target };
	ik.blendTime = 0.5f;
	f.animation->SetTwoBoneIk(f.player, ik);
	f.animation->EvaluatePoses(0.25f);
	EXPECT_GT((f.Socket(kHandPath).translation - target).Length(), 1.0e-2f); // 途中
	f.animation->EvaluatePoses(0.3f);
	EXPECT_LT((f.Socket(kHandPath).translation - target).Length(), 1.0e-3f);

	f.animation->ClearTwoBoneIk(f.player, 0, 0.5f);
	f.animation->EvaluatePoses(0.25f);
	EXPECT_GT((f.Socket(kHandPath).translation - original).Length(), 1.0e-2f);
	f.animation->EvaluatePoses(0.3f);
	EXPECT_LT((f.Socket(kHandPath).translation - original).Length(), 1.0e-5f);

	// 毎フレーム同じ要求を Set しても(目標位置だけ更新する普通の使い方)、フェードは blendTime で終わる。
	f.animation->EvaluatePoses(0.0f);
	ASSERT_LT((f.Socket(kHandPath).translation - original).Length(), 1.0e-5f);
	for (int32_t frame = 0; frame < 31; ++frame) // 31 × 1/60 > 0.5 秒
	{
		f.animation->SetTwoBoneIk(f.player, ik);
		f.animation->EvaluatePoses(1.0f / 60.0f);
	}
	EXPECT_LT((f.Socket(kHandPath).translation - target).Length(), 1.0e-3f);
	f.animation->ClearTwoBoneIk(f.player, 0, 0.0f);
	f.animation->EvaluatePoses(0.0f);

	// スケルトンに無い joint の要求は掛けない(warning を出して元のまま)。
	AnimTwoBoneIkRequest missing{};
	missing.endJoint = HashJointPath(u8"no/such/hand");
	missing.target = AnimIkTarget{ .position = target };
	f.animation->SetTwoBoneIk(f.player, missing);
	f.animation->EvaluatePoses(0.02f);
	EXPECT_LT((f.Socket(kHandPath).translation - original).Length(), 1.0e-5f);
}

namespace
{
	[[nodiscard]] AnimFootIkSettings FootSettings()
	{
		AnimFootIkSettings settings{};
		settings.legs[0].ankleJoint = HashJointPath(kFootLPath);
		settings.legs[1].ankleJoint = HashJointPath(kFootRPath);
		settings.legCount = 2;
		settings.pelvisJoint = HashJointPath(kPelvisPath);
		return settings;
	}
}

TEST(AnimLayersIkAttachmentTest, FootIkRaisesTheFootOnAStepWithWorldVerticalRays)
{
	Fixture f{};
	StepGround ground{};
	f.animation->SetGroundProbe(&ground);
	f.animation->EvaluatePoses(0.0f);
	const Vector3f footLBefore{ f.Socket(kFootLPath).translation };
	const Vector3f footRBefore{ f.Socket(kFootRPath).translation };

	f.animation->SetFootIk(f.player, FootSettings());
	f.animation->EvaluatePoses(1.0f / 60.0f);
	// 左足(x = 0.1 > 0)は 0.2 の段の上、右足は 0。いちばん低い足が 0 なので骨盤は下がらない。
	EXPECT_NEAR(f.Socket(kFootLPath).translation.GetY(), footLBefore.GetY() + 0.2f, 1.0e-4f);
	EXPECT_NEAR(f.Socket(kFootRPath).translation.GetY(), footRBefore.GetY(), 1.0e-4f);
	AnimFootIkDebug debug{};
	ASSERT_TRUE(f.animation->TryGetFootIkDebug(f.player, debug));
	EXPECT_NEAR(debug.height[0], 0.2f, 1.0e-4f);
	EXPECT_NEAR(debug.pelvisOffset, 0.0f, 1.0e-6f);
	ASSERT_EQ(ground.directions.size(), 2u);

	// entity を傾けてもレイはワールドの鉛直(足首の真上から真下)。
	ground.origins.clear();
	ground.directions.clear();
	f.transform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::FromRotationZ(Math::DegreesToRadians(20.0f)),
		Vector3f{ 1.0f, 1.0f, 1.0f });
	f.animation->EvaluatePoses(1.0f / 60.0f);
	ASSERT_EQ(ground.directions.size(), 2u);
	for (const Vector3f& direction : ground.directions)
	{
		EXPECT_NEAR(direction.GetX(), 0.0f, 1.0e-6f);
		EXPECT_NEAR(direction.GetY(), -1.0f, 1.0e-6f);
		EXPECT_NEAR(direction.GetZ(), 0.0f, 1.0e-6f);
	}
	f.animation->DumpDebug();
	f.animation->SetGroundProbe(nullptr);
}

TEST(AnimLayersIkAttachmentTest, FootIkNeedsAGroundProbe)
{
	Fixture f{};
	f.animation->EvaluatePoses(0.0f);
	const Vector3f footBefore{ f.Socket(kFootLPath).translation };
	f.animation->SetFootIk(f.player, FootSettings());
	f.animation->EvaluatePoses(1.0f / 60.0f);
	AnimFootIkDebug debug{};
	EXPECT_FALSE(f.animation->TryGetFootIkDebug(f.player, debug)); // 口が無い = 掛けない(warning)
	EXPECT_LT((f.Socket(kFootLPath).translation - footBefore).Length(), 1.0e-6f);
}

TEST(AnimLayersIkAttachmentTest, FootIkOnFlatGroundUnderNonUniformScaleIsNoop)
{
	Fixture f{};
	StepGround flat{};
	flat.stepHeight = 0.0f;
	f.animation->SetGroundProbe(&flat);
	f.transform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::FromRotationZ(Math::DegreesToRadians(45.0f)),
		Vector3f{ 2.0f, 1.0f, 1.0f });
	f.animation->EvaluatePoses(0.0f);
	const Vector3f footL{ f.Socket(kFootLPath).translation };
	const Vector3f footR{ f.Socket(kFootRPath).translation };
	const Vector3f pelvis{ f.Socket(kPelvisPath).translation };
	f.animation->SetFootIk(f.player, FootSettings());
	f.animation->EvaluatePoses(1.0f / 60.0f);
	AnimFootIkDebug debug{};
	ASSERT_TRUE(f.animation->TryGetFootIkDebug(f.player, debug));
	EXPECT_NEAR(debug.height[0], 0.0f, 1.0e-4f);
	EXPECT_NEAR(debug.height[1], 0.0f, 1.0e-4f);
	EXPECT_LT((f.Socket(kFootLPath).translation - footL).Length(), 1.0e-4f);
	EXPECT_LT((f.Socket(kFootRPath).translation - footR).Length(), 1.0e-4f);
	EXPECT_LT((f.Socket(kPelvisPath).translation - pelvis).Length(), 1.0e-4f);
	f.animation->SetGroundProbe(nullptr);
}

//--- 結線層の契約(Docs/Design/ComponentBinding.md §4.5。WorldBindingSubsystem に載せ替えた後の振る舞い)---

namespace
{
	/** Transform + SkinnedMesh の Entity を作って完成通知する(結線は同期点 = EvaluatePoses かコマンド)。 */
	[[nodiscard]] EntityHandle SpawnSkinned(Fixture& f, const char* name)
	{
		const EntityHandle id{ f.world.CreateEntity(name) };
		Entity* const entity{ f.world.GetEntity(id) };
		entity->AddComponent(new TransformComponent{});
		auto* const meshComponent{ new SkinnedMeshComponent{} };
		meshComponent->SetMesh(f.mesh);
		entity->AddComponent(meshComponent);
		f.world.NotifyEntityReady(id);
		return id;
	}

	[[nodiscard]] AnimPlayRequest BaseRequest()
	{
		AnimPlayRequest request{};
		request.clip = TResourcePtr<ResAnimClip>{ kBaseClipGuid };
		request.loop = true;
		return request;
	}
}

/** Ready は同期点(EvaluatePoses の先頭)で結線される。同じフレームの spawn → Play はコマンドがその場で同期点を通すので通る。 */
TEST(AnimLayersIkAttachmentTest, ReadyBindsAtSyncPointAndCommandsBindOnDemand)
{
	Fixture f{};
	f.animation->EvaluatePoses(0.0f); // fixture の player を結線
	EXPECT_TRUE(f.animation->IsBound(f.player));
	const uint64_t binds0{ f.animation->BindCallCount() };

	const EntityHandle late{ SpawnSkinned(f, "Late") };
	EXPECT_FALSE(f.animation->IsBound(late)) << "Ready の時点では結線しない(同期点まで)";
	f.animation->EvaluatePoses(1.0f / 60.0f);
	EXPECT_TRUE(f.animation->IsBound(late)) << "同期点で結線";
	EXPECT_EQ(f.animation->BindCallCount(), binds0 + 1u);
	AnimTransform model{};
	EXPECT_TRUE(f.animation->TryGetSocketTransform(late, HashJointPath(kNeckPath), model)) << "結線したフレームから評価される";

	const EntityHandle spawned{ SpawnSkinned(f, "SpawnAndPlay") };
	const AnimPlaybackHandle handle{ f.animation->Play(spawned, BaseRequest()) };
	EXPECT_TRUE(handle.IsValid()) << "同じフレームの spawn → Play(コマンドが同期点を通す)";
	EXPECT_TRUE(f.animation->IsBound(spawned));
	f.animation->EvaluatePoses(0.1f);
	EXPECT_TRUE(f.animation->IsPlaying(handle));
	EXPECT_GT(f.animation->GetStatus(handle).time, 0.05f);

	// Ready 前の Play は通らない(Ready で丸ごと結線する契約。結線を取り逃した Entity も同じ)。
	const EntityHandle notReady{ f.world.CreateEntity("NotReady") };
	f.world.GetEntity(notReady)->AddComponent(new TransformComponent{});
	auto* const meshComponent{ new SkinnedMeshComponent{} };
	meshComponent->SetMesh(f.mesh);
	f.world.GetEntity(notReady)->AddComponent(meshComponent);
	EXPECT_FALSE(f.animation->Play(notReady, BaseRequest()).IsValid());
	EXPECT_FALSE(f.animation->IsBound(notReady));
}

/**
* 結線後の変更は再生を壊さない: 部品の追加(AnimationComponent)・値の変更(メッシュの再設定)・AnimationComponent の除去は
* 器を保つ(ハンドル・時刻が続く)。SkinnedMesh の除去だけが結線を外す(ハンドルは stale)。
*/
TEST(AnimLayersIkAttachmentTest, ChangesKeepPlaybackAndOnlySkinnedMeshRemovalUnbinds)
{
	Fixture f{};
	const AnimPlaybackHandle handle{ f.animation->Play(f.player, BaseRequest()) };
	ASSERT_TRUE(handle.IsValid());
	f.animation->EvaluatePoses(0.1f);
	ASSERT_TRUE(f.animation->IsPlaying(handle));
	const float time0{ f.animation->GetStatus(handle).time };
	const uint64_t binds0{ f.animation->BindCallCount() };
	Entity* const entity{ f.world.GetEntity(f.player) };

	// (1) 結線済み Entity への Added(AnimationComponent)= Bind 要求だが器は保たれる。
	auto* const animationComponent{ new AnimationComponent{} };
	entity->AddComponent(animationComponent);
	f.animation->EvaluatePoses(0.1f);
	EXPECT_EQ(f.animation->BindCallCount(), binds0 + 1u) << "Added は同期点で Bind(冪等)";
	EXPECT_TRUE(f.animation->IsPlaying(handle)) << "Bind の冪等性: 再生中のハンドルを失わない";
	EXPECT_GT(f.animation->GetStatus(handle).time, time0);

	// (2) 値の変更(SkinnedMesh の再設定 = Fields)= None(Gather が毎回読む)。Bind は走らない。
	SkinnedMeshComponent* const meshComponent{ entity->FindComponentByType<SkinnedMeshComponent>() };
	ASSERT_NE(meshComponent, nullptr);
	meshComponent->SetMesh(f.mesh);
	f.animation->EvaluatePoses(0.1f);
	EXPECT_EQ(f.animation->BindCallCount(), binds0 + 1u) << "変更で作り直さない";
	EXPECT_TRUE(f.animation->IsPlaying(handle));

	// (3) AnimationComponent の除去 = 部分解除(器は保つ)。残った部品で同期点に Bind し直す(冪等)。
	entity->DestroyComponent(animationComponent->GetComponentHandle());
	f.world.FlushPendingDestroys();
	EXPECT_TRUE(f.animation->IsBound(f.player)) << "SkinnedMesh が残るので結線は残る";
	f.animation->EvaluatePoses(0.1f);
	EXPECT_TRUE(f.animation->IsPlaying(handle)) << "既定クリップの部品が消えてもアクションは続く";

	// (4) SkinnedMesh の除去 = 即解除(ハンドルは stale)。残りは Transform だけなので同期点で NotNeeded。
	entity->DestroyComponent(meshComponent->GetComponentHandle());
	f.world.FlushPendingDestroys();
	EXPECT_FALSE(f.animation->IsBound(f.player));
	EXPECT_FALSE(f.animation->IsPlaying(handle));
	f.animation->EvaluatePoses(0.1f);
	EXPECT_FALSE(f.animation->IsBound(f.player));
	EXPECT_FALSE(f.animation->Play(f.player, BaseRequest()).IsValid()) << "器が無い Entity への Play は無効";
}
