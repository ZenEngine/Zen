#include <ZnTerrainCook/FieldStack.h>
#include <cfloat>
#include <cstdint>
#include <vector>
#include <gtest/gtest.h>

// 地形 Field のスタック評価(Docs/Design/TerrainFields.md §3)。
namespace
{
	using namespace zen;
}

TEST(FieldStack, OverwriteIsLerpTowardTargetByStrength)
{
	EXPECT_EQ(ComposeTerrainFieldOverwrite(200, 0, 0), 200u);   // 強さ 0 = 下のまま
	EXPECT_EQ(ComposeTerrainFieldOverwrite(200, 0, 255), 0u);   // 強さ 100% = 目標
	EXPECT_EQ(ComposeTerrainFieldOverwrite(200, 50, 255), 50u);
	EXPECT_EQ(ComposeTerrainFieldOverwrite(0, 255, 128), 128u); // 半分
	EXPECT_EQ(ComposeTerrainFieldOverwrite(255, 255, 77), 255u);
	// Id は混ぜない(強さ ≥ 128 で置換)。
	EXPECT_EQ(ComposeTerrainFieldTexel(TerrainFieldKind::Id, 3, 9, 127), 3u);
	EXPECT_EQ(ComposeTerrainFieldTexel(TerrainFieldKind::Id, 3, 9, 128), 9u);
}

// 手で消した場所(目標 0・強さ 100%)は、下の生成結果が変わっても 0 のまま(差分 −0.8 のような「戻る」問題が無い)。
TEST(FieldStack, HandEraseSurvivesChangesBelow)
{
	constexpr uint32_t w{ 4 }, h{ 1 };
	const uint8_t target[w]{ 0, 0, 0, 0 };
	const uint8_t strength[w]{ 255, 128, 0, 255 };
	for (float slope : { 35.0f, 45.0f })
	{
		std::vector<uint8_t> field(w * h, 0);
		const std::vector<float> source(w * h, slope);
		TerrainFieldReferenceParams p{};
		p.inMin = 30.0f;
		p.inMax = 40.0f; // 30〜40° → 0〜1
		ComposeTerrainFieldReferenceRow(TerrainFieldKind::Weight, source.data(), p, w, h, TerrainWorldDataRect{}, field.data());
		const uint8_t generated{ field[2] };
		ComposeTerrainFieldPaintRow(TerrainFieldKind::Weight, target, strength, w, h, TerrainWorldDataRect{}, field.data());
		EXPECT_EQ(field[0], 0u) << slope;          // 消した所は生成が 0.5 → 1.0 に変わっても 0
		EXPECT_EQ(field[3], 0u) << slope;
		EXPECT_EQ(field[2], generated) << slope;   // 描いていない所 = 生成のまま
		EXPECT_EQ(field[1], ComposeTerrainFieldOverwrite(generated, 0, 128)) << slope; // 境界 = なじむ
	}
}

TEST(FieldStack, ReferenceRemapClampsAndInverts)
{
	TerrainFieldReferenceParams p{};
	p.inMin = 30.0f;
	p.inMax = 45.0f;
	EXPECT_EQ(EvaluateTerrainFieldReference(10.0f, p), 0u);
	EXPECT_EQ(EvaluateTerrainFieldReference(30.0f, p), 0u);
	EXPECT_EQ(EvaluateTerrainFieldReference(37.5f, p), 128u);
	EXPECT_EQ(EvaluateTerrainFieldReference(45.0f, p), 255u);
	EXPECT_EQ(EvaluateTerrainFieldReference(80.0f, p), 255u);
	p.outMin = 1.0f;
	p.outMax = 0.0f; // 反転
	EXPECT_EQ(EvaluateTerrainFieldReference(80.0f, p), 0u);
	TerrainFieldReferenceParams step{};
	step.inMin = step.inMax = 5.0f;
	EXPECT_EQ(EvaluateTerrainFieldReference(4.9f, step), 0u);
	EXPECT_EQ(EvaluateTerrainFieldReference(5.0f, step), 255u);
}

TEST(FieldStack, HolesKeepBelowAndRectMatchesFull)
{
	constexpr uint32_t w{ 16 }, h{ 12 };
	std::vector<float> source(w * h);
	std::vector<uint8_t> target(w * h), strength(w * h);
	for (uint32_t i = 0; i < w * h; ++i)
	{
		source[i] = static_cast<float>(i % 60);
		target[i] = static_cast<uint8_t>(i * 7);
		strength[i] = static_cast<uint8_t>(i * 13);
	}
	source[5] = FLT_MAX;
	TerrainFieldReferenceParams p{};
	p.inMin = 10.0f;
	p.inMax = 50.0f;
	std::vector<uint8_t> full(w * h, 42);
	ComposeTerrainFieldReferenceRow(TerrainFieldKind::Weight, source.data(), p, w, h, TerrainWorldDataRect{}, full.data());
	ComposeTerrainFieldPaintRow(TerrainFieldKind::Weight, target.data(), strength.data(), w, h, TerrainWorldDataRect{}, full.data());
	EXPECT_EQ(full[5], ComposeTerrainFieldOverwrite(42, target[5], strength[5])); // 穴 = 参照は下(42)のまま

	// 矩形ごとに評価して継ぎ合わせても全体と同じ。
	std::vector<uint8_t> tiled(w * h, 42);
	for (const TerrainWorldDataRect r : { TerrainWorldDataRect{ 0, 0, 7, 12 }, TerrainWorldDataRect{ 7, 0, 16, 5 }, TerrainWorldDataRect{ 7, 5, 16, 12 } })
	{
		ComposeTerrainFieldReferenceRow(TerrainFieldKind::Weight, source.data(), p, w, h, r, tiled.data());
		ComposeTerrainFieldPaintRow(TerrainFieldKind::Weight, target.data(), strength.data(), w, h, r, tiled.data());
	}
	EXPECT_EQ(tiled, full);
}
