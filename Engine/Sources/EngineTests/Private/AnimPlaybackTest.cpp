#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <cmath>
#include <gtest/gtest.h>

// 再生契約の純データ検証: BlendPoses(重み/正規化)・PlaybackState(時間進行/ループ/クロスフェード/
// フェード中割り込みの連続性/rate)・ハンドル世代(slot_map 式)。
// World / ResourceManager を一切 new せず組めること自体が Gather/Evaluate 分離の検証になる。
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

	/** root.x が常に x の 2 フレーム(30Hz)定常クリップ。 */
	[[nodiscard]] AnimClipData MakeConstantClip(const float x)
	{
		AnimClipData clip{};
		clip.frameRate = 30.0f;
		clip.frameCount = 2;
		clip.duration = 1.0f / 30.0f;
		clip.jointPathHashes = { HashJointPath(u8"root") };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clip.translations.insert(clip.translations.end(), { x, 0.0f, 0.0f });
			clip.scales.push_back(1.0f);
		}
		return clip;
	}

	/** root.x が 0→1 へ線形移動する 31 フレーム(30Hz・duration=1s)のクリップ。 */
	[[nodiscard]] AnimClipData MakeLinearClip()
	{
		AnimClipData clip{};
		clip.frameRate = 30.0f;
		clip.frameCount = 31;
		clip.duration = 1.0f;
		clip.jointPathHashes = { HashJointPath(u8"root") };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clip.translations.insert(clip.translations.end(),
				{ static_cast<float>(frame) / 30.0f, 0.0f, 0.0f });
			clip.scales.push_back(1.0f);
		}
		return clip;
	}

	/** 1 ステップ評価(出力の root.x を返す)。 */
	float Step(const SkeletonData& skeleton, PlaybackState& playback, AnimEvalOutput& output, const float dt)
	{
		const AnimEvalInput input{ .skeleton = &skeleton, .playback = &playback, .deltaSeconds = dt };
		EvaluateAnimation(input, output);
		return output.pose.local[0].translation.GetX();
	}
}

TEST(AnimPlaybackTest, BlendPosesWeightEndpointsAndMidpoint)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	AnimPose a{}, b{};
	SampleBindPose(skeleton, a);
	SampleBindPose(skeleton, b);
	a.local[0].translation = Vector3f{ 0.0f, 0.0f, 0.0f };
	b.local[0].translation = Vector3f{ 2.0f, 0.0f, 0.0f };
	b.local[0].rotation = Quaternion::FromRotationZ(3.14159265f * 0.5f); // Z 90°
	a.local[0].scale = 1.0f;
	b.local[0].scale = 3.0f;

	AnimPose out{};
	BlendPoses(a, b, 0.0f, out);
	EXPECT_NEAR(out.local[0].translation.GetX(), 0.0f, 1e-6f);
	EXPECT_NEAR(out.local[0].scale, 1.0f, 1e-6f);
	EXPECT_NEAR(out.local[0].rotation.GetW(), 1.0f, 1e-5f); // identity

	BlendPoses(a, b, 1.0f, out);
	EXPECT_NEAR(out.local[0].translation.GetX(), 2.0f, 1e-6f);
	EXPECT_NEAR(out.local[0].scale, 3.0f, 1e-6f);

	BlendPoses(a, b, 0.5f, out);
	EXPECT_NEAR(out.local[0].translation.GetX(), 1.0f, 1e-6f);
	EXPECT_NEAR(out.local[0].scale, 2.0f, 1e-6f);
	// 回転は nlerp(正規化必須): 中間は Z 45° 相当・単位長。
	const Quaternion& q{ out.local[0].rotation };
	const float length{ std::sqrt(q.GetX() * q.GetX() + q.GetY() * q.GetY() + q.GetZ() * q.GetZ() + q.GetW() * q.GetW()) };
	EXPECT_NEAR(length, 1.0f, 1e-5f);
	const Quaternion expected{ Quaternion::FromRotationZ(3.14159265f * 0.25f) };
	EXPECT_NEAR(std::fabs(q.GetZ() * expected.GetZ() + q.GetW() * expected.GetW()), 1.0f, 1e-4f);
}

TEST(AnimPlaybackTest, BlendPosesTakesShortestPathOnNegatedQuaternion)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	AnimPose a{}, b{};
	SampleBindPose(skeleton, a);
	SampleBindPose(skeleton, b);
	// 同一回転の符号反転表現(q と -q)。素朴な lerp は 0.5 で零長になる。
	a.local[0].rotation = Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f };
	b.local[0].rotation = Quaternion{ 0.0f, 0.0f, 0.0f, -1.0f };
	AnimPose out{};
	BlendPoses(a, b, 0.5f, out);
	const Quaternion& q{ out.local[0].rotation };
	const float length{ std::sqrt(q.GetX() * q.GetX() + q.GetY() * q.GetY() + q.GetZ() * q.GetZ() + q.GetW() * q.GetW()) };
	EXPECT_NEAR(length, 1.0f, 1e-5f);            // 正規化されている
	EXPECT_NEAR(std::fabs(q.GetW()), 1.0f, 1e-5f); // 実回転は identity のまま
}

TEST(AnimPlaybackTest, PlaybackAdvancesLoopsAndClamps)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clip{ MakeLinearClip() }; // duration=1s, x=t
	PlaybackState playback{};
	AnimEvalOutput output{};

	// 通常再生: 時間が dt ずつ進む(x=t で観測)。
	playback.Play(&clip, AnimPlaySettings{ .loop = true, .rate = 1.0f });
	float x{ Step(skeleton, playback, output, 0.25f) };
	EXPECT_NEAR(playback.Time(), 0.25f, 1e-5f);
	EXPECT_NEAR(x, 0.25f, 1e-3f);
	x = Step(skeleton, playback, output, 0.25f);
	EXPECT_NEAR(x, 0.5f, 1e-3f);

	// ループ: duration 越えはクリップ内で折り返す(0.5+0.75 = 1.25 → 0.25 相当)。
	x = Step(skeleton, playback, output, 0.75f);
	EXPECT_NEAR(x, 0.25f, 1e-2f); // 端フレームの補間分だけ緩め
	EXPECT_NEAR(playback.Time(), 1.25f, 1e-5f); // 時刻自体は単調増加(折り返しは Sample 側)

	// 非ループ: 末端クランプ(終端保持)。
	playback.Play(&clip, AnimPlaySettings{ .loop = false, .rate = 1.0f });
	x = Step(skeleton, playback, output, 5.0f);
	EXPECT_NEAR(playback.Time(), clip.duration, 1e-6f);
	EXPECT_NEAR(x, 1.0f, 1e-3f);
	EXPECT_TRUE(playback.IsPlaying());

	// model も合成済み(spine = root の子)。
	ASSERT_EQ(output.pose.model.size(), 2u);
	EXPECT_NEAR(output.pose.model[1].translation.GetY(), 1.0f, 1e-4f);
}

TEST(AnimPlaybackTest, PlaybackRateScalesTimeAndCanChange)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clip{ MakeLinearClip() };
	PlaybackState playback{};
	AnimEvalOutput output{};

	playback.Play(&clip, AnimPlaySettings{ .loop = true, .rate = 2.0f });
	Step(skeleton, playback, output, 0.25f);
	EXPECT_NEAR(playback.Time(), 0.5f, 1e-5f); // 2 倍速

	playback.SetRate(0.5f);
	Step(skeleton, playback, output, 0.5f);
	EXPECT_NEAR(playback.Time(), 0.75f, 1e-5f); // 0.5 + 0.5*0.5
}

TEST(AnimPlaybackTest, CrossFadeBlendsAndCompletes)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clipA{ MakeConstantClip(0.0f) };
	const AnimClipData clipB{ MakeConstantClip(1.0f) };
	PlaybackState playback{};
	AnimEvalOutput output{};

	playback.Play(&clipA, AnimPlaySettings{ .loop = true });
	Step(skeleton, playback, output, 1.0f / 60.0f); // 直前評価を確立(snapshot 元)

	playback.Play(&clipB, AnimPlaySettings{ .loop = true, .fade = 0.1f });
	EXPECT_TRUE(playback.IsFading());
	// w=0.5: snapshot(A=0) と B=1 の中間。
	float x{ Step(skeleton, playback, output, 0.05f) };
	EXPECT_NEAR(x, 0.5f, 1e-4f);
	EXPECT_TRUE(playback.IsFading());
	// w>=1: フェード完了=純 B。
	x = Step(skeleton, playback, output, 0.05f);
	EXPECT_NEAR(x, 1.0f, 1e-4f);
	EXPECT_FALSE(playback.IsFading());
}

TEST(AnimPlaybackTest, InterruptedFadeIsContinuousViaSnapshot)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clipA{ MakeConstantClip(0.0f) };
	const AnimClipData clipB{ MakeConstantClip(1.0f) };
	const AnimClipData clipC{ MakeConstantClip(2.0f) };
	PlaybackState playback{};
	AnimEvalOutput output{};

	playback.Play(&clipA, AnimPlaySettings{ .loop = true });
	Step(skeleton, playback, output, 1.0f / 60.0f);

	// A→B フェード(1s)を半分まで進める → 混合値 x=0.5。
	playback.Play(&clipB, AnimPlaySettings{ .loop = true, .fade = 1.0f });
	float xBefore{ 0.0f };
	for (int i = 0; i < 5; ++i)
	{
		xBefore = Step(skeleton, playback, output, 0.1f);
	}
	EXPECT_NEAR(xBefore, 0.5f, 1e-4f);

	// フェード中割り込み: 現在の混合結果(0.5)を snapshot し、snapshot→C をフェード。
	// 2 スロット差し替えなら基底が A(=0) に戻ってポップするが、snapshot 経由は連続。
	playback.Play(&clipC, AnimPlaySettings{ .loop = true, .fade = 1.0f });
	const float dt{ 0.001f };
	const float xAfter{ Step(skeleton, playback, output, dt) };
	// 連続性の数値検証: 1 ステップの変化は「(目標-現在) × dt/fade」以下+誤差。
	const float maxStep{ (2.0f - xBefore) * (dt / 1.0f) + 1e-4f };
	EXPECT_LE(std::fabs(xAfter - xBefore), maxStep);

	// snapshot は静止ポーズ: 以後は snapshot(0.5)→C(2.0) の線形補間に正確に乗る。
	const float x1{ Step(skeleton, playback, output, 0.1f) }; // w=0.101
	const float x2{ Step(skeleton, playback, output, 0.1f) }; // w=0.201
	EXPECT_NEAR(x1, 0.5f + (2.0f - 0.5f) * 0.101f, 1e-3f);
	EXPECT_NEAR(x2, 0.5f + (2.0f - 0.5f) * 0.201f, 1e-3f);
}

TEST(AnimPlaybackTest, StopFadesToBindPose)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clip{ MakeConstantClip(4.0f) };
	PlaybackState playback{};
	AnimEvalOutput output{};

	playback.Play(&clip, AnimPlaySettings{ .loop = true });
	Step(skeleton, playback, output, 1.0f / 60.0f);

	playback.Stop(0.2f); // bind(root x=0)へのフェード
	EXPECT_FALSE(playback.IsPlaying());
	float x{ Step(skeleton, playback, output, 0.1f) };
	EXPECT_NEAR(x, 2.0f, 1e-4f); // 4.0 → 0.0 の中間
	x = Step(skeleton, playback, output, 0.1f);
	EXPECT_NEAR(x, 0.0f, 1e-4f);
	EXPECT_FALSE(playback.IsFading());
}

TEST(AnimPlaybackTest, HandleGenerationInvalidatesStaleKeys)
{
	AnimPlaybackTable table{};

	const AnimPlaybackHandle invalid{};
	EXPECT_FALSE(invalid.IsValid());
	EXPECT_FALSE(table.IsValid(invalid));
	EXPECT_EQ(table.Resolve(invalid), nullptr);

	const AnimPlaybackHandle h1{ table.Register(42) };
	EXPECT_TRUE(h1.IsValid());
	ASSERT_NE(table.Resolve(h1), nullptr);
	EXPECT_EQ(*table.Resolve(h1), 42u);

	const AnimPlaybackHandle h2{ table.Register(43) };
	EXPECT_FALSE(h1.key == h2.key); // ハンドルは一意

	// Unregister(=停止/置換/entity 破棄)後、旧ハンドルは世代不一致で無効。
	table.Unregister(h1);
	EXPECT_FALSE(table.IsValid(h1));
	EXPECT_EQ(table.Resolve(h1), nullptr);
	EXPECT_TRUE(table.IsValid(h2)); // 他ハンドルは無傷

	// スロットが再利用されても旧ハンドルは復活しない(世代が進む)。
	for (int i = 0; i < 200; ++i)
	{
		const AnimPlaybackHandle h{ table.Register(100u + static_cast<uint64_t>(i)) };
		EXPECT_TRUE(table.IsValid(h));
		EXPECT_FALSE(table.IsValid(h1));
		table.Unregister(h);
	}
	EXPECT_FALSE(table.IsValid(h1));
	EXPECT_TRUE(table.IsValid(h2));
}
