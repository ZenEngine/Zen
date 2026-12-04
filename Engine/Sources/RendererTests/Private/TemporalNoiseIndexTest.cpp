#include <Pipeline/PipelineCommon.h>
#include <ZnRenderCore/RenderView.h>
#include <gtest/gtest.h>
#include <cstdint>

// ノイズの時間位相(SSAO / 肌 SSS の IGN)を回す条件の固定:
//  - 標準 TAA は常に回す。
//  - 外部アップスケーラ(External)は「このフレームで蓄積が走る」と view が言っているときだけ回す
//    (初期化に失敗した provider はジッタも蓄積も止める = 回すと毎フレームちらつく)。
//  - Off / FXAA は固定(静的なディザ)。
// 以前は Taa のときだけ回していたので、External(XeSS)構成では位相が 0 に固定され、ノイズが時間方向に収束しなかった。
namespace zen::test
{
	TEST(TemporalNoiseIndex, TaaRotatesRegardlessOfAccumulationFlag)
	{
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::Taa, false, 5), 5u);
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::Taa, true, 5), 5u);
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::Taa, true, 64 + 3), 3u) << "64 フレーム周期";
	}

	TEST(TemporalNoiseIndex, ExternalRotatesOnlyWhileAccumulating)
	{
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::External, true, 7), 7u) << "アップスケーラが蓄積するフレームは位相を回す";
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::External, false, 7), 0u) << "provider が止まっている(初期化失敗など)なら固定";
	}

	TEST(TemporalNoiseIndex, OffAndFxaaStayFixed)
	{
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::Off, true, 9), 0u);
		EXPECT_EQ(TemporalNoiseIndexFor(AaMode::Fxaa, true, 9), 0u);
	}

	TEST(TemporalNoiseIndex, RenderViewAccumulationFlagDefaultsToFalse)
	{
		RenderView view{};
		EXPECT_FALSE(view.IsTemporalAccumulationActive()) << "ジッタ注入側が明示的に立てるまで false";
		view.SetTemporalAccumulationActive(true);
		EXPECT_TRUE(view.IsTemporalAccumulationActive());
	}
}
