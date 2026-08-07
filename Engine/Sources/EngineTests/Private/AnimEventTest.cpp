#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <cstdint>
#include <gtest/gtest.h>
#include <vector>

// ClipMarker → AnimEventRecord の発火条件(AnimationModel.md §2-6)を純データで検証する:
// 掃引区間 [prev,cur) のループ展開/逆再生/大 deltaTime の時系列順全発火/seek 非発火/
// 非 loop 末端の inclusive 単発/フェードアウト側(snapshot)の抑制+weight 記録。
using namespace zen;

namespace
{
	constexpr uint64_t kMarkA{ 0xAAAA };
	constexpr uint64_t kMarkB{ 0xBBBB };

	[[nodiscard]] SkeletonData MakeSkeleton()
	{
		SkeletonData skeleton{};
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		skeleton.joints.push_back(root);
		return skeleton;
	}

	/** duration=1s(frameRate=1, 2 フレーム)の定常クリップ+任意マーカー。 */
	[[nodiscard]] AnimClipData MakeClip(std::vector<AnimClipMarker> markers, const float x = 0.0f)
	{
		AnimClipData clip{};
		clip.frameRate = 1.0f;
		clip.frameCount = 2;
		clip.duration = 1.0f;
		clip.jointPathHashes = { HashJointPath(u8"root") };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clip.translations.insert(clip.translations.end(), { x, 0.0f, 0.0f });
			clip.scales.push_back(1.0f);
		}
		clip.markers = std::move(markers);
		return clip;
	}

	[[nodiscard]] std::vector<AnimEventRecord> Collect(const std::vector<AnimClipMarker>& markers,
		const float prev, const float cur, const bool loop, const bool inclusiveEnd = false,
		const float weight = 1.0f)
	{
		std::vector<AnimEventRecord> events{};
		CollectAnimEvents(Span<const AnimClipMarker>{ markers.data(), markers.size() },
			prev, cur, 1.0f, loop, inclusiveEnd, weight, events);
		return events;
	}
}

TEST(AnimEventTest, ForwardFiresOnceInHalfOpenInterval)
{
	const std::vector<AnimClipMarker> markers{ { .markerHash = kMarkA, .time = 0.5f } };

	EXPECT_EQ(Collect(markers, 0.0f, 0.4f, true).size(), 0u);  // 手前
	EXPECT_EQ(Collect(markers, 0.4f, 0.6f, true).size(), 1u);  // 跨いだ
	EXPECT_EQ(Collect(markers, 0.6f, 0.8f, true).size(), 0u);  // 通過後
	// 半開区間 [prev, cur): 始端は含む・終端は含まない=連続フレームで単発保証。
	EXPECT_EQ(Collect(markers, 0.4f, 0.5f, true).size(), 0u);
	EXPECT_EQ(Collect(markers, 0.5f, 0.6f, true).size(), 1u);
}

TEST(AnimEventTest, LoopWrapsAndLargeDeltaFiresAllInChronologicalOrder)
{
	const std::vector<AnimClipMarker> markers{
		{ .markerHash = kMarkA, .time = 0.25f }, { .markerHash = kMarkB, .time = 0.75f } };

	// ループ跨ぎ: 0.9 → 1.3(クリップ時間 0.9→0.3)は次周の 0.25 だけを発火。
	{
		const std::vector<AnimEventRecord> events{ Collect(markers, 0.9f, 1.3f, true) };
		ASSERT_EQ(events.size(), 1u);
		EXPECT_EQ(events[0].markerHash, kMarkA);
	}
	// 大 deltaTime(2 周): 全て時系列順に発火(A, B, A, B)。
	{
		const std::vector<AnimEventRecord> events{ Collect(markers, 0.0f, 2.0f, true) };
		ASSERT_EQ(events.size(), 4u);
		EXPECT_EQ(events[0].markerHash, kMarkA);
		EXPECT_EQ(events[1].markerHash, kMarkB);
		EXPECT_EQ(events[2].markerHash, kMarkA);
		EXPECT_EQ(events[3].markerHash, kMarkB);
	}
}

TEST(AnimEventTest, ReverseFiresInDescendingOrderAndWrapsBackward)
{
	const std::vector<AnimClipMarker> markers{
		{ .markerHash = kMarkA, .time = 0.25f }, { .markerHash = kMarkB, .time = 0.75f } };

	// 逆再生: (cur, prev] を降順(0.8→0.2 は B → A の順)。
	{
		const std::vector<AnimEventRecord> events{ Collect(markers, 0.8f, 0.2f, true) };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_EQ(events[0].markerHash, kMarkB);
		EXPECT_EQ(events[1].markerHash, kMarkA);
	}
	// 0 跨ぎの逆再生: 0.1 → -0.4(クリップ時間 0.1→0.6)は前周の 0.75 を発火。
	{
		const std::vector<AnimEventRecord> events{ Collect(markers, 0.1f, -0.4f, true) };
		ASSERT_EQ(events.size(), 1u);
		EXPECT_EQ(events[0].markerHash, kMarkB);
	}
}

TEST(AnimEventTest, SeekDoesNotFireAcrossJump)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clip{ MakeClip({ { .markerHash = kMarkA, .time = 0.5f } }) };
	PlaybackState playback{};
	AnimEvalOutput output{};
	const auto step{ [&](const float dt)
	{
		const AnimEvalInput input{ .skeleton = &skeleton, .playback = &playback, .deltaSeconds = dt };
		EvaluateAnimation(input, output);
	} };

	// startTime=0.9 で開始(0.5 を飛び越す seek)→ 発火しない。
	playback.Play(&clip, AnimPlaySettings{ .loop = true, .rate = 1.0f, .startTime = 0.9f });
	step(0.05f);
	EXPECT_EQ(output.events.size(), 0u);

	// 0.4 へ seek(巻き戻し)→ ジャンプでは発火せず、以後の掃引でだけ発火する。
	playback.Play(&clip, AnimPlaySettings{ .loop = true, .rate = 1.0f, .startTime = 0.4f });
	step(0.05f); // [0.40, 0.45)
	EXPECT_EQ(output.events.size(), 0u);
	step(0.1f); // [0.45, 0.55) → 発火
	ASSERT_EQ(output.events.size(), 1u);
	EXPECT_EQ(output.events[0].markerHash, kMarkA);
	EXPECT_NEAR(output.events[0].clipTime, 0.5f, 1e-6f);
	EXPECT_NEAR(output.events[0].weight, 1.0f, 1e-6f);

	// 出力バッファは評価ごとにクリアされる(跨がないフレームは空)。
	step(0.05f);
	EXPECT_EQ(output.events.size(), 0u);
}

TEST(AnimEventTest, NonLoopClampFiresEndMarkerExactlyOnce)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData clip{ MakeClip({
		{ .markerHash = kMarkA, .time = 0.5f }, { .markerHash = kMarkB, .time = 1.0f } }) };
	PlaybackState playback{};
	AnimEvalOutput output{};
	const auto step{ [&](const float dt)
	{
		const AnimEvalInput input{ .skeleton = &skeleton, .playback = &playback, .deltaSeconds = dt };
		EvaluateAnimation(input, output);
	} };

	// 大 dt で末端クランプ到達: 区間内 0.5 と端ちょうど 1.0 を時系列順に発火。
	playback.Play(&clip, AnimPlaySettings{ .loop = false, .rate = 1.0f });
	step(5.0f);
	ASSERT_EQ(output.events.size(), 2u);
	EXPECT_EQ(output.events[0].markerHash, kMarkA);
	EXPECT_EQ(output.events[1].markerHash, kMarkB);

	// 末端保持中は区間が空=再発火しない。
	step(1.0f);
	EXPECT_EQ(output.events.size(), 0u);
	step(1.0f);
	EXPECT_EQ(output.events.size(), 0u);
}

TEST(AnimEventTest, FadeOutSideIsSuppressedAndWeightIsRecorded)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	// A: 0.25 にマーカー(フェードアウト側=snapshot になった後は発火してはならない)。
	const AnimClipData clipA{ MakeClip({ { .markerHash = kMarkA, .time = 0.25f } }, 0.0f) };
	// B: 0.5 にマーカー(フェードイン側=アクティブ。weight 付きで発火する)。
	const AnimClipData clipB{ MakeClip({ { .markerHash = kMarkB, .time = 0.5f } }, 1.0f) };
	PlaybackState playback{};
	AnimEvalOutput output{};
	const auto step{ [&](const float dt)
	{
		const AnimEvalInput input{ .skeleton = &skeleton, .playback = &playback, .deltaSeconds = dt };
		EvaluateAnimation(input, output);
	} };

	playback.Play(&clipA, AnimPlaySettings{ .loop = true, .rate = 1.0f });
	step(0.1f); // A: [0, 0.1) → 発火なし・snapshot 元を確立
	EXPECT_EQ(output.events.size(), 0u);

	// A→B クロスフェード(1s)。0.55s 進めると A は凍結(0.25 を跨ぐはずだった)が、
	// snapshot は時間進行しないので A のマーカーは発火しない。B の 0.5 だけが weight 付きで発火。
	playback.Play(&clipB, AnimPlaySettings{ .loop = true, .rate = 1.0f, .fade = 1.0f });
	step(0.55f); // B: [0, 0.55) → 0.5 発火(weight = 0.55/1.0)
	ASSERT_EQ(output.events.size(), 1u);
	EXPECT_EQ(output.events[0].markerHash, kMarkB);
	EXPECT_NEAR(output.events[0].clipTime, 0.5f, 1e-6f);
	EXPECT_NEAR(output.events[0].weight, 0.55f, 1e-4f);
	EXPECT_TRUE(playback.IsFading());
}
