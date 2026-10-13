#include <cstdint>
#include <gtest/gtest.h>

#include "Shadow/ShadowClipmap.h"
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>

#include <algorithm>
#include <cmath>
#include <cstring>

// 世界固定のクリップマップの形(Docs/Design/ShadowCache.md §3・§4.5・§7.1)。純関数だけを CPU で検査する。
using namespace zen;

namespace
{
	struct Clip final
	{
		float x{ 0.0f };
		float y{ 0.0f };
		float z{ 0.0f };
	};

	Clip Project(const Matrix44f& m, const Vector3f& p)
	{
		float f[16];
		std::memcpy(f, &m, sizeof(f));
		const float v[4]{ p.GetX(), p.GetY(), p.GetZ(), 1.0f };
		float out[4]{};
		for (int32_t r = 0; r < 4; ++r)
		{
			for (int32_t c = 0; c < 4; ++c)
			{
				out[r] += f[c * 4 + r] * v[c];
			}
		}
		return Clip{ out[0], out[1], out[2] };
	}

	float Coverage(const Matrix44f& m, const Vector3f& p)
	{
		const Clip clip{ Project(m, p) };
		return (std::max)(std::fabs(clip.x), std::fabs(clip.y));
	}

	// 窓の画素(連続値)= (clip * (0.5, −0.5) + 0.5) × 解像度。
	void Pixel(const ShadowClipmapLayout& layout, const uint32_t level, const Vector3f& p, double& u, double& v)
	{
		const Clip clip{ Project(layout.levels[level].viewProj, p) };
		u = (static_cast<double>(clip.x) * 0.5 + 0.5) * layout.resolution;
		v = (-static_cast<double>(clip.y) * 0.5 + 0.5) * layout.resolution;
	}

	ShadowClipmapSettings DefaultSettings()
	{
		ShadowClipmapSettings settings{};
		settings.resolution = 2048;
		settings.distance = 60.0f;
		return settings;
	}

	const Vector3f kSun{ 0.3f, -0.8f, 0.2f };
}

// 段の寸法(§3.1): R_3 ≈ 69 m(既定 60 m)・テクセル 8.4 mm〜67 mm・段は 2 倍ずつ・選択の範囲 = 1 − 5/1024。
TEST(ShadowClipmap, LevelDimensionsFollowDesign)
{
	const ShadowClipmapSettings settings{ DefaultSettings() };
	const float outer{ ShadowClipmapOuterHalfWidth(settings) };
	EXPECT_NEAR(outer, 68.96f, 0.05f);
	const ShadowLightBasis basis{ MakeShadowLightBasis(kSun) };
	ASSERT_TRUE(basis.valid);
	const ShadowClipmapLayout layout{ FitShadowClipmap(basis, Vector3f{ 3.0f, 2.0f, -7.0f }, 0.0f, settings) };
	ASSERT_TRUE(layout.valid);
	EXPECT_EQ(layout.tileTexels, 128u);
	EXPECT_NEAR(layout.levels[0].texelWorldSize, 0.00842f, 0.00002f);
	for (uint32_t level = 1; level < kShadowClipmapLevels; ++level)
	{
		EXPECT_FLOAT_EQ(layout.levels[level].texelWorldSize, 2.0f * layout.levels[level - 1].texelWorldSize);
		EXPECT_FLOAT_EQ(layout.levels[level].halfWidth, 2.0f * layout.levels[level - 1].halfWidth);
	}
	EXPECT_FLOAT_EQ(layout.levels[0].selectLimit, 1.0f - 5.0f / 1024.0f);
	// 解像度が 2 冪でない・16 未満なら作らない(タイルとトーラスの前提)。
	ShadowClipmapSettings bad{ settings };
	bad.resolution = 1000;
	EXPECT_FALSE(FitShadowClipmap(basis, Vector3f{}, 0.0f, bad).valid);
}

// カメラから r.Shadow.Distance 以内の点は、カメラが窓のどこにいても最外の段の選択の範囲に入る。段 k の選択の範囲の縁の点は
// 段 k+1 の選択の範囲に入る(帯の昇格先が必ず被覆する)。§3.1・§4.5。
TEST(ShadowClipmap, DistanceIsCoveredAndLevelsNest)
{
	const ShadowClipmapSettings settings{ DefaultSettings() };
	const ShadowLightBasis basis{ MakeShadowLightBasis(kSun) };
	// カメラを 1 タイル(段 3 = 8.6 m)の中で動かす(中心のずれの最悪を含む)。
	for (int32_t step = 0; step < 16; ++step)
	{
		const float t{ static_cast<float>(step) / 16.0f };
		const Vector3f camera{ basis.right * (t * 8.6f + 0.37f) + basis.up * (-t * 8.6f - 1.3f) + basis.forward * 4.0f };
		const ShadowClipmapLayout layout{ FitShadowClipmap(basis, camera, Vector3f::Dot(basis.forward, camera), settings) };
		ASSERT_TRUE(layout.valid);
		// 光空間で ±distance の正方形の縁(チェビシェフ距離 = distance)。
		for (int32_t i = 0; i <= 32; ++i)
		{
			const float s{ -1.0f + 2.0f * static_cast<float>(i) / 32.0f };
			const Vector3f edges[4]{ camera + basis.right * (settings.distance) + basis.up * (s * settings.distance),
				camera - basis.right * (settings.distance) + basis.up * (s * settings.distance),
				camera + basis.up * (settings.distance) + basis.right * (s * settings.distance),
				camera - basis.up * (settings.distance) + basis.right * (s * settings.distance) };
			for (const Vector3f& p : edges)
			{
				EXPECT_LE(Coverage(layout.levels[3].viewProj, p), layout.levels[3].selectLimit) << "step " << step;
			}
		}
		// 入れ子: 段 k の選択の範囲の縁(clip = ±limit)の点は段 k+1 の選択の範囲に入る。
		for (uint32_t level = 0; level + 1 < kShadowClipmapLevels; ++level)
		{
			const ShadowClipmapLevel& inner{ layout.levels[level] };
			const double texel{ inner.texelWorldSize };
			const double centerX{ (static_cast<double>(inner.originX) + 1024.0) * texel };
			const double centerY{ -(static_cast<double>(inner.originY) + 1024.0) * texel };
			const float reach{ inner.selectLimit * inner.halfWidth };
			for (int32_t i = 0; i <= 16; ++i)
			{
				const float s{ -1.0f + 2.0f * static_cast<float>(i) / 16.0f };
				for (int32_t corner = 0; corner < 4; ++corner)
				{
					const float x{ corner == 0 ? reach : (corner == 1 ? -reach : s * reach) };
					const float y{ corner == 2 ? reach : (corner == 3 ? -reach : s * reach) };
					const Vector3f p{ basis.right * static_cast<float>(centerX + x) + basis.up * static_cast<float>(centerY + y)
						+ basis.forward * Vector3f::Dot(basis.forward, camera) };
					EXPECT_LE(Coverage(layout.levels[level + 1].viewProj, p), layout.levels[level + 1].selectLimit)
						<< "level " << level << " step " << step;
				}
			}
		}
		// カメラは各段の選択の範囲の中(中心からのずれ ≤ 1 タイル)。
		for (uint32_t level = 0; level < kShadowClipmapLevels; ++level)
		{
			EXPECT_LE(Coverage(layout.levels[level].viewProj, camera), 1.0f / 8.0f + 1e-4f) << "level " << level;
		}
	}
}

// 太陽を変えない限り、カメラを動かしても点の世界テクセルは変わらない: 窓の画素 = 世界テクセル − 窓の原点(§3.2)。
TEST(ShadowClipmap, WorldTexelIsIndependentOfWindow)
{
	const ShadowClipmapSettings settings{ DefaultSettings() };
	const ShadowLightBasis basis{ MakeShadowLightBasis(kSun) };
	const Vector3f p{ 12.3f, 1.7f, -4.9f };
	const ShadowClipmapLayout a{ FitShadowClipmap(basis, Vector3f{ 10.0f, 2.0f, -5.0f }, 0.0f, settings) };
	const ShadowClipmapLayout b{ FitShadowClipmap(basis, Vector3f{ 13.5f, 2.0f, -2.0f }, 0.0f, settings) };
	for (uint32_t level = 0; level < kShadowClipmapLevels; ++level)
	{
		EXPECT_EQ(a.levels[level].originX % static_cast<int32_t>(a.tileTexels), 0);
		EXPECT_EQ(a.levels[level].originY % static_cast<int32_t>(a.tileTexels), 0);
		double ua{}, va{}, ub{}, vb{};
		Pixel(a, level, p, ua, va);
		Pixel(b, level, p, ub, vb);
		// 世界テクセル = 原点 + 画素。窓が違っても同じ(丸めの差は 1/100 テクセル未満)。
		EXPECT_NEAR(a.levels[level].originX + ua, b.levels[level].originX + ub, 0.01) << "level " << level;
		EXPECT_NEAR(a.levels[level].originY + va, b.levels[level].originY + vb, 0.01) << "level " << level;
	}
	// 同じタイルの中で動いても窓(原点・行列)は同じ = キャッシュの深度とビット一致する。
	const ShadowClipmapLayout c{ FitShadowClipmap(basis, Vector3f{ 10.001f, 2.0f, -5.0f }, 0.0f, settings) };
	EXPECT_EQ(a.levels[0].originX, c.levels[0].originX);
	EXPECT_EQ(a.levels[0].originY, c.levels[0].originY);
	EXPECT_EQ(std::memcmp(&a.levels[0].viewProj, &c.levels[0].viewProj, sizeof(Matrix44f)), 0);
}

// 光の軸の深度: clip.z = (dot(forward, p) − depthNear) / (depthFar − depthNear)。置き直しは中心から depthRecenter を超えたら。
TEST(ShadowClipmap, DepthRangeAndRecenter)
{
	const ShadowClipmapSettings settings{ DefaultSettings() };
	const ShadowLightBasis basis{ MakeShadowLightBasis(kSun) };
	const ShadowClipmapLayout layout{ FitShadowClipmap(basis, Vector3f{}, 100.0f, settings) };
	EXPECT_FLOAT_EQ(layout.depthNear, 100.0f - settings.depthBack);
	EXPECT_FLOAT_EQ(layout.depthFar, 100.0f + settings.depthFront);
	const Vector3f p{ basis.forward * 150.0f + basis.right * 3.0f };
	const Clip clip{ Project(layout.levels[2].viewProj, p) };
	EXPECT_NEAR(clip.z, (150.0f - layout.depthNear) / (layout.depthFar - layout.depthNear), 1e-5f);
	EXPECT_TRUE(ShadowClipmapNeedsDepthRecenter(false, 0.0f, 0.0f, settings));
	EXPECT_FALSE(ShadowClipmapNeedsDepthRecenter(true, 100.0f, 100.0f + settings.depthRecenter, settings));
	EXPECT_TRUE(ShadowClipmapNeedsDepthRecenter(true, 100.0f, 100.0f + settings.depthRecenter + 0.5f, settings));
}

// AABB → タイル: 回転した太陽で、AABB の 8 隅の投影(+ 余白)が全部印したタイルに入る。窓の外は印さない。
TEST(ShadowClipmap, AabbMarksEveryCornerTile)
{
	const ShadowClipmapSettings settings{ DefaultSettings() };
	const ShadowLightBasis basis{ MakeShadowLightBasis(Vector3f{ -0.45f, -0.6f, 0.66f }) };
	const ShadowClipmapLayout layout{ FitShadowClipmap(basis, Vector3f{ 1.0f, 3.0f, 2.0f }, 0.0f, settings) };
	const float boxMin[3]{ 0.4f, 0.0f, 1.1f };
	const float boxMax[3]{ 2.9f, 4.5f, 1.9f };
	for (uint32_t level = 0; level < kShadowClipmapLevels; ++level)
	{
		ShadowClipmapTileMask mask{};
		MarkShadowClipmapAabb(mask, layout, level, boxMin, boxMax, 2.0f);
		EXPECT_TRUE(mask.Any());
		for (int32_t corner = 0; corner < 8; ++corner)
		{
			const Vector3f p{ (corner & 1) ? boxMax[0] : boxMin[0], (corner & 2) ? boxMax[1] : boxMin[1], (corner & 4) ? boxMax[2] : boxMin[2] };
			double u{}, v{};
			Pixel(layout, level, p, u, v);
			for (int32_t dy = -2; dy <= 2; dy += 4)
			{
				for (int32_t dx = -2; dx <= 2; dx += 4)
				{
					const double su{ u + dx };
					const double sv{ v + dy };
					if (su < 0.0 || sv < 0.0 || su >= layout.resolution || sv >= layout.resolution)
					{
						continue;
					}
					const uint32_t tile{ static_cast<uint32_t>(sv) / layout.tileTexels * kShadowClipmapTilesPerSide
						+ static_cast<uint32_t>(su) / layout.tileTexels };
					EXPECT_TRUE(mask.Test(tile)) << "level " << level << " corner " << corner;
				}
			}
		}
	}
	// 窓の外の箱は印さない。
	ShadowClipmapTileMask far{};
	const float farMin[3]{ 500.0f, 0.0f, 500.0f };
	const float farMax[3]{ 501.0f, 1.0f, 501.0f };
	MarkShadowClipmapAabb(far, layout, 3, farMin, farMax, 2.0f);
	EXPECT_FALSE(far.Any());
}

// スクロール: 1 タイル動けば 1 列(16 枚)、斜めなら 31 枚、窓の幅以上なら全部。トーラスのずれは負の原点でも [0, 解像度)。
TEST(ShadowClipmap, ScrollMarksEnteringTilesAndTorusWraps)
{
	ShadowClipmapLevel previous{};
	previous.texelWorldSize = 0.01f;
	previous.originX = -128 * 3;
	previous.originY = 128 * 5;
	ShadowClipmapLevel current{ previous };
	current.originX += 128;
	ShadowClipmapTileMask one{};
	MarkShadowClipmapScroll(one, previous, current, 128);
	EXPECT_EQ(one.Count(), 16u);
	for (uint32_t y = 0; y < kShadowClipmapTilesPerSide; ++y)
	{
		EXPECT_TRUE(one.Test(y * kShadowClipmapTilesPerSide + 15)) << "右端の列が入ってきた";
	}
	current.originY -= 128;
	ShadowClipmapTileMask diagonal{};
	MarkShadowClipmapScroll(diagonal, previous, current, 128);
	EXPECT_EQ(diagonal.Count(), 31u);
	current.originX += 128 * 16;
	ShadowClipmapTileMask all{};
	MarkShadowClipmapScroll(all, previous, current, 128);
	EXPECT_TRUE(all.All());
	ShadowClipmapTileMask none{};
	MarkShadowClipmapScroll(none, previous, previous, 128);
	EXPECT_FALSE(none.Any());

	EXPECT_EQ(ShadowClipmapPhysicalOffset(-1, 2048), 2047u);
	EXPECT_EQ(ShadowClipmapPhysicalOffset(-2048 * 3 - 5, 2048), 2043u);
	EXPECT_EQ(ShadowClipmapPhysicalOffset(4096 + 7, 2048), 7u);
}
