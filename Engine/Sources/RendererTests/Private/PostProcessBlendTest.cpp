#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderer/PostProcess/TonemapParams.h>
#include <gtest/gtest.h>

// ポストプロセス設定の合成(`override_<項目名>` + BlendOverridden)の検証。
// - 補間ヘルパの意味(線形 / 段差 / 逆数空間)
// - src のフラグが立っている項目だけが動き、フラグなしの項目(品質・カメラ光学)と dst 側のフラグは変わらないこと
namespace zen::test
{
	TEST(PostProcessBlend, Helpers)
	{
		EXPECT_FLOAT_EQ(pp::BlendLinear(1.0f, 3.0f, 0.0f), 1.0f);
		EXPECT_FLOAT_EQ(pp::BlendLinear(1.0f, 3.0f, 0.5f), 2.0f);
		EXPECT_FLOAT_EQ(pp::BlendLinear(1.0f, 3.0f, 1.0f), 3.0f);

		// 段差: 0.5 ちょうどで target。
		EXPECT_EQ(pp::BlendStep(1, 2, 0.49f), 1);
		EXPECT_EQ(pp::BlendStep(1, 2, 0.5f), 2);
		EXPECT_TRUE(pp::BlendStep(false, true, 1.0f));

		// 逆数空間: 1m と 3m の中点は 1.5m(線形なら 2m)。端点は厳密に一致する。
		EXPECT_FLOAT_EQ(pp::BlendReciprocal(1.0f, 3.0f, 0.5f), 1.5f);
		EXPECT_FLOAT_EQ(pp::BlendReciprocal(1.0f, 3.0f, 0.0f), 1.0f);
		EXPECT_FLOAT_EQ(pp::BlendReciprocal(1.0f, 3.0f, 1.0f), 3.0f);
		// 正でない入力は逆数が取れないので target を返す(NaN / Inf を作らない)。
		EXPECT_FLOAT_EQ(pp::BlendReciprocal(0.0f, 3.0f, 0.5f), 3.0f);
	}

	TEST(PostProcessBlend, DepthOfFieldBlendsOnlyOverriddenFields)
	{
		DepthOfFieldParams src{};
		src.amount = 1.0f;
		src.focusDistance = 3.0f;
		src.fStop = 8.0f;
		src.bladeCount = 9;
		src.focalLengthMm = 200.0f; // フラグなし(カメラ光学)
		src.maxCocPixels = 99.0f;   // フラグなし(品質)

		DepthOfFieldParams dst{};
		dst.focusDistance = 1.0f;
		const DepthOfFieldParams before{ dst };

		// フラグなし: 何も変わらない(中立値 amount 0 のまま = 積まない)。
		DepthOfFieldParams::BlendOverridden(dst, src, 1.0f);
		EXPECT_FLOAT_EQ(dst.amount, 0.0f);
		EXPECT_FALSE(dst.IsActive());
		EXPECT_FLOAT_EQ(dst.focusDistance, before.focusDistance);
		EXPECT_FLOAT_EQ(dst.fStop, before.fStop);

		// 合焦距離だけ: diopter 空間の中点 = 1.5m。
		src.override_focusDistance = true;
		DepthOfFieldParams::BlendOverridden(dst, src, 0.5f);
		EXPECT_FLOAT_EQ(dst.focusDistance, 1.5f);
		EXPECT_FLOAT_EQ(dst.fStop, before.fStop);
		EXPECT_FLOAT_EQ(dst.amount, 0.0f);

		// amount は連続(Volume の縁で効果が滑らかに立ち上がる)。bladeCount は段差(0.49 では変わらず、0.5 で切り替わる)。
		src.override_amount = true;
		src.override_bladeCount = true;
		DepthOfFieldParams::BlendOverridden(dst, src, 0.49f);
		EXPECT_FLOAT_EQ(dst.amount, 0.49f);
		EXPECT_TRUE(dst.IsActive());
		EXPECT_EQ(dst.bladeCount, before.bladeCount);
		DepthOfFieldParams::BlendOverridden(dst, src, 0.5f);
		EXPECT_FLOAT_EQ(dst.amount, 0.49f + (1.0f - 0.49f) * 0.5f);
		EXPECT_EQ(dst.bladeCount, 9u);

		// フラグなしの項目と dst 側のフラグは、どの合成でも変わらない。
		EXPECT_FLOAT_EQ(dst.focalLengthMm, before.focalLengthMm);
		EXPECT_FLOAT_EQ(dst.maxCocPixels, before.maxCocPixels);
		EXPECT_FALSE(dst.override_focusDistance);
		EXPECT_FALSE(dst.override_amount);
	}

	TEST(PostProcessBlend, MotionBlurAndExposure)
	{
		MotionBlurParams mbSrc{};
		mbSrc.override_shutterFraction = true;
		mbSrc.shutterFraction = 1.0f;
		mbSrc.sampleCount = 64; // フラグなし(品質)
		MotionBlurParams mbDst{};
		MotionBlurParams::BlendOverridden(mbDst, mbSrc, 0.5f);
		EXPECT_FLOAT_EQ(mbDst.shutterFraction, 0.75f); // 既定 0.5 と 1.0 の中点
		EXPECT_EQ(mbDst.sampleCount, MotionBlurParams{}.sampleCount);
		EXPECT_FLOAT_EQ(mbDst.amount, 0.0f); // override_amount は立てていない = 中立(積まない)のまま
		EXPECT_FALSE(mbDst.IsActive());

		ExposureParams exSrc{ .mode = ExposureMode::Manual, .manualEV100 = 10.0f };
		exSrc.override_manualEV100 = true;
		ExposureParams exDst{};
		ExposureParams::BlendOverridden(exDst, exSrc, 0.5f);
		EXPECT_FLOAT_EQ(exDst.manualEV100, 13.0f);  // EV のまま線形(16 と 10 の中点)
		EXPECT_EQ(exDst.mode, ExposureMode::Auto);  // mode はフラグなし → そのまま
		exSrc.override_mode = true;
		ExposureParams::BlendOverridden(exDst, exSrc, 1.0f);
		EXPECT_EQ(exDst.mode, ExposureMode::Manual);
	}

	// トーンマップの演算子: フラグが立っている時だけ上書きし、離散なので重み 0.5 で切り替わる。壊れた値は既定(ACES 2.0)に直る。
	TEST(PostProcessBlend, TonemapOperatorStepsOnlyWhenOverridden)
	{
		TonemapParams base{};
		EXPECT_EQ(base.tonemapOperator, TonemapOperator::Aces2);

		TonemapParams layer{};
		layer.tonemapOperator = TonemapOperator::Gt;
		TonemapParams::BlendOverridden(base, layer, 1.0f);
		EXPECT_EQ(base.tonemapOperator, TonemapOperator::Aces2) << "フラグなしの項目は上書きしない";

		layer.override_tonemapOperator = true;
		TonemapParams::BlendOverridden(base, layer, 0.4f);
		EXPECT_EQ(base.tonemapOperator, TonemapOperator::Aces2);
		TonemapParams::BlendOverridden(base, layer, 0.6f);
		EXPECT_EQ(base.tonemapOperator, TonemapOperator::Gt);

		TonemapParams broken{};
		broken.override_tonemapOperator = true;
		broken.tonemapOperator = static_cast<TonemapOperator>(200);
		EXPECT_EQ(broken.Sanitized().tonemapOperator, TonemapOperator::Aces2);
		TonemapParams::BlendOverridden(base, broken, 1.0f);
		EXPECT_EQ(base.tonemapOperator, TonemapOperator::Aces2) << "範囲外の値をそのまま描画へ渡さない";
	}

	TEST(PostProcessBlend, FlagsPackIntoOneByte)
	{
		// フラグは先頭の bool : 1 群 = 8 個まで 1 バイト。フラグを足してもサイズが増えていないこと
		// (値だけの合計 + 整列ぶん)を確認する。フラグの間に他の型を挟むと格納単位が分かれてここが落ちる。
		// 値: フラグ(1) + 1 バイトの値 + パディング + 4 バイトの値の合計。
		EXPECT_EQ(sizeof(DepthOfFieldParams), 48u); // flags(7 bit = 1B) + pad3 + 4B×11
		EXPECT_EQ(sizeof(MotionBlurParams), 20u);   // flags(2 bit = 1B) + pad3 + 4B×4
		EXPECT_EQ(sizeof(ExposureParams), 48u);     // flags(9 bit = 2B) + mode(u8) + pad1 + 4B×11
	}
}
