#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <cstdint>
#include <gtest/gtest.h>
#include <cmath>
#include <vector>

// アニメーションサンプリング/合成の純関数(AnimSampling)を検証する:
// フレーム時間の正規化(loop/clamp)・remap(pathHash 結合)・nlerp/lerp・親子合成・palette 行列。
using namespace zen;

namespace
{
	/** 2 joint(root → root/spine, spine は +Y 1m)のスケルトン。 */
	[[nodiscard]] SkeletonData MakeSkeleton()
	{
		SkeletonData skeleton{};
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		skeleton.joints.push_back(root);
		SkeletonJointData spine{};
		spine.pathHash = HashJointPath(u8"root/spine");
		spine.parentIndex = 0;
		spine.bindTranslation = Vector3f{ 0.0f, 1.0f, 0.0f };
		skeleton.joints.push_back(spine);
		return skeleton;
	}

	/** root が X へ 0→1m 移動する 3 フレーム(30Hz)のクリップ。spine トラックは持たない(bind 継続)。 */
	[[nodiscard]] AnimClipData MakeClip()
	{
		AnimClipData clip{};
		clip.frameRate = 30.0f;
		clip.frameCount = 3;
		clip.duration = 2.0f / 30.0f;
		clip.jointPathHashes = { HashJointPath(u8"root") };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clip.translations.insert(clip.translations.end(), { static_cast<float>(frame) * 0.5f, 0.0f, 0.0f });
			clip.scales.push_back(1.0f);
		}
		return clip;
	}
}

TEST(AnimationPoseTest, FrameTimeLoopsAndClamps)
{
	const AnimClipData clip{ MakeClip() }; // duration = 2/30 s

	const AnimFrameTime mid{ MakeFrameTime(clip, 1.0f / 30.0f, /*loop*/ true) };
	EXPECT_EQ(mid.frame, 1u);
	EXPECT_NEAR(mid.alpha, 0.0f, 1e-4f);

	// loop: duration ちょうど → 先頭へ折り返し。
	const AnimFrameTime wrapped{ MakeFrameTime(clip, clip.duration, true) };
	EXPECT_EQ(wrapped.frame, 0u);
	EXPECT_NEAR(wrapped.alpha, 0.0f, 1e-4f);

	// 非 loop: 超過は末端(frame=count-2, alpha=1)にクランプ。
	const AnimFrameTime clamped{ MakeFrameTime(clip, 10.0f, false) };
	EXPECT_EQ(clamped.frame, clip.frameCount - 2);
	EXPECT_NEAR(clamped.alpha, 1.0f, 1e-4f);

	// 負時間 loop は正へ折り返す。
	const AnimFrameTime negative{ MakeFrameTime(clip, -1.0f / 30.0f, true) };
	EXPECT_EQ(negative.frame, 1u);
}

TEST(AnimationPoseTest, SampleInterpolatesAndFallsBackToBind)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clip{ MakeClip() };
	const std::vector<int32_t> remap{ BuildClipRemap(clip, skeleton) };
	ASSERT_EQ(remap.size(), 1u);
	EXPECT_EQ(remap[0], 0); // root トラック → joint0

	AnimPose pose{};
	// frame 0.5(t = 0.5/30)→ root.x = 0.25(0 と 0.5 の中点)。
	SampleClip(clip, skeleton, remap, MakeFrameTime(clip, 0.5f / 30.0f, true), pose);
	ASSERT_EQ(pose.local.size(), 2u);
	EXPECT_NEAR(pose.local[0].translation.GetX(), 0.25f, 1e-4f);
	// トラックが無い spine は bind local のまま。
	EXPECT_NEAR(pose.local[1].translation.GetY(), 1.0f, 1e-6f);

	ComposeModelPose(skeleton, pose);
	ASSERT_EQ(pose.model.size(), 2u);
	// spine model = root(+0.25, 0, 0) の子 = (0.25, 1, 0)。
	EXPECT_NEAR(pose.model[1].translation.GetX(), 0.25f, 1e-4f);
	EXPECT_NEAR(pose.model[1].translation.GetY(), 1.0f, 1e-4f);
}

TEST(AnimationPoseTest, ComposeAppliesParentRotationAndScale)
{
	SkeletonData skeleton{ MakeSkeleton() };
	AnimPose pose{};
	SampleBindPose(skeleton, pose);
	// root を Z 軸 90° 回転+scale 2 → spine(local +Y1)は model で (-2, 0, 0) 方向。
	pose.local[0].rotation = Quaternion::FromRotationZ(3.14159265f * 0.5f);
	pose.local[0].scale = 2.0f;
	ComposeModelPose(skeleton, pose);
	EXPECT_NEAR(pose.model[1].translation.GetX(), -2.0f, 1e-3f);
	EXPECT_NEAR(pose.model[1].translation.GetY(), 0.0f, 1e-3f);
	EXPECT_NEAR(pose.model[1].scale, 2.0f, 1e-5f);
}

TEST(AnimationPoseTest, ModelMatrixMatchesQuaternionRotate)
{
	AnimTransform model{};
	model.translation = Vector3f{ 1.0f, 2.0f, 3.0f };
	model.rotation = Quaternion::FromRotationY(0.7f);
	model.scale = 1.5f;
	float m[12]{};
	ModelTransformToMatrix3x4(model, m);

	const Vector3f p{ 0.3f, -0.6f, 0.9f };
	const Vector3f expected{ model.rotation.RotateVector(p * model.scale) + model.translation };
	const float px{ m[0] * p.GetX() + m[1] * p.GetY() + m[2] * p.GetZ() + m[3] };
	const float py{ m[4] * p.GetX() + m[5] * p.GetY() + m[6] * p.GetZ() + m[7] };
	const float pz{ m[8] * p.GetX() + m[9] * p.GetY() + m[10] * p.GetZ() + m[11] };
	EXPECT_NEAR(px, expected.GetX(), 1e-4f);
	EXPECT_NEAR(py, expected.GetY(), 1e-4f);
	EXPECT_NEAR(pz, expected.GetZ(), 1e-4f);
}

TEST(AnimationPoseTest, RemapIgnoresUnknownTracksDeterministically)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	AnimClipData clip{ MakeClip() };
	clip.jointPathHashes.push_back(HashJointPath(u8"other/leaf")); // スケルトンに無いトラック
	clip.rotations.insert(clip.rotations.end(), clip.frameCount * 4, 0.0f);
	clip.translations.insert(clip.translations.end(), clip.frameCount * 3, 9.0f);
	clip.scales.insert(clip.scales.end(), clip.frameCount, 1.0f);
	// frame-major へ並べ直しはしない(このテストでは remap の -1 判定だけを見る)。
	const std::vector<int32_t> remap{ BuildClipRemap(clip, skeleton) };
	ASSERT_EQ(remap.size(), 2u);
	EXPECT_EQ(remap[0], 0);
	EXPECT_EQ(remap[1], -1);
}
