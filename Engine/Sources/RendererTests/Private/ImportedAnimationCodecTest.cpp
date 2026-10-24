#include <gtest/gtest.h>

#include <ZnMeshCook/ImportedAnimation.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/AssetTypeNames.h> // 正典型名 / 導出 ID
#include <ZnCore/Misc/Guid.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <vector>
#include <ZenTesting/TempDirectory.h>

using namespace zen;

//------------------------------------------------------------------
// Skeleton / AnimClip の authoring 形式('ZSKA' / 'ZANA')と cook(authoring → product)
//------------------------------------------------------------------
namespace
{
	SkeletonData MakeSkeleton()
	{
		SkeletonData skeleton{};
		SkeletonJointData root{};
		root.pathHash = HashJointPath(u8"root");
		root.parentIndex = -1;
		root.bindTranslation = Vector3f{ 0.0f, 1.0f, 0.0f };
		root.name = String{ u8"root" };
		SkeletonJointData spine{};
		spine.pathHash = HashJointPath(u8"root/spine");
		spine.parentIndex = 0;
		spine.bindTranslation = Vector3f{ 0.0f, 0.5f, 0.0f };
		spine.bindRotation = Quaternion{ 0.0f, 0.7071068f, 0.0f, 0.7071068f };
		spine.bindScale = Vector3f{ 1.0f, 2.0f, 1.0f };
		spine.name = String{ u8"spine" };
		skeleton.joints.push_back(std::move(root));
		skeleton.joints.push_back(std::move(spine));
		return skeleton;
	}

	/** 2 joint × N frame。root は +X へ毎フレーム 0.1m 進み(ルートモーション)、spine は per-axis スケール。 */
	ImportedAnimClipData MakeClip(const uint32_t frameCount)
	{
		ImportedAnimClipData clip{};
		clip.sampleRate = 30.0f;
		clip.frameCount = frameCount;
		clip.rootJoint = 0;
		clip.jointPathHashes = { HashJointPath(u8"root"), HashJointPath(u8"root/spine") };
		const size_t samples{ clip.SampleCount() };
		clip.rotations.resize(samples * 4);
		clip.translations.resize(samples * 3);
		clip.scales.resize(samples * 3);
		for (uint32_t f = 0; f < frameCount; ++f)
		{
			for (size_t j = 0; j < 2; ++j)
			{
				const size_t s{ static_cast<size_t>(f) * 2 + j };
				clip.rotations[s * 4 + 3] = 1.0f;
				clip.translations[s * 3 + 0] = j == 0 ? 0.1f * static_cast<float>(f) : 0.0f;
				clip.translations[s * 3 + 1] = j == 0 ? 1.0f : 0.5f;
				clip.scales[s * 3 + 0] = 1.0f;
				clip.scales[s * 3 + 1] = j == 1 ? 2.0f : 1.0f;
				clip.scales[s * 3 + 2] = j == 1 ? 4.0f : 1.0f;
			}
		}
		return clip;
	}
}

TEST(ImportedAnimationCodecTest, SkeletonRoundtripIsByteStable)
{
	const SkeletonData skeleton{ MakeSkeleton() };
	const std::vector<std::byte> blob{ BuildImportedSkeleton(skeleton) };
	SkeletonData back{};
	ASSERT_TRUE(ParseImportedSkeleton(Span<const std::byte>{ blob.data(), blob.size() }, back));
	ASSERT_EQ(back.joints.size(), 2u);
	EXPECT_EQ(back.joints[1].pathHash, skeleton.joints[1].pathHash);
	EXPECT_EQ(back.joints[1].parentIndex, 0);
	EXPECT_FLOAT_EQ(back.joints[1].bindScale.GetY(), 2.0f);
	EXPECT_EQ(back.joints[0].name, skeleton.joints[0].name);
	EXPECT_EQ(back.joints[1].name, skeleton.joints[1].name);
	EXPECT_EQ(BuildImportedSkeleton(back), blob); // 再保存がバイト一致

	// 破損: 親→子順違反は fail-loud。
	std::vector<std::byte> broken{ blob };
	ImportedSkeletonJoint joint{};
	std::memcpy(&joint, broken.data() + 16, sizeof(joint));
	joint.parentIndex = 1; // root の親が自分より後ろ
	std::memcpy(broken.data() + 16, &joint, sizeof(joint));
	EXPECT_FALSE(ParseImportedSkeleton(Span<const std::byte>{ broken.data(), broken.size() }, back));
	EXPECT_FALSE(ParseImportedSkeleton(Span<const std::byte>{ blob.data(), blob.size() - 1 }, back)); // 末尾欠け
}

TEST(ImportedAnimationCodecTest, AnimClipRoundtripIsByteStable)
{
	const ImportedAnimClipData clip{ MakeClip(4) };
	const std::vector<std::byte> blob{ BuildImportedAnimClip(clip) };
	ImportedAnimClipData back{};
	ASSERT_TRUE(ParseImportedAnimClip(Span<const std::byte>{ blob.data(), blob.size() }, back));
	EXPECT_EQ(back.frameCount, 4u);
	EXPECT_EQ(back.rootJoint, 0u);
	EXPECT_FLOAT_EQ(back.sampleRate, 30.0f);
	EXPECT_EQ(back.jointPathHashes, clip.jointPathHashes);
	EXPECT_EQ(back.rotations, clip.rotations);
	EXPECT_EQ(back.translations, clip.translations);
	EXPECT_EQ(back.scales, clip.scales); // per-axis のまま
	EXPECT_EQ(BuildImportedAnimClip(back), blob);
	EXPECT_FALSE(ParseImportedAnimClip(Span<const std::byte>{ blob.data(), blob.size() - 4 }, back));
}

TEST(ImportedAnimationCodecTest, CookExtractsRootMotionAndReducesScaleToUniform)
{
	const ImportedAnimClipData clip{ MakeClip(31) };
	AnimClipData cooked{};
	CookAnimClip(clip, AnimClipCookOptions{ .extractRootMotion = true }, cooked);
	EXPECT_EQ(cooked.frameCount, 31u);
	EXPECT_FLOAT_EQ(cooked.frameRate, 30.0f);
	EXPECT_FLOAT_EQ(cooked.duration, 1.0f);
	ASSERT_EQ(cooked.rootMotion.size(), 31u);
	// in-place 化: ポーズ側 root の水平移動はゼロ、rootMotion 終端 = 3m、平均速度 3m/s。
	for (uint32_t f = 0; f < cooked.frameCount; ++f)
	{
		const size_t s{ static_cast<size_t>(f) * 2 };
		EXPECT_FLOAT_EQ(cooked.translations[s * 3 + 0], 0.0f);
		EXPECT_FLOAT_EQ(cooked.translations[s * 3 + 1], 1.0f); // 垂直は残る
	}
	EXPECT_NEAR(cooked.rootMotion.back().translationX, 3.0f, 1e-5f);
	EXPECT_NEAR(cooked.averageLinearVelocity, 3.0f, 1e-4f);
	// uniform スケール = 3 軸平均(spine: (1+2+4)/3)。
	EXPECT_NEAR(cooked.scales[1], 7.0f / 3.0f, 1e-6f);
	EXPECT_FLOAT_EQ(cooked.scales[0], 1.0f);

	// 抽出しない設定: ポーズ側に移動が残り、rootMotion は空。
	AnimClipData raw{};
	CookAnimClip(clip, AnimClipCookOptions{ .extractRootMotion = false }, raw);
	EXPECT_TRUE(raw.rootMotion.empty());
	EXPECT_NEAR(raw.translations[static_cast<size_t>(30) * 2 * 3 + 0], 3.0f, 1e-5f);
}

TEST(ImportedAnimationCodecTest, LegacyProductConvertsBackToAuthoringForm)
{
	// 旧形式(product 直置き)からの移行: 抽出済みルートモーションを root トラックへ戻す。
	const ImportedAnimClipData original{ MakeClip(10) };
	AnimClipData cooked{};
	CookAnimClip(original, AnimClipCookOptions{ .extractRootMotion = true }, cooked);
	const ImportedAnimClipData migrated{ ImportedAnimClipFromCooked(cooked) };
	EXPECT_EQ(migrated.rootJoint, 0u);
	EXPECT_EQ(migrated.frameCount, original.frameCount);
	ASSERT_EQ(migrated.translations.size(), original.translations.size());
	for (size_t i = 0; i < original.translations.size(); ++i)
	{
		EXPECT_NEAR(migrated.translations[i], original.translations[i], 1e-5f);
	}
	for (size_t i = 0; i < original.rotations.size(); ++i)
	{
		EXPECT_NEAR(migrated.rotations[i], original.rotations[i], 1e-5f);
	}
	// 移行後を再 cook すると同じ product になる(移行が情報を落とさない)。
	AnimClipData recooked{};
	CookAnimClip(migrated, AnimClipCookOptions{ .extractRootMotion = true }, recooked);
	ASSERT_EQ(recooked.rootMotion.size(), cooked.rootMotion.size());
	for (size_t f = 0; f < cooked.rootMotion.size(); ++f)
	{
		EXPECT_NEAR(recooked.rootMotion[f].translationX, cooked.rootMotion[f].translationX, 1e-5f);
	}
}

TEST(ImportedAnimationCodecTest, ReadsBulkFromSourceAssetFile)
{
	// source .znasset(payload は C# ZTFS 相当のダミー・bulk[0] = ZANA)から cook 入力を読む。
	const ImportedAnimClipData clip{ MakeClip(3) };
	const std::vector<std::byte> blob{ BuildImportedAnimClip(clip) };
	const zen::test::TempDirectory scratch{ "ZenImportedAnimationTest_source" };
	const std::filesystem::path file{
		scratch / "ZenImportedAnimationTest_source.znasset" };
	AssetFileHeader header{};
	header.assetGuid = Guid::Generate();
	header.assetTypeId = AssetTypeIds::kAnimClip;
	const std::byte payload[4]{ std::byte{ 'Z' }, std::byte{ 'T' }, std::byte{ 'F' }, std::byte{ 'S' } };
	const Span<const std::byte> bulks[1]{ { blob.data(), blob.size() } };
	ASSERT_TRUE(SaveAssetFile(file.u8string().c_str(), header,
		Span<const std::byte>{ payload, 4 }, Span<const Span<const std::byte>>{ bulks, 1 }));
	ImportedAnimClipData back{};
	EXPECT_TRUE(ReadImportedAnimClipFromAsset(file.u8string().c_str(), back));
	EXPECT_EQ(back.frameCount, 3u);
	SkeletonData wrongType{};
	EXPECT_FALSE(ReadImportedSkeletonFromAsset(file.u8string().c_str(), wrongType)); // 型不一致
	std::filesystem::remove(file);
}
