#include <cstdint>
#include <gtest/gtest.h>

#include "Shadow/ShadowCascadeFit.h"
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Vector4.h>

#include <cmath>
#include <cstring>

using namespace zen;

namespace
{
	// 原点上空から前方(-Z)を見下ろすカメラ + 斜め下向きライトの標準ケース。
	CascadeFitParams MakeCamera()
	{
		CascadeFitParams p{};
		p.cameraPosition = Vector3f{ 0.0f, 10.0f, 0.0f };
		p.cameraForward = Vector3f{ 0.0f, 0.0f, -1.0f };
		p.cameraRight = Vector3f{ 1.0f, 0.0f, 0.0f };
		p.cameraUp = Vector3f{ 0.0f, 1.0f, 0.0f };
		p.tanHalfFovX = 0.577f; // ~60° 水平
		p.tanHalfFovY = 0.577f;
		p.nearPlane = 0.1f;
		p.lightDirection = Vector3f{ 0.3f, -1.0f, 0.2f };
		return p;
	}

	bool AllFinite(const Matrix44f& m)
	{
		float f[16];
		std::memcpy(f, &m, sizeof(f));
		for (const float v : f)
		{
			if (!std::isfinite(v))
			{
				return false;
			}
		}
		return true;
	}
}

TEST(ShadowCascadeFit, ProducesFourCascades)
{
	const CascadeFitOutput out{ FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 0.1f, 60.0f) };
	EXPECT_EQ(out.count, 4u);
}

TEST(ShadowCascadeFit, SplitsAreStrictlyIncreasing)
{
	const CascadeFitOutput out{ FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 0.1f, 60.0f) };
	ASSERT_EQ(out.count, 4u);
	for (uint32_t i = 1; i < out.count; ++i)
	{
		EXPECT_GT(out.splits[i], out.splits[i - 1]);
	}
	// 最終カスケードの far 分割は可視レンジの far に一致する(分割スキームの端点)。
	EXPECT_NEAR(out.splits[3], 60.0f, 0.5f);
}

TEST(ShadowCascadeFit, TexelSizesPositiveAndMatricesFinite)
{
	const CascadeFitOutput out{ FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 0.1f, 60.0f) };
	ASSERT_EQ(out.count, 4u);
	for (uint32_t i = 0; i < out.count; ++i)
	{
		EXPECT_GT(out.texelWorldSize[i], 0.0f);
		EXPECT_TRUE(AllFinite(out.viewProj[i]));
	}
}

TEST(ShadowCascadeFit, HigherResolutionGivesSmallerTexels)
{
	ShadowCascadeFitSettings lowRes{};
	lowRes.resolution = 512;
	ShadowCascadeFitSettings highRes{};
	highRes.resolution = 4096;
	const CascadeFitOutput lo{ FitCascades(MakeCamera(), lowRes, 0.1f, 60.0f) };
	const CascadeFitOutput hi{ FitCascades(MakeCamera(), highRes, 0.1f, 60.0f) };
	ASSERT_EQ(lo.count, 4u);
	ASSERT_EQ(hi.count, 4u);
	// 同じ半径なら解像度が高いほどワールドテクセルは小さい(radius 量子化の誤差ぶんは許容)。
	EXPECT_LT(hi.texelWorldSize[0], lo.texelWorldSize[0]);
}

TEST(ShadowCascadeFit, InvalidRangeYieldsNoCascades)
{
	EXPECT_EQ(FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 60.0f, 10.0f).count, 0u); // far <= near
}

TEST(ShadowCascadeFit, DegenerateLightYieldsNoCascades)
{
	CascadeFitParams params{ MakeCamera() };
	params.lightDirection = Vector3f{ 0.0f, 0.0f, 0.0f };
	EXPECT_EQ(FitCascades(params, ShadowCascadeFitSettings{}, 0.1f, 60.0f).count, 0u);
}

// ガードカスケード: SDSM のタイトレンジ + guardFar(全シャドウ距離)で、最終段が [rangeFar, guardFar] を
// 受け持つこと。SDSM readback の遅延中にレンジ外へ出た受光面(カーテン高速通過の「一瞬影が消える」)を
// 最終段が必ず拾う構造保証。guardFar 省略(または <= rangeFar)は従来分割と同一。
TEST(ShadowCascadeFitTest, GuardCascadeCoversFullShadowDistance)
{
	// タイトレンジ [0.1, 4](カーテン直前の SDSM 状態)+ 全距離 60。
	const CascadeFitOutput guarded{ FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 0.1f, 4.0f, 60.0f) };
	ASSERT_EQ(guarded.count, CascadeFitOutput::kMaxCascades);
	// 最終 split = 全距離(= どの可視深度も必ずどこかのカスケードに入る)。
	EXPECT_FLOAT_EQ(guarded.splits[CascadeFitOutput::kMaxCascades - 1], 60.0f);
	// 手前の段はタイトレンジ内(ガードに侵食されない)。
	EXPECT_LE(guarded.splits[CascadeFitOutput::kMaxCascades - 2], 4.0f + 1e-3f);
	// 分割は単調増加。
	for (uint32_t i = 1; i < CascadeFitOutput::kMaxCascades; ++i)
	{
		EXPECT_GT(guarded.splits[i], guarded.splits[i - 1]);
	}

	// guardFar <= rangeFar(SDSM 無効相当)は従来分割と一致。
	const CascadeFitOutput plain{ FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 0.1f, 60.0f) };
	const CascadeFitOutput same{ FitCascades(MakeCamera(), ShadowCascadeFitSettings{}, 0.1f, 60.0f, 60.0f) };
	for (uint32_t i = 0; i < CascadeFitOutput::kMaxCascades; ++i)
	{
		EXPECT_FLOAT_EQ(same.splits[i], plain.splits[i]);
	}
}

// ---- 遠景影の箱フィット(FitFarShadow。Docs/Design/DistantShadows.md)----
namespace
{
	FarShadowFitParams MakeFarParams()
	{
		FarShadowFitParams params{};
		params.cameraPosition = Vector3f{ 1000.0f, 50.0f, -400.0f };
		params.lightDirection = Vector3f{ 0.3f, -0.6f, 0.5f };
		params.farDistance = 1500.0f;
		params.terrainMinY = -20.0f;
		params.terrainMaxY = 700.0f;
		params.resolution = 2048;
		return params;
	}

	/** world → シャドウ clip(ortho なので w=1)。 */
	Vector4f ToShadowClip(const Matrix44f& viewProj, const Vector3f& p)
	{
		return viewProj * Vector4f{ p.GetX(), p.GetY(), p.GetZ(), 1.0f };
	}
}

TEST(FarShadowFit, ReceiverBoxCornersAreInsideClipAndDepthRange)
{
	const FarShadowFitParams params{ MakeFarParams() };
	const FarShadowFitOutput fit{ FitFarShadow(params) };
	ASSERT_TRUE(fit.valid);
	EXPECT_GT(fit.texelWorldSize, 0.0f);
	// 受光箱の 8 隅(地形 min .. max + 受光余白)が全部 clip の [-1,1]² と深度 (0,1) に入る。
	const float r{ params.farDistance };
	const float ys[2]{ params.terrainMinY, params.terrainMaxY + params.receiverHeightMargin };
	for (uint32_t corner{ 0 }; corner < 8; ++corner)
	{
		const Vector3f p{ params.cameraPosition.GetX() + ((corner & 1u) ? r : -r), ys[(corner >> 1) & 1u],
			params.cameraPosition.GetZ() + ((corner & 4u) ? r : -r) };
		const Vector4f clip{ ToShadowClip(fit.viewProj, p) };
		EXPECT_LE(std::abs(clip.GetX()), 1.0f) << "corner " << corner;
		EXPECT_LE(std::abs(clip.GetY()), 1.0f) << "corner " << corner;
		EXPECT_GT(clip.GetZ(), 0.0f) << "corner " << corner;
		EXPECT_LT(clip.GetZ(), 1.0f) << "corner " << corner;
	}
}

TEST(FarShadowFit, CasterOutsideBoxTowardSunIsInsideDepthRange)
{
	// 箱の外(太陽側)の山頂は、同じ光線上の受光点と同じ clip XY に写り、深度は near 側(0 より大きい)に入る。
	const FarShadowFitParams params{ MakeFarParams() };
	const FarShadowFitOutput fit{ FitFarShadow(params) };
	ASSERT_TRUE(fit.valid);
	EXPECT_GT(fit.casterReachXZ, 0.0f);
	// 受光点 = 箱の縁の地面。キャスタ = そこから光源側へ reach の 90% 戻した位置の山頂(高さ max)。
	const Vector3f receiver{ params.cameraPosition.GetX(), params.terrainMinY, params.cameraPosition.GetZ() + params.farDistance * 0.9f };
	const Vector3f light{ params.lightDirection.NormalizedUnsafe() };
	// 光線を逆に辿って地形 max の高さまで上げる。
	const float t{ (params.terrainMaxY - receiver.GetY()) / -light.GetY() };
	const Vector3f caster{ receiver - light * t };
	const Vector4f clipReceiver{ ToShadowClip(fit.viewProj, receiver) };
	const Vector4f clipCaster{ ToShadowClip(fit.viewProj, caster) };
	EXPECT_NEAR(clipCaster.GetX(), clipReceiver.GetX(), 1e-3f);
	EXPECT_NEAR(clipCaster.GetY(), clipReceiver.GetY(), 1e-3f);
	EXPECT_GT(clipCaster.GetZ(), 0.0f) << "箱外のキャスタが near 平面の手前に落ちた(深度範囲の延長が足りない)";
	EXPECT_LT(clipCaster.GetZ(), clipReceiver.GetZ());
}

TEST(FarShadowFit, FlatTerrainUnderZenithSunHasMinimumDepthRange)
{
	FarShadowFitParams params{ MakeFarParams() };
	params.lightDirection = Vector3f{ 0.0f, -1.0f, 0.0f };
	params.terrainMinY = 10.0f;
	params.terrainMaxY = 10.0f;
	params.receiverHeightMargin = 0.0f;
	params.minDepthRange = 100.0f;
	const FarShadowFitOutput fit{ FitFarShadow(params) };
	ASSERT_TRUE(fit.valid);
	EXPECT_EQ(fit.casterReachXZ, 0.0f);
	// 地面(y=10)は深度 (0,1) の内側。50m 上と 50m 下も内側(最小幅 100m を両側へ)。
	for (const float y : { 10.0f, 10.0f + 45.0f, 10.0f - 45.0f })
	{
		const Vector4f clip{ ToShadowClip(fit.viewProj, Vector3f{ params.cameraPosition.GetX(), y, params.cameraPosition.GetZ() }) };
		EXPECT_GT(clip.GetZ(), 0.0f) << "y " << y;
		EXPECT_LT(clip.GetZ(), 1.0f) << "y " << y;
	}
}

TEST(FarShadowFit, CenterIsSnappedToTexelGrid)
{
	// カメラをテクセルより小さく動かしても、ライト空間での箱の原点はテクセル境界に乗る(= 影の縁が揺れない)。
	const FarShadowFitParams a{ MakeFarParams() };
	FarShadowFitParams b{ a };
	b.cameraPosition = a.cameraPosition + Vector3f{ 0.37f, 0.0f, 0.11f };
	const FarShadowFitOutput fa{ FitFarShadow(a) };
	const FarShadowFitOutput fb{ FitFarShadow(b) };
	ASSERT_TRUE(fa.valid && fb.valid);
	EXPECT_FLOAT_EQ(fa.texelWorldSize, fb.texelWorldSize);
	// 同じワールド点のテクセル座標の小数部が一致する(整数テクセルぶんだけ平行移動)。
	const Vector3f p{ 1200.0f, 30.0f, -900.0f };
	const Vector4f ca{ ToShadowClip(fa.viewProj, p) };
	const Vector4f cb{ ToShadowClip(fb.viewProj, p) };
	const float texelsA{ (ca.GetX() * 0.5f + 0.5f) * static_cast<float>(a.resolution) };
	const float texelsB{ (cb.GetX() * 0.5f + 0.5f) * static_cast<float>(b.resolution) };
	const float fracA{ texelsA - std::floor(texelsA) };
	const float fracB{ texelsB - std::floor(texelsB) };
	EXPECT_NEAR(std::fmin(std::abs(fracA - fracB), 1.0f - std::abs(fracA - fracB)), 0.0f, 2e-2f);
}

TEST(FarShadowFit, SunBelowHorizonYieldsInvalid)
{
	FarShadowFitParams params{ MakeFarParams() };
	params.lightDirection = Vector3f{ 0.5f, 0.1f, 0.5f }; // 光が上向き = 太陽が地平線下
	EXPECT_FALSE(FitFarShadow(params).valid);
	params = MakeFarParams();
	params.farDistance = 0.0f;
	EXPECT_FALSE(FitFarShadow(params).valid);
}
