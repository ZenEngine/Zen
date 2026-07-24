#include <cstdint>
#include <gtest/gtest.h>

#include "Shadow/ShadowCascadeFit.h"
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>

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
