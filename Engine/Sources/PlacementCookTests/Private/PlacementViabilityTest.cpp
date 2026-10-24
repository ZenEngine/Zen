#include "TestWorld.h"
#include <ZnPlacementCook/PlacementViability.h>
#include <gtest/gtest.h>

// viability 式の決定実装(§5.3)。プリセット(傾斜 × 高度 × 密度)と各命令の意味。
namespace
{
	using namespace zen;
	using namespace zen::test;

	PlacementInstr I(PlacementOpCode op, uint8_t dst = 0, uint8_t a = 0, uint8_t b = 0, uint8_t c = 0)
	{
		PlacementInstr i{};
		i.op = op;
		i.dst = dst;
		i.a = a;
		i.b = b;
		i.c = c;
		return i;
	}
}

TEST(PlacementViability, EmptyProgramIsOneAndInvalidIsZero)
{
	PlacementViabilityProgram p{};
	PlacementViabilityContext ctx{};
	EXPECT_EQ(EvaluatePlacementViability(p, ctx), 65535u);
	EXPECT_TRUE(ValidatePlacementViabilityProgram(p));
	PlacementInstr bad{ I(PlacementOpCode::Const, 20) };
	p.instrs.push_back(bad);
	EXPECT_FALSE(ValidatePlacementViabilityProgram(p));
	EXPECT_EQ(EvaluatePlacementViability(p, ctx), 0u);
	// Output 無し = 0
	PlacementViabilityProgram noOut{};
	noOut.instrs.push_back(I(PlacementOpCode::Const, 0));
	EXPECT_FALSE(ValidatePlacementViabilityProgram(noOut));
	EXPECT_EQ(EvaluatePlacementViability(noOut, ctx), 0u);
}

TEST(PlacementViability, ArithmeticOps)
{
	PlacementViabilityProgram p{};
	PlacementInstr c0{ I(PlacementOpCode::Const, 0) };
	c0.p0 = F(0.25f);
	PlacementInstr c1{ I(PlacementOpCode::Const, 1) };
	c1.p0 = F(0.5f);
	p.instrs.push_back(c0);
	p.instrs.push_back(c1);
	p.instrs.push_back(I(PlacementOpCode::Add, 2, 0, 1)); // 0.75
	p.instrs.push_back(I(PlacementOpCode::Mul, 3, 2, 1)); // 0.375
	p.instrs.push_back(I(PlacementOpCode::Max, 4, 3, 0)); // 0.375
	p.instrs.push_back(I(PlacementOpCode::Min, 5, 4, 1)); // 0.375
	p.instrs.push_back(I(PlacementOpCode::Invert, 6, 5));  // 0.625
	PlacementInstr remap{ I(PlacementOpCode::Remap, 7, 6) }; // [0.5, 1] → [0, 1] = 0.25
	remap.p0 = F(0.5f);
	remap.p1 = F(1.0f);
	remap.p2 = 0;
	remap.p3 = kFixedOne;
	p.instrs.push_back(remap);
	p.instrs.push_back(I(PlacementOpCode::Lerp, 8, 0, 1, 7)); // lerp(0.25, 0.5, 0.25) = 0.3125
	PlacementInstr thr{ I(PlacementOpCode::Threshold, 9, 8) };
	thr.p0 = F(0.3f);
	p.instrs.push_back(thr); // 1
	p.instrs.push_back(I(PlacementOpCode::Mul, 10, 9, 8)); // 0.3125
	p.instrs.push_back(I(PlacementOpCode::Output, 0, 10));
	EXPECT_TRUE(ValidatePlacementViabilityProgram(p));
	PlacementViabilityContext ctx{};
	EXPECT_NEAR(static_cast<float>(EvaluatePlacementViability(p, ctx)) / 65535.0f, 0.3125f, 1e-4f);
}

TEST(PlacementViability, RangeCurveNoiseAndInputs)
{
	PlacementViabilityProgram p{};
	PlacementInstr c0{ I(PlacementOpCode::Const, 0) };
	c0.p0 = F(12.0f);
	p.instrs.push_back(c0);
	PlacementInstr range{ I(PlacementOpCode::Range, 1, 0) }; // [0, 10] + 4 幅 → 12 は半分
	range.p0 = 0;
	range.p1 = F(10.0f);
	range.p2 = F(4.0f);
	p.instrs.push_back(range);
	p.instrs.push_back(I(PlacementOpCode::Output, 0, 1));
	PlacementViabilityContext ctx{};
	EXPECT_NEAR(static_cast<float>(EvaluatePlacementViability(p, ctx)) / 65535.0f, 0.5f, 1e-3f);
	// Curve: (0,0) (10,1) (20,0) を x=5 で 0.5、x=15 で 0.5
	PlacementViabilityProgram cp{};
	cp.curvePoints = { 0, 0, F(10.0f), kFixedOne, F(20.0f), 0 };
	PlacementInstr cx{ I(PlacementOpCode::Const, 0) };
	cx.p0 = F(15.0f);
	cp.instrs.push_back(cx);
	PlacementInstr curve{ I(PlacementOpCode::Curve, 1, 0) };
	curve.p0 = 0;
	curve.p1 = 3;
	cp.instrs.push_back(curve);
	cp.instrs.push_back(I(PlacementOpCode::Output, 0, 1));
	EXPECT_TRUE(ValidatePlacementViabilityProgram(cp));
	EXPECT_NEAR(static_cast<float>(EvaluatePlacementViability(cp, ctx)) / 65535.0f, 0.5f, 1e-3f);
	curve.p1 = 4; // 範囲外
	cp.instrs[1] = curve;
	EXPECT_FALSE(ValidatePlacementViabilityProgram(cp));
	// ParentDistance / BiomeWeight / Noise
	PlacementViabilityProgram ip{};
	ip.instrs.push_back(I(PlacementOpCode::ParentDistance, 0));
	ip.instrs.push_back(I(PlacementOpCode::BiomeWeight, 1));
	ip.instrs.push_back(I(PlacementOpCode::Mul, 2, 0, 1));
	ip.instrs.push_back(I(PlacementOpCode::Output, 0, 2));
	ctx.parentDistance = F(0.5f);
	ctx.biomeWeight = F(0.5f);
	EXPECT_NEAR(static_cast<float>(EvaluatePlacementViability(ip, ctx)) / 65535.0f, 0.25f, 1e-3f);
	PlacementViabilityProgram np{};
	PlacementInstr noise{ I(PlacementOpCode::Noise, 0) };
	noise.p0 = F(0.1f);
	noise.p1 = 3;
	np.instrs.push_back(noise);
	np.instrs.push_back(I(PlacementOpCode::Output, 0, 0));
	ctx.x = F(37.0f);
	ctx.z = F(11.0f);
	ctx.noiseSeed = 1;
	const uint16_t n1{ EvaluatePlacementViability(np, ctx) };
	ctx.noiseSeed = 2;
	const uint16_t n2{ EvaluatePlacementViability(np, ctx) };
	EXPECT_NE(n1, n2);
	EXPECT_NE(HashPlacementViabilityProgram(np), HashPlacementViabilityProgram(ip));
}

TEST(PlacementViability, PresetSlopeHeightDensityOnSyntheticTerrain)
{
	TestWorld world{};
	// 左半分は平ら(高さ 20)、右半分は急斜面
	world.Build(2, 1, [](float x, float) { return x < 128.0f ? 20.0f : 20.0f + (x - 128.0f) * 1.5f; });
	world.SetPaint0([](float, float z) { return z < 64.0f ? 255 : 0; });
	PlacementPresetParams params{};
	params.slopeMaxDeg = F(35.0f);
	params.slopeFalloffDeg = F(5.0f);
	params.heightMin = F(10.0f);
	params.heightMax = F(30.0f);
	params.heightFalloff = F(2.0f);
	params.densityLayer = PlacementWorldDataLayer::Paint0;
	const PlacementViabilityProgram p{ BuildPresetPlacementViability(params) };
	EXPECT_TRUE(ValidatePlacementViabilityProgram(p));
	PlacementViabilityContext ctx{};
	ctx.worldData = &world.view;
	ctx.x = F(40.0f);
	ctx.z = F(20.0f); // 平ら・高さ 20・密度 255
	EXPECT_EQ(EvaluatePlacementViability(p, ctx), 65535u);
	ctx.z = F(100.0f); // 密度 0
	EXPECT_EQ(EvaluatePlacementViability(p, ctx), 0u);
	ctx.x = F(200.0f);
	ctx.z = F(20.0f); // 傾斜 56° → 0、高さも範囲外
	EXPECT_EQ(EvaluatePlacementViability(p, ctx), 0u);
	// 密度層なし版
	params.densityLayer = PlacementWorldDataLayer::Count;
	const PlacementViabilityProgram p2{ BuildPresetPlacementViability(params) };
	ctx.x = F(40.0f);
	ctx.z = F(100.0f);
	EXPECT_EQ(EvaluatePlacementViability(p2, ctx), 65535u);
}
