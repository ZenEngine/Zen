#include <ZnEngine/Assets/ResCurve.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/EngineResourceTypes.h> // RegisterEngineResourceTypes(factory 登録)
#include <ZnEngine/Curves/CurveEvaluation.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<CurveProduct>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>

#include <gtest/gtest.h>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <limits>
#include <optional>
#include <string>
#include <vector>
#include <ZenTesting/RepositoryPaths.h>

// カーブ資産(Docs/Design/CurveAsset.md): 評価器(ZnEngine/Curves/CurveEvaluation.h)と ResCurve* のロード検証。
// 評価の参照実装は C#(ZenEditor.Controls/Curves/CookedFloatCurve)。言語境界の一致は
// CurveProductGolden* が C# 側テスト(ZenEditor.Tests/CurveAssetTests.cs)と同じ blob・同じ期待値で確かめる。
namespace
{
	using namespace zen;
	using curves::Extrapolation;
	using curves::Interpolation;

	constexpr curves::Rate kRate1000{ .numerator = 1000, .denominator = 1 };

	CurveProductKey Key(int64_t tick, float value, Interpolation interp = Interpolation::Linear, float tanIn = 0.0f, float tanOut = 0.0f)
	{
		CurveProductKey k{};
		k.tick = tick;
		k.value = value;
		k.tanIn = tanIn;
		k.tanOut = tanOut;
		k.interp = static_cast<uint8_t>(interp);
		return k;
	}

	float Eval(const std::vector<CurveProductKey>& keys, double tick, Extrapolation pre = Extrapolation::Constant,
		Extrapolation post = Extrapolation::Constant, curves::Rate rate = kRate1000)
	{
		return curves::Evaluate(Span<const CurveProductKey>{ keys.data(), keys.size() }, pre, post, rate, tick);
	}

	struct ChannelDesc final
	{
		std::vector<CurveProductKey> keys;
		Extrapolation pre{ Extrapolation::Constant };
		Extrapolation post{ Extrapolation::Constant };
	};

	/** 合成 blob(C# writer と同じ ZPRB 形)。 */
	ProductStorage BuildBlob(std::initializer_list<ChannelDesc> channels, uint32_t rateNum = 1000, uint32_t rateDen = 1)
	{
		std::vector<CurveProductChannel> outChannels{};
		std::vector<CurveProductKey> outKeys{};
		for (const ChannelDesc& c : channels)
		{
			CurveProductChannel ch{};
			ch.keyStart = static_cast<uint32_t>(outKeys.size());
			ch.keyCount = static_cast<uint32_t>(c.keys.size());
			ch.preExtrapolation = static_cast<uint8_t>(c.pre);
			ch.postExtrapolation = static_cast<uint8_t>(c.post);
			outChannels.push_back(ch);
			outKeys.insert(outKeys.end(), c.keys.begin(), c.keys.end());
		}
		ProductBlobBuilder<CurveProduct> builder{};
		builder.Root().rateNumerator = rateNum;
		builder.Root().rateDenominator = rateDen;
		builder.Root().channels = builder.Append(Span<const CurveProductChannel>{ outChannels.data(), outChannels.size() });
		builder.Root().keys = builder.Append(Span<const CurveProductKey>{ outKeys.data(), outKeys.size() });
		const std::vector<std::byte> bytes{ builder.Finish() };
		return ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
	}
}

// ---- 評価器 ----

TEST(CurveEvaluationTest, EmptyAndSingleKey)
{
	EXPECT_EQ(Eval({}, 123.0), 0.0f);
	EXPECT_EQ(Eval({ Key(10, 4.0f) }, -1000.0, Extrapolation::Linear, Extrapolation::Cycle), 4.0f);
}

TEST(CurveEvaluationTest, ConstantAndLinearSegments)
{
	const std::vector<CurveProductKey> keys{ Key(0, 0.0f, Interpolation::Constant), Key(100, 2.0f, Interpolation::Linear), Key(200, 4.0f) };
	EXPECT_EQ(Eval(keys, 0.0), 0.0f);
	EXPECT_EQ(Eval(keys, 99.9), 0.0f); // Constant = 左キーの値を保持
	EXPECT_EQ(Eval(keys, 100.0), 2.0f);
	EXPECT_FLOAT_EQ(Eval(keys, 150.0), 3.0f);
	EXPECT_EQ(Eval(keys, 200.0), 4.0f);
}

TEST(CurveEvaluationTest, CubicHermiteMatchesClosedForm)
{
	// 区間 1 秒(1000 tick)、傾き 2 / -1(値/秒)。u=0.5 の Hermite = 0.5 v0 + 0.125 m0 + 0.5 v1 - 0.125 m1。
	const std::vector<CurveProductKey> keys{ Key(0, 0.0f, Interpolation::Cubic, 0.0f, 2.0f), Key(1000, 1.0f, Interpolation::Cubic, -1.0f, 0.0f) };
	EXPECT_NEAR(Eval(keys, 500.0), 0.5 + 0.125 * 2.0 - 0.125 * -1.0, 1e-6);
	EXPECT_EQ(Eval(keys, 0.0), 0.0f);
	EXPECT_EQ(Eval(keys, 1000.0), 1.0f);

	// 傾きは「値/秒」なので、レートを変えても(同じ秒位置なら)同じ値になる。
	const std::vector<CurveProductKey> keys30{ Key(0, 0.0f, Interpolation::Cubic, 0.0f, 2.0f), Key(30, 1.0f, Interpolation::Cubic, -1.0f, 0.0f) };
	EXPECT_NEAR(Eval(keys30, 15.0, Extrapolation::Constant, Extrapolation::Constant, curves::Rate{ .numerator = 30, .denominator = 1 }),
		Eval(keys, 500.0), 1e-6);
}

TEST(CurveEvaluationTest, ConstantAndLinearExtrapolation)
{
	const std::vector<CurveProductKey> keys{ Key(0, 1.0f, Interpolation::Linear, 0.5f, 0.5f), Key(1000, 2.0f, Interpolation::Linear, 3.0f, 3.0f) };
	EXPECT_EQ(Eval(keys, -500.0), 1.0f);
	EXPECT_EQ(Eval(keys, 5000.0), 2.0f);
	// Linear = 端のキーの傾き(値/秒)で延長。
	EXPECT_FLOAT_EQ(Eval(keys, -2000.0, Extrapolation::Linear, Extrapolation::Linear), 1.0f - 0.5f * 2.0f);
	EXPECT_FLOAT_EQ(Eval(keys, 3000.0, Extrapolation::Linear, Extrapolation::Linear), 2.0f + 3.0f * 2.0f);
}

TEST(CurveEvaluationTest, CycleOffsetAndOscillate)
{
	const std::vector<CurveProductKey> keys{ Key(0, 0.0f), Key(100, 1.0f) };
	EXPECT_FLOAT_EQ(Eval(keys, 250.0, Extrapolation::Cycle, Extrapolation::Cycle), 0.5f);
	EXPECT_FLOAT_EQ(Eval(keys, -25.0, Extrapolation::Cycle, Extrapolation::Cycle), 0.75f);
	EXPECT_FLOAT_EQ(Eval(keys, 250.0, Extrapolation::Constant, Extrapolation::CycleWithOffset), 2.5f);
	EXPECT_FLOAT_EQ(Eval(keys, -25.0, Extrapolation::CycleWithOffset, Extrapolation::Constant), -0.25f);
	EXPECT_FLOAT_EQ(Eval(keys, 125.0, Extrapolation::Constant, Extrapolation::Oscillate), 0.75f); // 折り返し
	EXPECT_FLOAT_EQ(Eval(keys, 225.0, Extrapolation::Constant, Extrapolation::Oscillate), 0.25f);
	EXPECT_FLOAT_EQ(Eval(keys, -40.0, Extrapolation::Oscillate, Extrapolation::Constant), 0.4f);
}

namespace
{
	CurveProductKey Weighted(CurveProductKey key, uint8_t mode, float inWeight, float outWeight)
	{
		key.weightMode = mode;
		key.tanInWeight = inWeight;
		key.tanOutWeight = outWeight;
		return key;
	}

	/** 重みの欄を持たないキー型(Sequence のキーと同じ形)。評価器は常に重み無しで扱う。 */
	struct PlainKey final
	{
		int64_t tick{ 0 };
		float value{ 0.0f };
		float tanIn{ 0.0f };
		float tanOut{ 0.0f };
		uint8_t interp{ 2 };
	};
}

TEST(CurveEvaluationTest, WeightedThirdOfSegmentEqualsHermite)
{
	// ハンドル長 = 区間長 / 3 は重み無しと同じ曲線(形の連続性: 重みを入れただけでは曲線が変わらない)。
	const std::vector<CurveProductKey> plain{ Key(0, 0.0f, Interpolation::Cubic, 0.0f, 2.0f), Key(900, 1.0f, Interpolation::Cubic, -1.0f, 0.0f) };
	const std::vector<CurveProductKey> weighted{
		Weighted(plain[0], curves::kWeightOut, 0.0f, 0.3f), Weighted(plain[1], curves::kWeightIn, 0.3f, 0.0f) };
	for (double tick = 0.0; tick <= 900.0; tick += 37.5)
	{
		EXPECT_NEAR(Eval(weighted, tick), Eval(plain, tick), 1e-5) << "tick=" << tick;
	}
}

TEST(CurveEvaluationTest, WeightChangesShapeButKeepsEndpoints)
{
	const std::vector<CurveProductKey> plain{ Key(0, 0.0f, Interpolation::Cubic, 0.0f, 0.0f), Key(1000, 1.0f, Interpolation::Cubic, 0.0f, 0.0f) };
	// 出側を長く = 最初の値に長く留まる(フラットな肩が伸びる)。
	const std::vector<CurveProductKey> heavy{ Weighted(plain[0], curves::kWeightOut, 0.0f, 0.9f), plain[1] };
	EXPECT_EQ(Eval(heavy, 0.0), 0.0f);
	EXPECT_EQ(Eval(heavy, 1000.0), 1.0f);
	EXPECT_LT(Eval(heavy, 300.0), Eval(plain, 300.0));

	// 時間方向は単調(区間長を超える重みは頭打ち)= 時刻を進めると値が逆行しない単調データで確かめる。
	const std::vector<CurveProductKey> extreme{ Weighted(plain[0], curves::kWeightOut, 0.0f, 50.0f), Weighted(plain[1], curves::kWeightIn, 50.0f, 0.0f) };
	float prev{ -1.0f };
	for (double tick = 0.0; tick <= 1000.0; tick += 10.0)
	{
		const float v{ Eval(extreme, tick) };
		EXPECT_GE(v, prev) << "tick=" << tick;
		prev = v;
	}
}

TEST(CurveEvaluationTest, WeightsIgnoredOnNonCubicAndOnPlainKeyTypes)
{
	const std::vector<CurveProductKey> linear{ Weighted(Key(0, 0.0f, Interpolation::Linear), curves::kWeightOut, 0.0f, 0.9f), Key(1000, 1.0f) };
	EXPECT_FLOAT_EQ(Eval(linear, 250.0), 0.25f);

	const std::vector<PlainKey> plain{ PlainKey{ .tick = 0, .value = 0.0f, .tanOut = 2.0f }, PlainKey{ .tick = 1000, .value = 1.0f, .tanIn = -1.0f } };
	EXPECT_NEAR(curves::Evaluate(Span<const PlainKey>{ plain.data(), plain.size() }, Extrapolation::Constant, Extrapolation::Constant, kRate1000, 500.0),
		0.5 + 0.125 * 2.0 - 0.125 * -1.0, 1e-6);
}

// ---- ResCurve* ----

TEST(ResCurveTest, FloatLoadsAndEvaluatesInSeconds)
{
	ResCurveFloat curve{};
	ASSERT_TRUE(curve.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { Key(0, 0.0f), Key(2000, 4.0f) } } })));
	EXPECT_TRUE(curve.IsLoaded());
	EXPECT_EQ(curve.ChannelCount(), 1u);
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f), 1.0f);
	EXPECT_FLOAT_EQ(curve.Evaluate(10.0f), 4.0f);
	float t0{}, t1{};
	ASSERT_TRUE(curve.GetTimeRange(t0, t1));
	EXPECT_FLOAT_EQ(t0, 0.0f);
	EXPECT_FLOAT_EQ(t1, 2.0f);
}

TEST(ResCurveTest, VectorAndColorEvaluateIndependentChannels)
{
	ResCurveVector vec{};
	ASSERT_TRUE(vec.LoadFromBlob(BuildBlob({
		ChannelDesc{ .keys = { Key(0, 0.0f), Key(1000, 1.0f) } },
		ChannelDesc{ .keys = { Key(0, 5.0f) } },
		ChannelDesc{ .keys = {} },
	})));
	const Vector3f v{ vec.Evaluate(0.25f) };
	EXPECT_FLOAT_EQ(v.GetX(), 0.25f);
	EXPECT_FLOAT_EQ(v.GetY(), 5.0f);
	EXPECT_FLOAT_EQ(v.GetZ(), 0.0f);

	ResCurveLinearColor color{};
	ASSERT_TRUE(color.LoadFromBlob(BuildBlob({
		ChannelDesc{ .keys = { Key(0, 0.0f), Key(1000, 1.0f) } },
		ChannelDesc{ .keys = { Key(0, 1.0f), Key(1000, 0.0f) } },
		ChannelDesc{ .keys = { Key(0, 0.5f) } },
		ChannelDesc{ .keys = { Key(0, 1.0f) } },
	})));
	const LinearColor c{ color.Evaluate(0.5f) };
	EXPECT_FLOAT_EQ(c.GetR(), 0.5f);
	EXPECT_FLOAT_EQ(c.GetG(), 0.5f);
	EXPECT_FLOAT_EQ(c.GetB(), 0.5f);
	EXPECT_FLOAT_EQ(c.GetA(), 1.0f);
}

TEST(ResCurveTest, RejectsMalformedProducts)
{
	// チャンネル数が型と合わない(Float に 3 本)。
	ResCurveFloat wrongCount{};
	EXPECT_FALSE(wrongCount.LoadFromBlob(BuildBlob({ ChannelDesc{}, ChannelDesc{}, ChannelDesc{} })));
	EXPECT_FALSE(wrongCount.IsLoaded());
	EXPECT_EQ(wrongCount.Evaluate(1.0f), 0.0f);

	// tick が昇順でない。
	ResCurveFloat unsorted{};
	EXPECT_FALSE(unsorted.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { Key(100, 0.0f), Key(100, 1.0f) } } })));

	// 補間の値域外。
	ResCurveFloat badInterp{};
	CurveProductKey bad{ Key(0, 0.0f) };
	bad.interp = 7;
	EXPECT_FALSE(badInterp.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { bad, Key(10, 1.0f) } } })));

	// 重みの側フラグが値域外 / 重みが負 / 非有限。
	ResCurveFloat badWeightMode{};
	EXPECT_FALSE(badWeightMode.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { Weighted(Key(0, 0.0f), 4, 0.0f, 0.0f), Key(10, 1.0f) } } })));
	ResCurveFloat negativeWeight{};
	EXPECT_FALSE(negativeWeight.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { Weighted(Key(0, 0.0f), curves::kWeightOut, 0.0f, -0.1f), Key(10, 1.0f) } } })));
	ResCurveFloat nanWeight{};
	EXPECT_FALSE(nanWeight.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { Key(0, 0.0f), Weighted(Key(10, 1.0f), curves::kWeightIn, std::numeric_limits<float>::quiet_NaN(), 0.0f) } } })));

	// レート 0。
	ResCurveFloat zeroRate{};
	EXPECT_FALSE(zeroRate.LoadFromBlob(BuildBlob({ ChannelDesc{ .keys = { Key(0, 0.0f) } } }, 0, 1)));

	// 空 blob(version 不一致と同じ扱い)。
	ResCurveFloat empty{};
	EXPECT_FALSE(empty.LoadFromBlob(ProductStorage{}));
}

// ---- 言語境界の golden(C# ZenEditor.Tests/CurveAssetTests.cs の GoldenHex / GoldenSamples と同一) ----

namespace
{
	// 生成 CurveProductWriter の実出力: CurveFloat・1000/1、Cubic(傾き 0/2・出側に重み 0.3 秒)→ Linear → Constant の 3 キー、
	// pre = CycleWithOffset / post = Oscillate。割れたらレイアウト変更 = ProductVersion も変わっているはず。
	constexpr char kCurveGoldenHex[] =
		"505A5242C82D3E4F1800000098000000E803000001000000280000000100000038000000030000000000000003000000"
		"0304000000000000000000000000000000000000000000000000004002020000000000009A99993E9001000000000000"
		"0000803F000000BF00000000010000000000000000000000E8030000000000000000803E000000000000000000000000"
		"0000000000000000";

	ProductStorage FromHex(const char* hex)
	{
		const size_t length{ std::strlen(hex) };
		std::vector<std::byte> bytes{};
		bytes.reserve(length / 2);
		auto nibble = [](char c) -> uint8_t
		{
			return c >= 'A' ? static_cast<uint8_t>(c - 'A' + 10) : static_cast<uint8_t>(c - '0');
		};
		for (size_t i = 0; i + 1 < length; i += 2)
		{
			bytes.push_back(static_cast<std::byte>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
		}
		return ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() });
	}
}

TEST(CurveProductGoldenTest, CSharpBlobEvaluatesLikeReferenceEvaluator)
{
	ResCurveFloat curve{};
	ASSERT_TRUE(curve.LoadFromBlob(FromHex(kCurveGoldenHex))) << "C# writer の blob を開けない(レイアウト/版の不一致)";
	ASSERT_EQ(curve.Keys().size(), 3u);
	EXPECT_EQ(curve.Channels()[0].preExtrapolation, static_cast<uint8_t>(Extrapolation::CycleWithOffset));
	EXPECT_EQ(curve.Channels()[0].postExtrapolation, static_cast<uint8_t>(Extrapolation::Oscillate));
	EXPECT_EQ(curve.Keys()[0].weightMode, curves::kWeightOut);
	EXPECT_FLOAT_EQ(curve.Keys()[0].tanOutWeight, 0.3f);

	// 期待値 = C# CookedFloatCurve(参照実装)の評価結果。
	struct Sample final { float seconds; float value; };
	constexpr Sample kSamples[]{
		{ -0.3f, 0.375f }, { 0.1f, 0.22334747f }, { 0.25f, 0.7001986f }, { 0.7f, 0.625f },
		{ 1.0f, 0.25f }, { 1.3f, 0.625f }, { 2.2f, 0.51513886f },
	};
	for (const Sample& s : kSamples)
	{
		EXPECT_FLOAT_EQ(curve.Evaluate(s.seconds), s.value) << "t=" << s.seconds;
	}
}

// ---- cooked 実データ(Sandbox に cook 済みカーブがあれば) ----

namespace
{
	std::optional<std::filesystem::path> FindCookedCurve(AssetTypeId typeId)
	{
		const std::filesystem::path repository{ zen::test::RepositoryRoot() };
		if (repository.empty())
		{
			ADD_FAILURE() << "リポジトリのルート(AGENTS.md)をテスト exe の場所から見つけられない";
			return std::nullopt;
		}
		const std::filesystem::path root{ repository / L"Samples/Sandbox/Intermediate/Cooked" };
		std::error_code error{};
		if (!std::filesystem::is_directory(root, error))
		{
			return std::nullopt;
		}
		for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator{ root, error })
		{
			if (!entry.is_regular_file() || entry.path().extension() != L".znasset")
			{
				continue;
			}
			const std::u8string path{ entry.path().u8string() };
			const std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path.c_str()) };
			if (header && header->isProduct && header->assetTypeId == typeId)
			{
				return entry.path();
			}
		}
		return std::nullopt;
	}
}

TEST(ResCurveTest, LoadsSandboxCookedCurveFloat)
{
	const std::optional<std::filesystem::path> path{ FindCookedCurve(ResCurveFloat::kTypeId) };
	if (!path)
	{
		GTEST_SKIP() << "Sandbox に cooked CurveFloat が無い(zen cook で生成)";
	}
	ResourceManager resources{};
	RegisterEngineResourceTypes(resources);
	const std::u8string pathText{ path->u8string() };
	const ResourceId id{ resources.RegisterAssetFile(pathText.c_str()) };
	ASSERT_TRUE(id.value.IsValid());
	const TResourcePtr<ResCurveFloat> curve{ resources.LoadSync<ResCurveFloat>(id) };
	ASSERT_TRUE(curve) << "cooked product を開けない(ProductVersion 不一致=再 cook 対象)";
	EXPECT_EQ(curve->ChannelCount(), 1u);
}
