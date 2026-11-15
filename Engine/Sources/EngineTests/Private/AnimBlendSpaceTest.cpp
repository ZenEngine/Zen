#include <ZnEngine/Animation/AnimPlayback.h>
#include <ZnEngine/Animation/AnimSampling.h>
#include <ZnEngine/Assets/ResAnimBlendSpace.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResAnimClip.h>
#include <ZnEngine/Assets/ResSkeleton.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <utility>
#include <ZnAsset/ProductBlob.h>
#include <cstring>
#include <string>
#include <ZnMeshCook/SkinnedMesh.h>
#include <cmath>
#include <gtest/gtest.h>
#include <limits>
#include <vector>

// ブレンドスペースの評価(Docs/Design/AnimBlendSpace.md §4)の純データ検証: 1D の重み・正規化時間での位相の同期・
// 非ループの末端・速度合わせ・パラメータの追従・支配サンプルだけのマーカー・クリップ再生からのクロスフェード。
using namespace zen;

namespace
{
	[[nodiscard]] SkeletonData MakeSkeleton()
	{
		SkeletonData skeleton{};
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		skeleton.joints.push_back(root);
		return skeleton;
	}

	/**
	* root.x が 0 → amplitude へ線形に進む 30Hz のクリップ(duration 秒)。位相 φ で x = amplitude * φ になるので、
	* 位相が揃っているかを x で確かめられる。
	*/
	[[nodiscard]] AnimClipData MakeRampClip(const float duration, const float amplitude, const float velocity = 0.0f)
	{
		AnimClipData clip{};
		clip.frameRate = 30.0f;
		clip.frameCount = static_cast<uint32_t>(std::lround(duration * 30.0f)) + 1;
		clip.duration = duration;
		clip.averageLinearVelocity = velocity;
		clip.jointPathHashes = { HashJointPath(u8"root") };
		const float last{ static_cast<float>(clip.frameCount - 1) };
		for (uint32_t frame = 0; frame < clip.frameCount; ++frame)
		{
			clip.rotations.insert(clip.rotations.end(), { 0.0f, 0.0f, 0.0f, 1.0f });
			clip.translations.insert(clip.translations.end(), { amplitude * static_cast<float>(frame) / last, 0.0f, 0.0f });
			clip.scales.push_back(1.0f);
		}
		return clip;
	}

	[[nodiscard]] AnimClipData MakeConstantClip(const float x)
	{
		AnimClipData clip{ MakeRampClip(1.0f, 0.0f) };
		for (size_t i = 0; i < clip.translations.size(); i += 3)
		{
			clip.translations[i] = x;
		}
		return clip;
	}

	float Step(const SkeletonData& skeleton, PlaybackState& playback, AnimEvalOutput& output, const float dt)
	{
		const AnimEvalInput input{ .skeleton = &skeleton, .playback = &playback, .deltaSeconds = dt };
		EvaluateAnimation(input, output);
		return output.pose.local[0].translation.GetX();
	}

	[[nodiscard]] Span<const AnimBlendSampleInput> SpanOf(const std::vector<AnimBlendSampleInput>& samples)
	{
		return Span<const AnimBlendSampleInput>{ samples.data(), samples.size() };
	}
}

TEST(AnimBlendSpaceTest, Weights1DInteriorEndsAndOutOfRange)
{
	const std::vector<AnimBlendSampleInput> samples{
		{ .position = 0.0f }, { .position = 1.6f }, { .position = 4.5f } };

	AnimBlendWeights1D w{ ComputeBlendWeights1D(SpanOf(samples), -1.0f) }; // 下端より外 = 下端に張り付く
	EXPECT_EQ(w.lower, 0u);
	EXPECT_EQ(w.upper, 0u);

	w = ComputeBlendWeights1D(SpanOf(samples), 0.8f);
	EXPECT_EQ(w.lower, 0u);
	EXPECT_EQ(w.upper, 1u);
	EXPECT_NEAR(w.upperWeight, 0.5f, 1e-6f);

	w = ComputeBlendWeights1D(SpanOf(samples), 1.6f); // ちょうど点の上 = 単独
	EXPECT_EQ(w.lower, 1u);
	EXPECT_EQ(w.upper, 1u);

	w = ComputeBlendWeights1D(SpanOf(samples), 3.05f);
	EXPECT_EQ(w.lower, 1u);
	EXPECT_EQ(w.upper, 2u);
	EXPECT_NEAR(w.upperWeight, 0.5f, 1e-5f);

	w = ComputeBlendWeights1D(SpanOf(samples), 10.0f); // 上端より外
	EXPECT_EQ(w.lower, 2u);
	EXPECT_EQ(w.upper, 2u);

	w = ComputeBlendWeights1D(SpanOf(samples), std::numeric_limits<float>::quiet_NaN()); // NaN は下端(未定義にしない)
	EXPECT_EQ(w.lower, 0u);
	EXPECT_EQ(w.upper, 0u);

	const std::vector<AnimBlendSampleInput> single{ { .position = 2.0f } };
	w = ComputeBlendWeights1D(SpanOf(single), 5.0f);
	EXPECT_EQ(w.lower, 0u);
	EXPECT_EQ(w.upper, 0u);
}

TEST(AnimBlendSpaceTest, SamplesOfDifferentLengthAdvanceInTheSamePhase)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData walk{ MakeRampClip(1.0f, 1.0f) };
	const AnimClipData run{ MakeRampClip(0.5f, 3.0f) };
	const std::vector<AnimBlendSampleInput> samples{
		{ .clip = &walk, .position = 0.0f }, { .clip = &run, .position = 1.0f } };

	PlaybackState playback{};
	playback.PlayBlend(SpanOf(samples), AnimBlendSettings{ .parameter = 0.5f }, AnimPlaySettings{ .loop = true });
	AnimEvalOutput output{};
	// 1 周 = 0.5 * 1.0 + 0.5 * 0.5 = 0.75 秒。0.3 秒で位相 0.4。
	// walk は 0.4 秒(x = 0.4)、run は 0.2 秒(x = 3 * 0.4 = 1.2)を同じ位相で引き、半々で混ざる = 0.8。
	const float x{ Step(skeleton, playback, output, 0.3f) };
	EXPECT_NEAR(playback.Time(), 0.4f, 1e-5f);
	EXPECT_NEAR(playback.BlendDebug().cycleSeconds, 0.75f, 1e-6f);
	EXPECT_NEAR(x, 0.8f, 1e-4f);

	// パラメータを変えても位相は続きから(時刻へ換算し直さない = 足の運びが飛ばない)。
	playback.SetBlendParameter(1.0f);
	Step(skeleton, playback, output, 0.1f); // run 単独: 1 周 0.5 秒 → 位相 +0.2
	EXPECT_NEAR(playback.Time(), 0.6f, 1e-5f);
	EXPECT_NEAR(output.pose.local[0].translation.GetX(), 3.0f * 0.6f, 1e-4f);
}

TEST(AnimBlendSpaceTest, NonLoopClampsPhaseAtTheEnd)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData a{ MakeRampClip(1.0f, 1.0f) };
	const AnimClipData b{ MakeRampClip(0.5f, 3.0f) };
	const std::vector<AnimBlendSampleInput> samples{ { .clip = &a, .position = 0.0f }, { .clip = &b, .position = 1.0f } };

	PlaybackState playback{};
	playback.PlayBlend(SpanOf(samples), AnimBlendSettings{ .parameter = 0.5f }, AnimPlaySettings{ .loop = false });
	AnimEvalOutput output{};
	const float x{ Step(skeleton, playback, output, 5.0f) };
	EXPECT_FLOAT_EQ(playback.Time(), 1.0f);
	EXPECT_NEAR(x, 2.0f, 1e-4f); // 両方とも末端(1 と 3)を半々
}

TEST(AnimBlendSpaceTest, ScaleRateToMatchSpeedUsesBlendedClipVelocity)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData idle{ MakeRampClip(1.0f, 0.0f, 0.0f) };
	const AnimClipData walk{ MakeRampClip(1.0f, 1.0f, 1.5f) };
	const AnimClipData run{ MakeRampClip(1.0f, 1.0f, 4.5f) };
	const std::vector<AnimBlendSampleInput> samples{
		{ .clip = &idle, .position = 0.0f }, { .clip = &walk, .position = 1.5f }, { .clip = &run, .position = 4.5f } };
	const AnimBlendSettings settings{ .parameter = 2.0f, .scaleRateToMatchSpeed = true, .rateScaleMin = 0.5f, .rateScaleMax = 2.0f };

	PlaybackState playback{};
	playback.PlayBlend(SpanOf(samples), settings, AnimPlaySettings{ .loop = true });
	AnimEvalOutput output{};
	Step(skeleton, playback, output, 0.1f);
	// p = 2.0 は walk と run の間の 1/6: 混ぜた速度 = 5/6 * 1.5 + 1/6 * 4.5 = 2.0 → 倍率 1。
	EXPECT_NEAR(playback.BlendDebug().rateScale, 1.0f, 1e-5f);

	playback.SetBlendParameter(1.0f); // idle と walk の間: 混ぜた速度 = 2/3 * 1.5 = 1.0 → 倍率 1
	Step(skeleton, playback, output, 0.1f);
	EXPECT_NEAR(playback.BlendDebug().rateScale, 1.0f, 1e-5f);

	playback.SetBlendParameter(9.0f); // 上端より外: run(4.5)に張り付き、倍率 2.0 でクランプ
	Step(skeleton, playback, output, 0.1f);
	EXPECT_NEAR(playback.BlendDebug().rateScale, 2.0f, 1e-5f);

	playback.SetBlendParameter(0.0f); // idle 単独 = 混ぜた速度 0 → 倍率 1(割らない)
	Step(skeleton, playback, output, 0.1f);
	EXPECT_NEAR(playback.BlendDebug().rateScale, 1.0f, 1e-5f);
}

TEST(AnimBlendSpaceTest, ParameterSmoothingStartsAtTargetThenApproachesExponentially)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData a{ MakeRampClip(1.0f, 1.0f) };
	const AnimClipData b{ MakeRampClip(1.0f, 1.0f) };
	const std::vector<AnimBlendSampleInput> samples{ { .clip = &a, .position = 0.0f }, { .clip = &b, .position = 1.0f } };

	PlaybackState playback{};
	playback.PlayBlend(SpanOf(samples), AnimBlendSettings{ .parameter = 0.25f, .parameterSmoothing = 1.0f },
		AnimPlaySettings{ .loop = true });
	AnimEvalOutput output{};
	Step(skeleton, playback, output, 0.1f);
	EXPECT_FLOAT_EQ(playback.BlendDebug().smoothedParameter, 0.25f); // 最初は目標値から(0 から立ち上げない)

	playback.SetBlendParameter(1.25f);
	Step(skeleton, playback, output, 1.0f); // 時定数 1 秒を 1 秒 = 差の (1 - e^-1)
	EXPECT_NEAR(playback.BlendDebug().smoothedParameter, 0.25f + (1.0f - std::exp(-1.0f)), 1e-5f);
	EXPECT_FLOAT_EQ(playback.BlendDebug().targetParameter, 1.25f);
}

TEST(AnimBlendSpaceTest, MarkersFireOnlyFromTheDominantSample)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	AnimClipData walk{ MakeRampClip(1.0f, 1.0f) };
	AnimClipData run{ MakeRampClip(0.5f, 1.0f) };
	constexpr uint64_t kWalkStep{ 0x57 };
	constexpr uint64_t kRunStep{ 0x52 };
	walk.markers.push_back(AnimClipMarker{ .markerHash = kWalkStep, .time = 0.25f });  // 位相 0.25
	run.markers.push_back(AnimClipMarker{ .markerHash = kRunStep, .time = 0.125f });   // 位相 0.25
	const std::vector<AnimBlendSampleInput> samples{ { .clip = &walk, .position = 0.0f }, { .clip = &run, .position = 1.0f } };

	PlaybackState playback{};
	playback.PlayBlend(SpanOf(samples), AnimBlendSettings{ .parameter = 0.25f }, AnimPlaySettings{ .loop = true });
	AnimEvalOutput output{};
	// 1 周 = 0.75 * 1.0 + 0.25 * 0.5 = 0.875 秒。位相 0.25 をまたぐまで進める。
	Step(skeleton, playback, output, 0.3f);
	ASSERT_EQ(output.events.size(), 1u); // 両方のクリップが同じ位相にマーカーを持つが、鳴るのは 1 回
	EXPECT_EQ(output.events[0].markerHash, kWalkStep); // 重み 0.75 の walk が支配
	EXPECT_NEAR(output.events[0].weight, 0.75f, 1e-5f);

	playback.SetBlendParameter(0.75f); // run が支配(重み 0.75)
	Step(skeleton, playback, output, 0.75f); // 次の周の位相 0.25 をまたぐ
	bool sawRun{ false };
	for (const AnimEventRecord& event : output.events)
	{
		EXPECT_EQ(event.markerHash, kRunStep);
		sawRun = true;
	}
	EXPECT_TRUE(sawRun);
}

TEST(AnimBlendSpaceTest, CrossFadeFromClipIntoBlendIsContinuous)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const AnimClipData standing{ MakeConstantClip(5.0f) };
	const AnimClipData a{ MakeConstantClip(1.0f) };
	const AnimClipData b{ MakeConstantClip(3.0f) };
	const std::vector<AnimBlendSampleInput> samples{ { .clip = &a, .position = 0.0f }, { .clip = &b, .position = 1.0f } };

	PlaybackState playback{};
	playback.Play(&standing, AnimPlaySettings{ .loop = true });
	AnimEvalOutput output{};
	EXPECT_NEAR(Step(skeleton, playback, output, 0.01f), 5.0f, 1e-5f);

	// ブレンド(値 2.0)へ 0.2 秒でクロスフェード: 直前の混合結果(5.0)の snapshot から滑らかに移る。
	playback.PlayBlend(SpanOf(samples), AnimBlendSettings{ .parameter = 0.5f }, AnimPlaySettings{ .loop = true, .fade = 0.2f });
	const float first{ Step(skeleton, playback, output, 0.1f) };
	EXPECT_NEAR(first, 5.0f + (2.0f - 5.0f) * 0.5f, 1e-4f); // フェード半分
	EXPECT_TRUE(playback.IsFading());
	EXPECT_NEAR(Step(skeleton, playback, output, 0.2f), 2.0f, 1e-4f);
	EXPECT_FALSE(playback.IsFading());
	EXPECT_TRUE(playback.IsBlend());

	// 空のサンプル列 = bind ポーズへ(クリップ再生の Stop と同じ)。
	playback.PlayBlend(Span<const AnimBlendSampleInput>{}, AnimBlendSettings{}, AnimPlaySettings{});
	EXPECT_FALSE(playback.IsBlend());
	EXPECT_NEAR(Step(skeleton, playback, output, 0.1f), 0.0f, 1e-5f);
}

// ---- 言語境界の golden(C# ZenEditor.Tests/AnimBlendSpaceAssetTests.cs の GoldenHex と同一) ----

namespace
{
	// 生成 AnimBlendSpaceProductWriter の実出力: サンプル Idle@0 / Walk@1.6(rate 1.25)/ Run@4.5(入力の順は 4.5, 0, 1.6 =
	// cook が並べ替える)、追従 0.15 秒、速度合わせ on・倍率 [0.5, 2]。割れたらレイアウト変更 = ProductVersion も変わっているはず。
	constexpr char kBlendSpaceGoldenHex[] =
		"505A52427D3CFE911C00000078000000010000009A99193E010000000000003F00000040300000000300000000000000"
		"A1000000000000000100000000000000000000000000803FB1000000000000000100000000000000CDCCCC3F0000A03F"
		"C1000000000000000100000000000000000090400000803F";

	ProductStorage FromHex(const std::string& hex)
	{
		std::vector<std::byte> bytes{};
		bytes.reserve(hex.size() / 2);
		auto nibble = [](char c) -> uint8_t
		{
			return c >= 'A' ? static_cast<uint8_t>(c - 'A' + 10) : static_cast<uint8_t>(c - '0');
		};
		for (size_t i = 0; i + 1 < hex.size(); i += 2)
		{
			bytes.push_back(static_cast<std::byte>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
		}
		return ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
	}
}

TEST(AnimBlendSpaceTest, CSharpCookedBlobLoadsSortedSamplesAndSettings)
{
	ResAnimBlendSpace blendSpace{};
	ASSERT_TRUE(blendSpace.LoadFromBlob(FromHex(kBlendSpaceGoldenHex))) << "C# writer の blob を開けない(レイアウト/版の不一致)";
	const Span<const AnimBlendSpaceSample> samples{ blendSpace.Samples() };
	ASSERT_EQ(samples.size(), 3u);
	EXPECT_FLOAT_EQ(samples[0].position, 0.0f);
	EXPECT_FLOAT_EQ(samples[1].position, 1.6f);
	EXPECT_FLOAT_EQ(samples[2].position, 4.5f);
	EXPECT_EQ(samples[0].clip, (Guid{ 0xA1, 1 }));
	EXPECT_EQ(samples[1].clip, (Guid{ 0xB1, 1 }));
	EXPECT_FLOAT_EQ(samples[1].rate, 1.25f);
	EXPECT_FLOAT_EQ(blendSpace.ParameterSmoothing(), 0.15f);
	EXPECT_TRUE(blendSpace.ScaleRateToMatchSpeed());
	EXPECT_FLOAT_EQ(blendSpace.RateScaleMin(), 0.5f);
	EXPECT_FLOAT_EQ(blendSpace.RateScaleMax(), 2.0f);
}

TEST(AnimBlendSpaceTest, BlobWithUnsupportedDimensionsIsRejected)
{
	std::string hex{ kBlendSpaceGoldenHex };
	ASSERT_EQ(hex.substr(32, 2), "01"); // root の先頭 = dimensions
	hex.replace(32, 2, "02");            // 2D は予約(v1 はロードしない)
	ResAnimBlendSpace blendSpace{};
	EXPECT_FALSE(blendSpace.LoadFromBlob(FromHex(hex)));
	EXPECT_FALSE(blendSpace.IsLoaded());
}

TEST(AnimBlendSpaceTest, AttachmentPlaysBlendSpaceAssetAndFollowsParameter)
{
	// golden の資産(Idle@0 / Walk@1.6 / Run@4.5)を、root.x = 位置 の定常クリップで組む = 混ぜた x がパラメータと一致する。
	constexpr Guid kSkeletonGuid{ 0x5E1, 0x9 };
	constexpr Guid kMeshGuid{ 0x5E2, 0x9 };
	constexpr Guid kBlendSpaceGuid{ 0xB5, 0x9 };
	ResourceManager resources{};
	{
		ResSkeleton skeleton{ ResSkeleton::FromSkeletonData(MakeSkeleton()) };
		skeleton.SetSourceGuid(kSkeletonGuid);
		(void)resources.AddProcedural<ResSkeleton>(std::move(skeleton));
		const std::pair<Guid, float> clips[]{ { Guid{ 0xA1, 1 }, 0.0f }, { Guid{ 0xB1, 1 }, 1.6f }, { Guid{ 0xC1, 1 }, 4.5f } };
		for (const auto& [guid, x] : clips)
		{
			ResAnimClip clip{ ResAnimClip::FromClipData(MakeConstantClip(x)) };
			clip.SetSourceGuid(guid);
			(void)resources.AddProcedural<ResAnimClip>(std::move(clip));
		}
		ResAnimBlendSpace blendSpace{};
		ASSERT_TRUE(blendSpace.LoadFromBlob(FromHex(kBlendSpaceGoldenHex)));
		blendSpace.SetSourceGuid(kBlendSpaceGuid);
		(void)resources.AddProcedural<ResAnimBlendSpace>(std::move(blendSpace));
	}
	ResSkinnedMesh meshResource{ ResSkinnedMesh::FromSkeletonBinding(kSkeletonGuid) };
	meshResource.SetSourceGuid(kMeshGuid);
	const TResourcePtr<ResSkinnedMesh> mesh{ resources.AddProcedural<ResSkinnedMesh>(std::move(meshResource)) };

	World world{};
	world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
	ASSERT_TRUE(world.Subsystems().Initialize());
	const EntityHandle player{ world.CreateEntity("Player") };
	{
		Entity* const entity{ world.GetEntity(player) };
		entity->AddComponent(new TransformComponent{});
		auto* const meshComponent{ new SkinnedMeshComponent{} };
		meshComponent->SetMesh(mesh);
		entity->AddComponent(meshComponent);
		world.NotifyEntityReady(player);
	}
	WorldAnimationAttachment& animation{ *world.Subsystems().Get<WorldAnimationAttachment>() };

	AnimPlayRequest request{};
	request.blendSpace = TResourcePtr<ResAnimBlendSpace>{ kBlendSpaceGuid };
	request.blendParameter = 3.05f;
	request.loop = true;
	const AnimPlaybackHandle handle{ animation.Play(player, request) };
	ASSERT_TRUE(handle.IsValid());

	const auto rootX{ [&]
	{
		AnimTransform root{};
		EXPECT_TRUE(animation.TryGetSocketTransform(player, HashJointPath(u8"root"), root));
		return root.translation.GetX();
	} };
	animation.EvaluatePoses(1.0f / 60.0f);
	EXPECT_NEAR(rootX(), 3.05f, 1e-4f); // Walk と Run の中間(最初の評価は目標値から)

	animation.SetBlendParameter(handle, 1.0f); // 追従 0.15 秒: 十分に時間が経てば目標値へ
	for (int i = 0; i < 120; ++i)
	{
		animation.EvaluatePoses(1.0f / 60.0f);
	}
	EXPECT_NEAR(rootX(), 1.0f, 1e-3f);
	EXPECT_TRUE(animation.GetStatus(handle).playing);

	// 再生源はどちらか一方: クリップとブレンドスペースの両方 / どちらも無い要求は無効ハンドル。
	AnimPlayRequest both{ request };
	both.clip = TResourcePtr<ResAnimClip>{ Guid{ 0xA1, 1 } };
	EXPECT_FALSE(animation.Play(player, both).IsValid());
	EXPECT_FALSE(animation.Play(player, AnimPlayRequest{}).IsValid());

	animation.DumpDebug(); // anim.dump の本体(落ちないこと)
	animation.Stop(handle, 0.0f);
	EXPECT_FALSE(animation.IsPlaying(handle));
	world.Subsystems().Deinitialize();
}
