#include <ZnEngine/Animation/AnimLayers.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <gtest/gtest.h>

// レイヤーの純関数(Docs/Design/AnimationLayersIk.md §2-4): マスクの重み・Override / Additive・slot の snapshot の合成。
using namespace zen;

namespace
{
	void AddJoint(SkeletonData& skeleton, const char8_t* path, const int32_t parent)
	{
		SkeletonJointData joint{};
		joint.pathHash = HashJointPath(path);
		joint.parentIndex = parent;
		joint.bindTranslation = Vector3f{ 0.0f, 0.1f, 0.0f };
		skeleton.joints.push_back(joint);
	}

	// 0 root / 1 pelvis / 2 leg / 3 spine / 4 neck / 5 head / 6 arm(spine の子)
	[[nodiscard]] SkeletonData MakeSkeleton()
	{
		SkeletonData skeleton{};
		AddJoint(skeleton, u8"root", -1);
		AddJoint(skeleton, u8"root/pelvis", 0);
		AddJoint(skeleton, u8"root/pelvis/leg", 1);
		AddJoint(skeleton, u8"root/pelvis/spine", 1);
		AddJoint(skeleton, u8"root/pelvis/spine/neck", 3);
		AddJoint(skeleton, u8"root/pelvis/spine/neck/head", 4);
		AddJoint(skeleton, u8"root/pelvis/spine/arm", 3);
		return skeleton;
	}

	/** 全 joint の local を同じ値にしたポーズ。 */
	[[nodiscard]] AnimPose UniformPose(const size_t jointCount, const Vector3f& translation, const Quaternion& rotation)
	{
		AnimPose pose{};
		pose.local.resize(jointCount);
		for (AnimTransform& local : pose.local)
		{
			local.translation = translation;
			local.rotation = rotation;
			local.scale = 1.0f;
		}
		return pose;
	}

	[[nodiscard]] float AngleBetween(const Quaternion& a, const Quaternion& b)
	{
		return (a.Conjugated() * b).NormalizedOr(Quaternion::Identity).AngleRadians();
	}
}

TEST(AnimLayersTest, MaskWeightComesFromTheNearestListedAncestor)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimBoneMaskEntry entries[]{
		{ .jointPathHash = HashJointPath(u8"root/pelvis/spine"), .weight = 0.3f },
		{ .jointPathHash = HashJointPath(u8"root/pelvis/spine/neck"), .weight = 1.0f },
		{ .jointPathHash = HashJointPath(u8"no/such/joint"), .weight = 1.0f },
	};
	std::vector<float> weights{};
	uint32_t unknown{ 0 };
	BuildBoneMaskWeights(skeleton, Span<const AnimBoneMaskEntry>{ entries, 3 }, weights, unknown);
	ASSERT_EQ(weights.size(), skeleton.joints.size());
	EXPECT_EQ(unknown, 1u);
	EXPECT_FLOAT_EQ(weights[0], 0.0f); // root(どのエントリの下でもない)
	EXPECT_FLOAT_EQ(weights[1], 0.0f); // pelvis
	EXPECT_FLOAT_EQ(weights[2], 0.0f); // leg
	EXPECT_FLOAT_EQ(weights[3], 0.3f); // spine(自分)
	EXPECT_FLOAT_EQ(weights[4], 1.0f); // neck(自分)
	EXPECT_FLOAT_EQ(weights[5], 1.0f); // head(いちばん近い祖先 = neck)
	EXPECT_FLOAT_EQ(weights[6], 0.3f); // arm(いちばん近い祖先 = spine)

	// エントリ 0 個 = 全身 1。
	BuildBoneMaskWeights(skeleton, Span<const AnimBoneMaskEntry>{}, weights, unknown);
	EXPECT_EQ(unknown, 0u);
	for (const float weight : weights)
	{
		EXPECT_FLOAT_EQ(weight, 1.0f);
	}
}

TEST(AnimLayersTest, OverrideBlendsOnlyInsideTheMask)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const size_t count{ skeleton.joints.size() };
	AnimPose base{ UniformPose(count, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity) };
	const Quaternion layerRotation{ Quaternion::FromRotationY(1.0f) };
	const AnimPose layer{ UniformPose(count, Vector3f{ 1.0f, 0.0f, 0.0f }, layerRotation) };
	const AnimBoneMaskEntry upper[]{ { .jointPathHash = HashJointPath(u8"root/pelvis/spine"), .weight = 1.0f } };
	std::vector<float> mask{};
	uint32_t unknown{ 0 };
	BuildBoneMaskWeights(skeleton, Span<const AnimBoneMaskEntry>{ upper, 1 }, mask, unknown);

	ApplyAnimLayer(layer, nullptr, Span<const float>{ mask.data(), mask.size() }, AnimLayerMode::Override, 0.5f, base);
	for (size_t j = 0; j < count; ++j)
	{
		const bool inside{ mask[j] > 0.0f };
		EXPECT_NEAR(base.local[j].translation.GetX(), inside ? 0.5f : 0.0f, 1.0e-6f) << j;
		EXPECT_NEAR(AngleBetween(base.local[j].rotation, Quaternion::Identity), inside ? 0.5f : 0.0f, 1.0e-3f) << j;
	}
	EXPECT_TRUE(base.model.empty()); // model は合成し直す契約
}

TEST(AnimLayersTest, AdditiveAddsTheDifferenceFromTheReference)
{
	const size_t count{ 2 };
	const Quaternion baseRotation{ Quaternion::FromRotationX(0.3f) };
	AnimPose base{ UniformPose(count, Vector3f{ 0.0f, 1.0f, 0.0f }, baseRotation) };
	const AnimPose reference{ UniformPose(count, Vector3f{ 5.0f, 5.0f, 5.0f }, Quaternion::FromRotationZ(0.2f)) };
	// 参照からの差分 = 平行移動 (1, 0, 0)・回転 Y 0.4(親空間で左から)。
	const Quaternion delta{ Quaternion::FromRotationY(0.4f) };
	const AnimPose layer{ UniformPose(count, Vector3f{ 6.0f, 5.0f, 5.0f }, delta * Quaternion::FromRotationZ(0.2f)) };
	const float mask[]{ 1.0f, 0.0f };

	ApplyAnimLayer(layer, &reference, Span<const float>{ mask, 2 }, AnimLayerMode::Additive, 1.0f, base);
	EXPECT_NEAR(base.local[0].translation.GetX(), 1.0f, 1.0e-5f);
	EXPECT_NEAR(base.local[0].translation.GetY(), 1.0f, 1.0e-5f);
	EXPECT_LT(AngleBetween(base.local[0].rotation, delta * baseRotation), 1.0e-4f);
	EXPECT_NEAR(base.local[1].translation.GetX(), 0.0f, 1.0e-6f); // マスク外は不変
	EXPECT_LT(AngleBetween(base.local[1].rotation, baseRotation), 1.0e-6f);

	// 参照と同じポーズのレイヤー = 差分 0 = 不変。
	AnimPose unchanged{ UniformPose(count, Vector3f{ 0.0f, 1.0f, 0.0f }, baseRotation) };
	ApplyAnimLayer(reference, &reference, Span<const float>{ mask, 2 }, AnimLayerMode::Additive, 1.0f, unchanged);
	EXPECT_NEAR(unchanged.local[0].translation.GetX(), 0.0f, 1.0e-6f);
	EXPECT_LT(AngleBetween(unchanged.local[0].rotation, baseRotation), 1.0e-5f);
}

TEST(AnimLayersTest, SnapshotBlendTouchesOnlyAffectedJoints)
{
	const size_t count{ 3 };
	AnimPose pose{ UniformPose(count, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity) };
	const AnimPose snapshot{ UniformPose(count, Vector3f{ 2.0f, 0.0f, 0.0f }, Quaternion::FromRotationZ(1.0f)) };
	const uint8_t affected[]{ 1, 0, 1 };
	BlendLayerSnapshot(snapshot, Span<const uint8_t>{ affected, 3 }, 0.25f, pose);
	EXPECT_NEAR(pose.local[0].translation.GetX(), 0.5f, 1.0e-6f);
	EXPECT_NEAR(pose.local[1].translation.GetX(), 0.0f, 1.0e-6f);
	EXPECT_NEAR(pose.local[2].translation.GetX(), 0.5f, 1.0e-6f);
	EXPECT_NEAR(AngleBetween(pose.local[0].rotation, Quaternion::Identity), 0.25f, 1.0e-2f);

	// 重み 1 = snapshot そのもの(遷移の始まりで出力が連続する)。
	AnimPose start{ UniformPose(count, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity) };
	BlendLayerSnapshot(snapshot, Span<const uint8_t>{ affected, 3 }, 1.0f, start);
	EXPECT_NEAR(start.local[0].translation.GetX(), 2.0f, 1.0e-6f);
	EXPECT_LT(AngleBetween(start.local[2].rotation, snapshot.local[2].rotation), 1.0e-6f);
}
