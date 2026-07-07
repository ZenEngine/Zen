#include <gtest/gtest.h>

#include "Shadow/ShadowCascadeFit.h"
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
