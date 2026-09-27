#include <ZnTerrainCook/TerrainPatch.h>
#include <cstdint>
#include <vector>
#include <gtest/gtest.h>

// 地形ボリュームの属性ペイント(ProceduralLandscape.md §13.15): 足跡の被覆率で u8 場を塗る純関数。
namespace
{
	using namespace zen;

	TerrainPatchDesc Ellipse(const float cx, const float cz, const float half, const uint8_t slot, const uint8_t value, const TerrainPatchBlend blend, const int32_t priority = 0)
	{
		TerrainPatchDesc p{};
		p.shape = TerrainPatchShape::Circle;
		p.centerX = cx;
		p.centerZ = cz;
		p.halfSizeX = half;
		p.halfSizeZ = half;
		p.falloff = 0.5f;
		p.paintSlot = slot;
		p.paintValue = value;
		p.paintBlend = blend;
		p.priority = priority;
		return p;
	}
}

TEST(TerrainPatchPaint, AlphaPaintsInsideWithFalloffAndLeavesOutside)
{
	constexpr uint32_t w{ 64 }, h{ 64 };
	std::vector<uint8_t> field(static_cast<size_t>(w) * h, 40);
	const TerrainPatchDesc patch{ Ellipse(32.0f, 32.0f, 16.0f, 0, 200, TerrainPatchBlend::Alpha) };
	RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ &patch, 1 }, 0, field.data());
	EXPECT_EQ(field[32 * w + 32], 200u);          // 中心 = 値そのもの
	EXPECT_EQ(field[32 * w + 36], 200u);          // 内側の平坦部(n = 0.25 ≤ 1 − falloff)
	const uint8_t edge{ field[32 * w + 44] };     // 減衰帯(n = 0.75)
	EXPECT_GT(edge, 40u);
	EXPECT_LT(edge, 200u);
	EXPECT_EQ(field[32 * w + 50], 40u);           // 外(n > 1)
	EXPECT_EQ(field[2 * w + 2], 40u);
	// 別スロットの要求は触らない。
	std::vector<uint8_t> other(static_cast<size_t>(w) * h, 7);
	RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ &patch, 1 }, 1, other.data());
	EXPECT_EQ(other[32 * w + 32], 7u);
}

TEST(TerrainPatchPaint, AdditiveMinMaxAndPriorityOrder)
{
	constexpr uint32_t w{ 32 }, h{ 32 };
	std::vector<uint8_t> field(static_cast<size_t>(w) * h, 100);
	{
		const TerrainPatchDesc add{ Ellipse(16.0f, 16.0f, 8.0f, 2, 50, TerrainPatchBlend::Additive) };
		RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ &add, 1 }, 2, field.data());
		EXPECT_EQ(field[16 * w + 16], 150u);
	}
	{
		const TerrainPatchDesc mx{ Ellipse(16.0f, 16.0f, 8.0f, 2, 120, TerrainPatchBlend::Max) };
		RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ &mx, 1 }, 2, field.data());
		EXPECT_EQ(field[16 * w + 16], 150u); // 120 < 150 = 上げるだけなので動かない
		const TerrainPatchDesc mn{ Ellipse(16.0f, 16.0f, 8.0f, 2, 30, TerrainPatchBlend::Min) };
		RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ &mn, 1 }, 2, field.data());
		EXPECT_EQ(field[16 * w + 16], 30u);
	}
	// priority: 低 → 高の順に塗る = 高いほうが後勝ち(Alpha)。
	std::vector<uint8_t> order(static_cast<size_t>(w) * h, 0);
	const TerrainPatchDesc patches[2]{
		Ellipse(16.0f, 16.0f, 8.0f, 0, 255, TerrainPatchBlend::Alpha, /*priority*/ 5),
		Ellipse(16.0f, 16.0f, 8.0f, 0, 10, TerrainPatchBlend::Alpha, /*priority*/ 1) };
	RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ patches, 2 }, 0, order.data());
	EXPECT_EQ(order[16 * w + 16], 255u);
	// 塗らないパッチ(paintSlot 無し)は何もしない。
	std::vector<uint8_t> untouched(static_cast<size_t>(w) * h, 9);
	TerrainPatchDesc none{ Ellipse(16.0f, 16.0f, 8.0f, 0, 255, TerrainPatchBlend::Alpha) };
	none.paintSlot = kTerrainPatchNoPaint;
	RasterizeTerrainPatchPaint(w, h, Span<const TerrainPatchDesc>{ &none, 1 }, 0, untouched.data());
	EXPECT_EQ(untouched[16 * w + 16], 9u);
}
