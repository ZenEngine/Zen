#include <ZnEngine/Curves/RuntimeCurve.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<CurveProduct>
#include <ZnAsset/ProductBlob.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>

#include <gtest/gtest.h>
#include <cmath>
#include <vector>

// 埋め込みカーブ(RuntimeFloatCurve / RuntimeVectorCurve / RuntimeLinearColorCurve。Docs/Design/CurveAsset.md §6):
// 埋め込みキーの評価・資産参照の優先・並びが壊れたキーでも安全・タグ付きシリアライズの往復。
namespace
{
	using namespace zen;

	RuntimeCurveKey Key(int64_t tick, float value, uint8_t interp = 1)
	{
		RuntimeCurveKey k{};
		k.tick = tick;
		k.value = value;
		k.interp = interp;
		return k;
	}

	/** 0 秒で 0、1 秒で endValue の直線の CurveFloat 資産(1000/1)。 */
	ResCurveFloat MakeAsset(float endValue)
	{
		CurveProductKey keys[2]{};
		keys[0].interp = 1;
		keys[1].tick = 1000;
		keys[1].value = endValue;
		keys[1].interp = 1;
		CurveProductChannel channel{};
		channel.keyCount = 2;
		ProductBlobBuilder<CurveProduct> builder{};
		builder.Root().rateNumerator = 1000;
		builder.Root().rateDenominator = 1;
		builder.Root().channels = builder.Append(Span<const CurveProductChannel>{ &channel, 1 });
		builder.Root().keys = builder.Append(Span<const CurveProductKey>{ keys, 2 });
		const std::vector<std::byte> bytes{ builder.Finish() };
		ResCurveFloat curve{};
		EXPECT_TRUE(curve.LoadFromBlob(ProductStorage::Copy(Span<const std::byte>{ bytes.data(), bytes.size() })));
		return curve;
	}

	BinaryReader MakeReader(const BinaryWriter& writer)
	{
		const Span<const std::byte> bytes{ writer.GetData() };
		return BinaryReader{ std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
	}
}

TEST(RuntimeCurveTest, EmbeddedKeysEvaluateInSeconds)
{
	RuntimeFloatCurve curve{};
	curve.channel.keys = { Key(0, 0.0f), Key(2000, 4.0f) };
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f), 1.0f);
	EXPECT_FLOAT_EQ(curve.Evaluate(5.0f), 4.0f); // Constant 外挿

	curve.channel.postExtrapolation = static_cast<uint8_t>(curves::Extrapolation::Cycle);
	EXPECT_FLOAT_EQ(curve.Evaluate(2.5f), 1.0f);

	RuntimeVectorCurve vec{};
	vec.x.keys = { Key(0, 0.0f), Key(1000, 1.0f) };
	vec.z.keys = { Key(0, 7.0f) };
	const Vector3f v{ vec.Evaluate(0.25f) };
	EXPECT_FLOAT_EQ(v.GetX(), 0.25f);
	EXPECT_FLOAT_EQ(v.GetY(), 0.0f);
	EXPECT_FLOAT_EQ(v.GetZ(), 7.0f);

	RuntimeLinearColorCurve color{};
	color.r.keys = { Key(0, 1.0f) };
	color.a.keys = { Key(0, 0.0f), Key(1000, 1.0f) };
	const LinearColor c{ color.Evaluate(0.5f) };
	EXPECT_FLOAT_EQ(c.GetR(), 1.0f);
	EXPECT_FLOAT_EQ(c.GetA(), 0.5f);
}

TEST(RuntimeCurveTest, LoadedAssetWinsOverEmbeddedKeys)
{
	ResourceManager resources{};
	RuntimeFloatCurve curve{};
	curve.channel.keys = { Key(0, 100.0f) };
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f), 100.0f);
	curve.asset = resources.AddProcedural<ResCurveFloat>(MakeAsset(8.0f));
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f), 4.0f);
}

TEST(RuntimeCurveTest, ResourceManagerOverloadResolvesIdOnlyRefsAndFollowsReload)
{
	ResourceManager resources{};
	const Guid id{ 0xCAFE, 0x7 };
	{
		ResCurveFloat source{ MakeAsset(8.0f) };
		source.SetSourceGuid(id);
		(void)resources.AddProcedural<ResCurveFloat>(std::move(source));
	}

	// 読み込み経路と同じ「guid だけの未解決参照」。
	RuntimeFloatCurve curve{};
	curve.channel.keys = { Key(0, 100.0f) };
	curve.asset = TResourcePtr<ResCurveFloat>{ id };
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f), 100.0f);          // ポインタ未解決 → 埋め込み
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f, resources), 4.0f); // 毎回引く → 資産

	// 同じ guid の差し替え(再ロード相当)に追従する。
	{
		ResCurveFloat reloaded{ MakeAsset(2.0f) };
		reloaded.SetSourceGuid(id);
		(void)resources.AddProcedural<ResCurveFloat>(std::move(reloaded));
	}
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f, resources), 1.0f);

	// 未登録の guid は埋め込みへ落ちる。
	curve.asset = TResourcePtr<ResCurveFloat>{ Guid{ 0xDEAD, 0x1 } };
	EXPECT_FLOAT_EQ(curve.Evaluate(0.5f, resources), 100.0f);
}

TEST(RuntimeCurveTest, UnsortedKeysAreSafe)
{
	RuntimeFloatCurve curve{};
	curve.channel.keys = { Key(1000, 1.0f), Key(0, 0.0f), Key(1000, 3.0f) };
	for (float t = -1.0f; t <= 2.0f; t += 0.25f)
	{
		EXPECT_TRUE(std::isfinite(curve.Evaluate(t))) << "t=" << t;
	}
}

TEST(RuntimeCurveTest, TaggedRoundTripKeepsKeysAndSettings)
{
	RuntimeVectorCurve source{};
	source.rateNumerator = 60;
	source.y.preExtrapolation = 2;
	source.y.postExtrapolation = 4;
	RuntimeCurveKey weighted{ Key(30, 2.5f, 2) };
	weighted.tanOut = 1.5f;
	weighted.weightMode = curves::kWeightOut;
	weighted.tanOutWeight = 0.25f;
	weighted.tangentMode = 4;
	source.y.keys = { Key(0, 1.0f), weighted };

	BinaryWriter writer{};
	SaveTagged(writer, source);
	RuntimeVectorCurve loaded{};
	{
		BinaryReader reader{ MakeReader(writer) };
		ASSERT_TRUE(LoadTagged(reader, loaded));
	}
	EXPECT_EQ(loaded.rateNumerator, 60u);
	EXPECT_EQ(loaded.y.preExtrapolation, 2);
	EXPECT_EQ(loaded.y.postExtrapolation, 4);
	ASSERT_EQ(loaded.y.keys.Num(), 2u);
	const RuntimeCurveKey& k{ loaded.y.keys[1] };
	EXPECT_EQ(k.tick, 30);
	EXPECT_FLOAT_EQ(k.value, 2.5f);
	EXPECT_FLOAT_EQ(k.tanOut, 1.5f);
	EXPECT_EQ(k.interp, 2);
	EXPECT_EQ(k.weightMode, curves::kWeightOut);
	EXPECT_FLOAT_EQ(k.tanOutWeight, 0.25f);
	EXPECT_EQ(k.tangentMode, 4);
	EXPECT_TRUE(loaded.x.keys.IsEmpty());
}
