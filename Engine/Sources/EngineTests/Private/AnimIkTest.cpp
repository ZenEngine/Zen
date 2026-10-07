#include <ZnEngine/Animation/AnimIk.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnCore/Math/MathUtility.h>
#include <cmath>
#include <gtest/gtest.h>

// IK の純関数(Docs/Design/AnimationLayersIk.md §2-6〜2-8): 2 ボーン IK・Look-at・Foot IK。
// World / ResourceManager を使わず、手で組んだスケルトンとポーズだけで数値を確かめる。
using namespace zen;

namespace
{
	// joint 番号(MakeBody の並び)。
	constexpr int32_t kRoot{ 0 };
	constexpr int32_t kPelvis{ 1 };
	constexpr int32_t kThighL{ 2 };
	constexpr int32_t kCalfL{ 3 };
	constexpr int32_t kFootL{ 4 };
	constexpr int32_t kThighR{ 5 };
	constexpr int32_t kCalfR{ 6 };
	constexpr int32_t kFootR{ 7 };
	constexpr int32_t kSpine{ 8 };
	constexpr int32_t kNeck{ 9 };
	constexpr int32_t kHead{ 10 };
	constexpr int32_t kUpperArm{ 11 };
	constexpr int32_t kLowerArm{ 12 };
	constexpr int32_t kHand{ 13 };

	void AddJoint(SkeletonData& skeleton, const char8_t* path, const int32_t parent, const Vector3f& translation)
	{
		SkeletonJointData joint{};
		joint.pathHash = HashJointPath(path);
		joint.parentIndex = parent;
		joint.bindTranslation = translation;
		skeleton.joints.push_back(joint);
	}

	/**
	* 人型の簡単な骨格(model の原点 = 足元・Y 上・足首は地面から 0.1)。膝と肘は少し曲げてある(蝶番の面が定まる)。
	*/
	[[nodiscard]] SkeletonData MakeBody()
	{
		SkeletonData skeleton{};
		AddJoint(skeleton, u8"root", -1, Vector3f{ 0.0f, 0.0f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis", kRoot, Vector3f{ 0.0f, 1.0f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/thigh_l", kPelvis, Vector3f{ 0.1f, 0.0f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/thigh_l/calf_l", kThighL, Vector3f{ 0.0f, -0.45f, 0.03f });
		AddJoint(skeleton, u8"root/pelvis/thigh_l/calf_l/foot_l", kCalfL, Vector3f{ 0.0f, -0.45f, -0.03f });
		AddJoint(skeleton, u8"root/pelvis/thigh_r", kPelvis, Vector3f{ -0.1f, 0.0f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/thigh_r/calf_r", kThighR, Vector3f{ 0.0f, -0.45f, 0.03f });
		AddJoint(skeleton, u8"root/pelvis/thigh_r/calf_r/foot_r", kCalfR, Vector3f{ 0.0f, -0.45f, -0.03f });
		AddJoint(skeleton, u8"root/pelvis/spine", kPelvis, Vector3f{ 0.0f, 0.2f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/spine/neck", kSpine, Vector3f{ 0.0f, 0.3f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/spine/neck/head", kNeck, Vector3f{ 0.0f, 0.1f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/spine/upperarm_r", kSpine, Vector3f{ -0.2f, 0.2f, 0.0f });
		AddJoint(skeleton, u8"root/pelvis/spine/upperarm_r/lowerarm_r", kUpperArm, Vector3f{ -0.3f, 0.0f, -0.03f });
		AddJoint(skeleton, u8"root/pelvis/spine/upperarm_r/lowerarm_r/hand_r", kLowerArm, Vector3f{ -0.3f, 0.0f, 0.03f });
		return skeleton;
	}

	[[nodiscard]] AnimPose BindPose(const SkeletonData& skeleton)
	{
		AnimPose pose{};
		SampleBindPose(skeleton, pose);
		ComposeModelPose(skeleton, pose);
		return pose;
	}

	[[nodiscard]] Vector3f ModelPosition(const AnimPose& pose, const int32_t joint)
	{
		return pose.model[static_cast<size_t>(joint)].translation;
	}

	[[nodiscard]] float RotationAngleBetween(const Quaternion& a, const Quaternion& b)
	{
		return (a.Conjugated() * b).NormalizedOr(Quaternion::Identity).AngleRadians();
	}

	void ExpectNear(const Vector3f& actual, const Vector3f& expected, const float tolerance)
	{
		EXPECT_NEAR(actual.GetX(), expected.GetX(), tolerance);
		EXPECT_NEAR(actual.GetY(), expected.GetY(), tolerance);
		EXPECT_NEAR(actual.GetZ(), expected.GetZ(), tolerance);
	}

	/** local と model の両方が一致するか(ポーズ不変の確認)。 */
	void ExpectSamePose(const AnimPose& actual, const AnimPose& expected, const float tolerance)
	{
		ASSERT_EQ(actual.model.size(), expected.model.size());
		for (size_t j = 0; j < actual.model.size(); ++j)
		{
			ExpectNear(actual.model[j].translation, expected.model[j].translation, tolerance);
			EXPECT_LE(RotationAngleBetween(actual.model[j].rotation, expected.model[j].rotation), tolerance) << "joint " << j;
		}
	}

	constexpr AnimTwoBoneIkChain kArm{ .root = kUpperArm, .mid = kLowerArm, .end = kHand };
	constexpr AnimTwoBoneIkChain kLegL{ .root = kThighL, .mid = kCalfL, .end = kFootL };
	constexpr AnimTwoBoneIkChain kLegR{ .root = kThighR, .mid = kCalfR, .end = kFootR };
}

//--- 2 ボーン IK ---

TEST(AnimIkTest, TwoBoneReachesTargetKeepsBoneLengthsAndEndRotation)
{
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	// 端の model 回転を IK 前と違う値にしておく(保たれるかを見る)。
	RotateJointInModel(skeleton, pose, kHand, Quaternion::FromRotationZ(0.4f));
	const Quaternion handBefore{ pose.model[kHand].rotation };
	const float upper{ (ModelPosition(pose, kLowerArm) - ModelPosition(pose, kUpperArm)).Length() };
	const float lower{ (ModelPosition(pose, kHand) - ModelPosition(pose, kLowerArm)).Length() };

	const Vector3f target{ -0.45f, 1.05f, 0.25f };
	ASSERT_TRUE(SolveTwoBoneIk(skeleton, pose, kArm, AnimTwoBoneIkGoal{ .position = target }));

	ExpectNear(ModelPosition(pose, kHand), target, 1.0e-4f);
	EXPECT_NEAR((ModelPosition(pose, kLowerArm) - ModelPosition(pose, kUpperArm)).Length(), upper, 1.0e-5f);
	EXPECT_NEAR((ModelPosition(pose, kHand) - ModelPosition(pose, kLowerArm)).Length(), lower, 1.0e-5f);
	EXPECT_LT(RotationAngleBetween(pose.model[kHand].rotation, handBefore), 1.0e-4f); // 手首は前腕と一緒に回らない
	ExpectNear(ModelPosition(pose, kUpperArm), Vector3f{ -0.2f, 1.4f, 0.0f }, 1.0e-6f); // 根は動かない
}

TEST(AnimIkTest, TwoBoneTargetRotationAndUnreachableTarget)
{
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	const Vector3f shoulder{ ModelPosition(pose, kUpperArm) };
	const float reach{ (ModelPosition(pose, kLowerArm) - shoulder).Length()
		+ (ModelPosition(pose, kHand) - ModelPosition(pose, kLowerArm)).Length() };

	// 届かない目標: 伸び切る手前で、目標の向きに止まる。目標回転には一致する。
	const Vector3f far{ -3.0f, 2.0f, 1.0f };
	const Quaternion grip{ Quaternion::FromRotationX(0.7f) * Quaternion::FromRotationY(-0.3f) };
	ASSERT_TRUE(SolveTwoBoneIk(skeleton, pose, kArm,
		AnimTwoBoneIkGoal{ .position = far, .useRotation = true, .rotation = grip }));
	const Vector3f reached{ ModelPosition(pose, kHand) - shoulder };
	EXPECT_NEAR(reached.Length(), reach * (1.0f - 1.0e-4f), 1.0e-4f);
	EXPECT_LT(Vector3f::AngleBetween(reached, far - shoulder), 1.0e-3f);
	EXPECT_LT(RotationAngleBetween(pose.model[kHand].rotation, grip), 1.0e-4f);
}

TEST(AnimIkTest, TwoBonePoleDecidesTheElbowSide)
{
	const SkeletonData skeleton{ MakeBody() };
	const Vector3f target{ -0.55f, 1.1f, 0.0f };
	const Vector3f shoulder{ -0.2f, 1.4f, 0.0f };
	const Vector3f axis{ (target - shoulder).NormalizedUnsafe() };
	for (const float side : { 1.0f, -1.0f })
	{
		AnimPose pose{ BindPose(skeleton) };
		const Vector3f pole{ -0.4f, 1.3f, 1.0f * side };
		ASSERT_TRUE(SolveTwoBoneIk(skeleton, pose, kArm,
			AnimTwoBoneIkGoal{ .position = target, .usePole = true, .polePosition = pole }));
		ExpectNear(ModelPosition(pose, kHand), target, 1.0e-4f);
		// 肘(中関節)の、根 → 目標の軸に垂直な成分が pole 側を向く(真っすぐ向く = 内積 ≈ 長さの積)。
		const Vector3f elbow{ ModelPosition(pose, kLowerArm) - shoulder };
		const Vector3f elbowOff{ elbow - axis * Vector3f::Dot(elbow, axis) };
		const Vector3f poleOff{ (pole - shoulder) - axis * Vector3f::Dot(pole - shoulder, axis) };
		EXPECT_LT(Vector3f::AngleBetween(elbowOff, poleOff), 1.0e-3f) << "side " << side;
	}
}

TEST(AnimIkTest, TwoBonePartialWeightKeepsEndModelRotationAndZeroWeightIsNoop)
{
	const SkeletonData skeleton{ MakeBody() };
	const Vector3f target{ -0.45f, 1.05f, 0.25f };

	AnimPose zero{ BindPose(skeleton) };
	const AnimPose before{ zero };
	ASSERT_TRUE(SolveTwoBoneIk(skeleton, zero, kArm, AnimTwoBoneIkGoal{ .position = target, .weight = 0.0f }));
	ExpectSamePose(zero, before, 1.0e-6f);

	AnimPose half{ BindPose(skeleton) };
	RotateJointInModel(skeleton, half, kHand, Quaternion::FromRotationY(0.5f));
	const Quaternion handBefore{ half.model[kHand].rotation };
	const Vector3f handPositionBefore{ ModelPosition(half, kHand) };
	ASSERT_TRUE(SolveTwoBoneIk(skeleton, half, kArm, AnimTwoBoneIkGoal{ .position = target, .weight = 0.5f }));
	// 根と中の local を補間しても、端の model 回転は保たれる(local を個別に補間すると崩れる)。
	EXPECT_LT(RotationAngleBetween(half.model[kHand].rotation, handBefore), 1.0e-4f);
	// 端は IK 前と目標の間のどこか(どちらにも一致しない)。
	EXPECT_GT((ModelPosition(half, kHand) - target).Length(), 1.0e-2f);
	EXPECT_GT((ModelPosition(half, kHand) - handPositionBefore).Length(), 1.0e-2f);

	// 中間の重みで目標回転を指定すれば、端の model 回転は IK 前と目標の nlerp。
	AnimPose rotated{ BindPose(skeleton) };
	const Quaternion grip{ Quaternion::FromRotationX(0.8f) };
	ASSERT_TRUE(SolveTwoBoneIk(skeleton, rotated, kArm,
		AnimTwoBoneIkGoal{ .position = target, .useRotation = true, .rotation = grip, .weight = 0.5f }));
	EXPECT_LT(RotationAngleBetween(rotated.model[kHand].rotation, Quaternion::Nlerp(Quaternion::Identity, grip, 0.5f)), 1.0e-4f);
}

TEST(AnimIkTest, TwoBoneStraightChainBendsTowardTheHint)
{
	// まっすぐな鎖(蝶番の面が定まらない)を縮める: bendHint の側へ中関節が出る。
	SkeletonData skeleton{};
	AddJoint(skeleton, u8"a", -1, Vector3f{ 0.0f, 2.0f, 0.0f });
	AddJoint(skeleton, u8"a/b", 0, Vector3f{ 0.0f, -1.0f, 0.0f });
	AddJoint(skeleton, u8"a/b/c", 1, Vector3f{ 0.0f, -1.0f, 0.0f });
	for (const float side : { 1.0f, -1.0f })
	{
		AnimPose pose{ BindPose(skeleton) };
		const Vector3f target{ 0.0f, 0.5f, 0.0f };
		ASSERT_TRUE(SolveTwoBoneIk(skeleton, pose, AnimTwoBoneIkChain{ .root = 0, .mid = 1, .end = 2 },
			AnimTwoBoneIkGoal{ .position = target, .bendHint = Vector3f{ 0.0f, 0.0f, side } }));
		ExpectNear(ModelPosition(pose, 2), target, 1.0e-4f);
		EXPECT_GT(ModelPosition(pose, 1).GetZ() * side, 0.5f) << "side " << side;
	}

	// 畳み切った鎖(端が根に重なる)でも、届く目標なら開いて届く(pole・hint 無し)。
	SkeletonData folded{};
	AddJoint(folded, u8"a", -1, Vector3f{ 0.0f, 0.0f, 0.0f });
	AddJoint(folded, u8"a/b", 0, Vector3f{ 0.0f, 0.0f, 1.0f });
	AddJoint(folded, u8"a/b/c", 1, Vector3f{ 0.0f, 0.0f, -1.0f });
	AnimPose foldedPose{ BindPose(folded) };
	ASSERT_TRUE(SolveTwoBoneIk(folded, foldedPose, AnimTwoBoneIkChain{ .root = 0, .mid = 1, .end = 2 },
		AnimTwoBoneIkGoal{ .position = Vector3f{ 1.0f, 0.0f, 0.0f } }));
	ExpectNear(ModelPosition(foldedPose, 2), Vector3f{ 1.0f, 0.0f, 0.0f }, 1.0e-4f);

	// 伸び切った鎖で目標 = 今の端なら、伸び切りの上限で曲げない(ポーズ不変)。
	AnimPose straight{ BindPose(skeleton) };
	const AnimPose before{ straight };
	ASSERT_TRUE(SolveTwoBoneIk(skeleton, straight, AnimTwoBoneIkChain{ .root = 0, .mid = 1, .end = 2 },
		AnimTwoBoneIkGoal{ .position = ModelPosition(before, 2) }));
	ExpectSamePose(straight, before, 1.0e-5f);
}

TEST(AnimIkTest, TwoBoneRejectsDegenerateChainsWithoutTouchingThePose)
{
	const SkeletonData body{ MakeBody() };
	AnimPose pose{ BindPose(body) };
	const AnimPose before{ pose };
	// 番号は昇順でも別の枝(脚の根 → 脚の中 → 腕の手)= 祖先関係が無い。
	EXPECT_FALSE(SolveTwoBoneIk(body, pose, AnimTwoBoneIkChain{ .root = kThighL, .mid = kCalfL, .end = kHand },
		AnimTwoBoneIkGoal{ .position = Vector3f{ 0.0f, 0.0f, 0.0f } }));
	EXPECT_FALSE(SolveTwoBoneIk(body, pose, AnimTwoBoneIkChain{ .root = kHand, .mid = kLowerArm, .end = kUpperArm },
		AnimTwoBoneIkGoal{}));
	EXPECT_FALSE(SolveTwoBoneIk(body, pose, AnimTwoBoneIkChain{ .root = -1, .mid = kLowerArm, .end = kHand },
		AnimTwoBoneIkGoal{}));
	ExpectSamePose(pose, before, 0.0f);

	// 長さ 0 の骨。
	SkeletonData zeroBone{};
	AddJoint(zeroBone, u8"a", -1, Vector3f{ 0.0f, 0.0f, 0.0f });
	AddJoint(zeroBone, u8"a/b", 0, Vector3f{ 0.0f, 0.0f, 0.0f });
	AddJoint(zeroBone, u8"a/b/c", 1, Vector3f{ 0.0f, -1.0f, 0.0f });
	AnimPose zeroPose{ BindPose(zeroBone) };
	const AnimPose zeroBefore{ zeroPose };
	EXPECT_FALSE(SolveTwoBoneIk(zeroBone, zeroPose, AnimTwoBoneIkChain{ .root = 0, .mid = 1, .end = 2 },
		AnimTwoBoneIkGoal{ .position = Vector3f{ 0.5f, 0.0f, 0.0f } }));
	ExpectSamePose(zeroPose, zeroBefore, 0.0f);

	// 長さが極端に違う骨(下限 > 上限になりうる)と、目標が根に重なる場合も壊れない(有限・長さ不変)。
	SkeletonData uneven{};
	AddJoint(uneven, u8"a", -1, Vector3f{ 0.0f, 0.0f, 0.0f });
	AddJoint(uneven, u8"a/b", 0, Vector3f{ 1.0f, 0.0f, 0.0f });
	AddJoint(uneven, u8"a/b/c", 1, Vector3f{ 0.0f, 0.00002f, 0.0f });
	AnimPose unevenPose{ BindPose(uneven) };
	EXPECT_TRUE(SolveTwoBoneIk(uneven, unevenPose, AnimTwoBoneIkChain{ .root = 0, .mid = 1, .end = 2 },
		AnimTwoBoneIkGoal{ .position = Vector3f{ 0.0f, 0.0f, 0.0f } }));
	for (const AnimTransform& model : unevenPose.model)
	{
		EXPECT_TRUE(std::isfinite(model.translation.GetX()) && std::isfinite(model.rotation.GetW()));
	}
	EXPECT_NEAR((ModelPosition(unevenPose, 1) - ModelPosition(unevenPose, 0)).Length(), 1.0f, 1.0e-5f);
}

//--- Look-at ---

namespace
{
	[[nodiscard]] AnimLookAtChain HeadChain()
	{
		AnimLookAtChain chain{};
		chain.joints = { kSpine, kNeck, kHead, -1 };
		chain.shares = { 1.0f, 1.0f, 2.0f, 0.0f };
		chain.jointCount = 3;
		chain.aimAxis = Vector3f{ 0.0f, 0.0f, 1.0f };
		return chain;
	}

	[[nodiscard]] Vector3f HeadAim(const AnimPose& pose)
	{
		return pose.model[kHead].rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f });
	}
}

TEST(AnimIkTest, LookAtAimsTheHeadAndSplitsTheRotationByShare)
{
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	const Vector3f target{ 3.0f, 1.6f, 3.0f }; // 頭の高さで 45° 横
	ASSERT_TRUE(ApplyLookAt(skeleton, pose, HeadChain(), target, Math::Pi, 1.0f, Vector3f{ 0.0f, 1.0f, 0.0f }));
	EXPECT_LT(Vector3f::AngleBetween(HeadAim(pose), target - ModelPosition(pose, kHead)), 1.0e-3f);
	// 分担 1:1:2 = 背骨が 1/4。背骨は鉛直の軸まわりに回るので、背骨より上の位置は (ほぼ) 動かず、角度は 45°/4。
	EXPECT_NEAR(pose.model[kSpine].rotation.AngleRadians(), Math::DegreesToRadians(45.0f) * 0.25f, 2.0e-3f);
	EXPECT_NEAR(pose.model[kHead].rotation.AngleRadians(), Math::DegreesToRadians(45.0f), 2.0e-3f);
}

TEST(AnimIkTest, LookAtRespectsTheAngleBudgetWithWeightAndManyJoints)
{
	const SkeletonData skeleton{ MakeBody() };
	const Vector3f aimBefore{ 0.0f, 0.0f, 1.0f };
	// 目標は 120° 横(後ろ寄り)。上限 70°・重み 1 → 70°、重み 0.5 → 35°(何段に分けても aim₀ 基準)。
	const float yaw{ Math::DegreesToRadians(120.0f) };
	const Vector3f target{ 5.0f * std::sin(yaw), 1.6f, 5.0f * std::cos(yaw) };
	for (const float weight : { 1.0f, 0.5f })
	{
		AnimPose pose{ BindPose(skeleton) };
		ASSERT_TRUE(ApplyLookAt(skeleton, pose, HeadChain(), target, Math::DegreesToRadians(70.0f), weight,
			Vector3f{ 0.0f, 1.0f, 0.0f }));
		EXPECT_NEAR(Vector3f::AngleBetween(aimBefore, HeadAim(pose)), Math::DegreesToRadians(70.0f) * weight, 2.0e-3f)
			<< "weight " << weight;
	}

	AnimPose zero{ BindPose(skeleton) };
	const AnimPose before{ zero };
	EXPECT_TRUE(ApplyLookAt(skeleton, zero, HeadChain(), target, Math::Pi, 0.0f, Vector3f{ 0.0f, 1.0f, 0.0f }));
	ExpectSamePose(zero, before, 0.0f);
}

TEST(AnimIkTest, LookAtBehindAndAlongTheUpAxis)
{
	const SkeletonData skeleton{ MakeBody() };
	// 真後ろ: 上方向まわりに回って後ろを向く。
	AnimPose behind{ BindPose(skeleton) };
	const Vector3f back{ 0.0f, 1.6f, -5.0f };
	ASSERT_TRUE(ApplyLookAt(skeleton, behind, HeadChain(), back, Math::Pi, 1.0f, Vector3f{ 0.0f, 1.0f, 0.0f }));
	EXPECT_LT(Vector3f::AngleBetween(HeadAim(behind), back - ModelPosition(behind, kHead)), 1.0e-2f);

	// aim が上方向と平行で目標が真下: 上方向の軸では回せないので、垂直な軸で回って下を向く。
	AnimLookAtChain upChain{ HeadChain() };
	upChain.aimAxis = Vector3f{ 0.0f, 1.0f, 0.0f };
	AnimPose down{ BindPose(skeleton) };
	const Vector3f below{ 0.0f, -10.0f, 0.0f };
	ASSERT_TRUE(ApplyLookAt(skeleton, down, upChain, below, Math::Pi, 1.0f, Vector3f{ 0.0f, 1.0f, 0.0f }));
	const Vector3f aim{ down.model[kHead].rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) };
	EXPECT_LT(Vector3f::AngleBetween(aim, below - ModelPosition(down, kHead)), 1.0e-2f);
}

//--- Foot IK ---

namespace
{
	[[nodiscard]] AnimFootIkInput FootInput(const float weight = 1.0f, const float smoothing = 0.0f)
	{
		AnimFootIkInput input{};
		input.legs = { kLegL, kLegR, AnimTwoBoneIkChain{}, AnimTwoBoneIkChain{} };
		input.legCount = 2;
		input.pelvis = kPelvis;
		input.smoothingSeconds = smoothing;
		input.weight = weight;
		return input;
	}

	[[nodiscard]] AnimFootIkGroundSample Ground(const float height, const Vector3f& normal = Vector3f{ 0.0f, 1.0f, 0.0f })
	{
		return AnimFootIkGroundSample{ .hit = true, .position = Vector3f{ 0.0f, height, 0.0f }, .normal = normal };
	}
}

TEST(AnimIkTest, FootIkLowersThePelvisAndPlantsBothFeet)
{
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	const Vector3f footLBefore{ ModelPosition(pose, kFootL) };
	const Vector3f footRBefore{ ModelPosition(pose, kFootR) };
	const AnimFootIkGroundSample ground[]{ Ground(0.2f), Ground(-0.15f) };
	AnimFootIkState state{};
	AnimFootIkDebug debug{};
	ApplyFootIk(skeleton, pose, FootInput(), Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, state, &debug);

	// 骨盤はいちばん低い足(−0.15)まで下がる。足首は IK 前 + 地面の高さ。
	EXPECT_NEAR(ModelPosition(pose, kPelvis).GetY(), 1.0f - 0.15f, 1.0e-5f);
	ExpectNear(ModelPosition(pose, kFootL), footLBefore + Vector3f{ 0.0f, 0.2f, 0.0f }, 1.0e-4f);
	ExpectNear(ModelPosition(pose, kFootR), footRBefore + Vector3f{ 0.0f, -0.15f, 0.0f }, 1.0e-4f);
	EXPECT_NEAR(debug.pelvisOffset, -0.15f, 1.0e-6f);
	EXPECT_NEAR(debug.height[0], 0.2f, 1.0e-6f);
}

TEST(AnimIkTest, FootIkTiltsTheAnkleWithinTheLimit)
{
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	const Quaternion ankleBefore{ pose.model[kFootL].rotation };
	// 45° の斜面に、上限 30°。
	const Vector3f slope{ Quaternion::FromRotationX(Math::DegreesToRadians(45.0f)).RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) };
	const AnimFootIkGroundSample ground[]{ Ground(0.0f, slope), Ground(0.0f) };
	AnimFootIkState state{};
	ApplyFootIk(skeleton, pose, FootInput(), Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, state);
	EXPECT_NEAR(RotationAngleBetween(pose.model[kFootL].rotation, ankleBefore), Math::DegreesToRadians(30.0f), 1.0e-3f);
	EXPECT_LT(RotationAngleBetween(pose.model[kFootR].rotation, ankleBefore), 1.0e-5f);
}

TEST(AnimIkTest, FootIkMissIsNoopFirstAndDecaysAfterAHit)
{
	const SkeletonData skeleton{ MakeBody() };
	const AnimFootIkGroundSample miss[]{ AnimFootIkGroundSample{}, AnimFootIkGroundSample{} };

	// 初回の外れ: ポーズ不変(伸び切っていない脚でも曲げ直さない)。
	AnimPose first{ BindPose(skeleton) };
	const AnimPose before{ first };
	AnimFootIkState state{};
	ApplyFootIk(skeleton, first, FootInput(1.0f, 0.08f), Span<const AnimFootIkGroundSample>{ miss, 2 }, 1.0f / 60.0f, state);
	ExpectSamePose(first, before, 1.0e-6f);

	// 接地(初回は平滑化せず目標値)→ 外れ: 時定数で減衰する(即座には戻らない)。
	AnimFootIkState decay{};
	const AnimFootIkGroundSample hit[]{ Ground(0.2f), Ground(0.0f) };
	AnimPose a{ BindPose(skeleton) };
	ApplyFootIk(skeleton, a, FootInput(1.0f, 0.08f), Span<const AnimFootIkGroundSample>{ hit, 2 }, 1.0f / 60.0f, decay);
	EXPECT_NEAR(decay.height[0], 0.2f, 1.0e-6f);
	AnimPose b{ BindPose(skeleton) };
	const float dt{ 1.0f / 60.0f };
	ApplyFootIk(skeleton, b, FootInput(1.0f, 0.08f), Span<const AnimFootIkGroundSample>{ miss, 2 }, dt, decay);
	EXPECT_NEAR(decay.height[0], 0.2f * std::exp(-dt / 0.08f), 1.0e-5f);
	EXPECT_GT(ModelPosition(b, kFootL).GetY(), ModelPosition(before, kFootL).GetY() + 0.1f);
}

TEST(AnimIkTest, FootIkWeightScalesPelvisAndFeetAndZeroIsNoop)
{
	const SkeletonData skeleton{ MakeBody() };
	const AnimFootIkGroundSample ground[]{ Ground(0.2f), Ground(-0.15f) };

	AnimPose zero{ BindPose(skeleton) };
	const AnimPose before{ zero };
	AnimFootIkState zeroState{};
	ApplyFootIk(skeleton, zero, FootInput(0.0f), Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, zeroState);
	ExpectSamePose(zero, before, 0.0f);

	AnimPose half{ BindPose(skeleton) };
	AnimFootIkState halfState{};
	ApplyFootIk(skeleton, half, FootInput(0.5f), Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, halfState);
	EXPECT_NEAR(ModelPosition(half, kPelvis).GetY(), 1.0f - 0.075f, 1.0e-5f);
	EXPECT_NEAR(ModelPosition(half, kFootL).GetY(), ModelPosition(before, kFootL).GetY() + 0.1f, 1.0e-4f);
}

TEST(AnimIkTest, FootIkInvalidChainLeavesThePoseAndStateUntouched)
{
	// 膝に別の枝の joint(腕)を指定: 地面が低くても骨盤だけ下がる、を作らない(検証してからポーズを変える)。
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	const AnimPose before{ pose };
	AnimFootIkInput input{ FootInput() };
	input.legs[1] = AnimTwoBoneIkChain{ .root = kThighR, .mid = kLowerArm, .end = kFootR };
	const AnimFootIkGroundSample ground[]{ Ground(-0.2f), Ground(-0.2f) };
	AnimFootIkState state{};
	EXPECT_FALSE(ApplyFootIk(skeleton, pose, input, Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, state));
	ExpectSamePose(pose, before, 0.0f);
	EXPECT_FALSE(state.valid);

	// 骨盤が脚の根の祖先でない(骨盤に頭を指定)も同じ。
	AnimFootIkInput wrongPelvis{ FootInput() };
	wrongPelvis.pelvis = kHead;
	EXPECT_FALSE(ApplyFootIk(skeleton, pose, wrongPelvis, Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, state));
	ExpectSamePose(pose, before, 0.0f);

	// 段全体では結果に「掛けなかった」が返る(呼び出し側が warning を出す)。
	AnimIkEvalInput eval{};
	eval.skeleton = &skeleton;
	eval.footEnabled = true;
	eval.foot = input;
	eval.ground = Span<const AnimFootIkGroundSample>{ ground, 2 };
	eval.footState = &state;
	eval.twoBone[2].enabled = true;
	eval.twoBone[2].chain = AnimTwoBoneIkChain{ .root = kThighL, .mid = kCalfL, .end = kHand };
	const AnimIkEvalResult result{ EvaluateIk(eval, pose) };
	EXPECT_TRUE(result.footInvalid);
	EXPECT_TRUE(result.twoBoneInvalid[2]);
	EXPECT_FALSE(result.twoBoneInvalid[0]);
	ExpectSamePose(pose, before, 0.0f);
}

TEST(AnimIkTest, FootIkFlatGroundUnderNonUniformScaleIsNoop)
{
	// 非一様スケールでは「足を動かす向き」と「水平な地面の法線」が違う。平地(基準平面上の点・平面の法線)なら補正しない。
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	const AnimPose before{ pose };
	AnimFootIkInput input{ FootInput() };
	input.upModel = Vector3f{ 0.3f, 1.0f, 0.0f }.NormalizedUnsafe();
	input.flatGroundNormalModel = Vector3f{ -0.4f, 1.0f, 0.0f }.NormalizedUnsafe();
	const Vector3f onPlane{ 2.0f, 0.8f, 0.5f }; // dot((2, 0.8, 0.5), (−0.4, 1, 0)) = 0
	const AnimFootIkGroundSample ground[]{
		AnimFootIkGroundSample{ .hit = true, .position = onPlane, .normal = input.flatGroundNormalModel },
		AnimFootIkGroundSample{ .hit = true, .position = Vector3f{ 0.0f, 0.0f, 0.0f }, .normal = input.flatGroundNormalModel } };
	AnimFootIkState state{};
	ApplyFootIk(skeleton, pose, input, Span<const AnimFootIkGroundSample>{ ground, 2 }, 1.0f / 60.0f, state);
	EXPECT_NEAR(state.height[0], 0.0f, 1.0e-6f);
	ExpectSamePose(pose, before, 1.0e-6f);
}

//--- 段全体 ---

TEST(AnimIkTest, EvaluateIkResolvesJointSpaceTargetsAfterLookAt)
{
	// 手の目標を「頭の空間」で指定: Look-at で頭が回った後の頭から解決される(段の順 = Foot → Look-at → 2 ボーン)。
	const SkeletonData skeleton{ MakeBody() };
	AnimPose pose{ BindPose(skeleton) };
	AnimIkEvalInput input{};
	input.skeleton = &skeleton;
	input.lookAt.enabled = true;
	input.lookAt.chain = HeadChain();
	input.lookAt.target = AnimIkResolvedTarget{ .position = Vector3f{ 3.0f, 1.6f, 3.0f } };
	input.lookAt.maxAngleRadians = Math::Pi;
	input.twoBone[0].enabled = true;
	input.twoBone[0].chain = kArm;
	input.twoBone[0].target = AnimIkResolvedTarget{ .joint = kHead, .position = Vector3f{ -0.2f, -0.3f, 0.3f } };
	const AnimIkEvalResult result{ EvaluateIk(input, pose) };
	EXPECT_FALSE(result.lookAtInvalid);
	EXPECT_FALSE(result.twoBoneInvalid[0]);

	const AnimTransform expected{ ResolveIkTarget(pose, input.twoBone[0].target) };
	ExpectNear(ModelPosition(pose, kHand), expected.translation, 1.0e-4f);
	EXPECT_LT(Vector3f::AngleBetween(HeadAim(pose), Vector3f{ 3.0f, 1.6f, 3.0f } - ModelPosition(pose, kHead)), 1.0e-3f);
}
