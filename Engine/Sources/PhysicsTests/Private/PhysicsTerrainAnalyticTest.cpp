#include <ZnPhysics/PhysicsTypes.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include <ZenTesting/AnalyticHeightmaps.h>
#include <cstring>

// 解析ハイトマップ(式から生成。ZenTesting/AnalyticHeightmaps.h)で Jolt HeightFieldShape の結線
// (WorldPhysicsAttachment::TryBindTerrain と同じ offset/scale・セクタ分割)を検証する。
// 正解 = サンプル / 65535 × 100 の高さを対角 (x,z)→(x+1,z+1) で三角形補間したもの(元の OBJ と同じ値)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kW{ 513 };
		constexpr uint32_t kSamples{ 257 };
		constexpr uint32_t kQuads{ 256 };
		constexpr float kSpacing{ 0.5f };
		constexpr float kHeightScale{ 100.0f };
		const char* const kShapes[]{ "plane", "slope", "sine", "pyramid", "saddle", "step" };

		struct Shape final
		{
			std::vector<float> heights{};    // r16 → m [row*513+col](物理へ渡す値)
			std::vector<float> objHeights{}; // OBJ の y
		};

		zen::test::analytic::Shape ShapeByName(const char* name)
		{
			for (const zen::test::analytic::Shape shape : zen::test::analytic::kAllShapes)
			{
				if (std::strcmp(zen::test::analytic::ShapeName(shape), name) == 0)
				{
					return shape;
				}
			}
			ADD_FAILURE() << "未知の解析形状: " << name;
			return zen::test::analytic::Shape::Plane;
		}

		/** 解析形状を式から作る(ZenTesting/AnalyticHeightmaps.h。物理へ渡す高さ / 正解 = 元の OBJ と同じ値)。 */
		bool LoadShape(const char* name, Shape& out)
		{
			const std::vector<uint16_t> samples{ zen::test::analytic::GenerateR16(ShapeByName(name)) };
			out.heights = zen::test::analytic::ReferenceHeights(samples);
			out.objHeights = out.heights; // 元の OBJ は r16 / 65535 × 100 を書いたもの = 同じ値
			return true;
		}

		/** 対角 (x,z)→(x+1,z+1) の三角形補間(描画トポロジ・Jolt と同じ)。 */
		float Interpolate(const std::vector<float>& h, const uint32_t qx, const uint32_t qz, const float fx, const float fz)
		{
			const float h00{ h[qz * kW + qx] };
			const float h10{ h[qz * kW + qx + 1] };
			const float h01{ h[(qz + 1) * kW + qx] };
			const float h11{ h[(qz + 1) * kW + qx + 1] };
			return fx >= fz ? h00 + fx * (h10 - h00) + fz * (h11 - h10)
			                : h00 + fz * (h01 - h00) + fx * (h11 - h01);
		}

		/** Jolt の圧縮ブロック(blockSize=2 → 3×3 サンプル)内の高さレンジ。 */
		float BlockRange(const std::vector<float>& h, const uint32_t qx, const uint32_t qz)
		{
			const uint32_t bx{ (qx % kQuads) / 2 * 2 + (qx / kQuads) * kQuads };
			const uint32_t bz{ (qz % kQuads) / 2 * 2 + (qz / kQuads) * kQuads };
			float mn{ 1e30f }, mx{ -1e30f };
			for (uint32_t z = bz; z <= bz + 2 && z < kW; ++z)
				for (uint32_t x = bx; x <= bx + 2 && x < kW; ++x)
				{
					mn = (std::min)(mn, h[z * kW + x]);
					mx = (std::max)(mx, h[z * kW + x]);
				}
			return mx - mn;
		}
	}

	TEST(PhysicsTerrainAnalytic, HeightFieldRaycastMatchesAnalyticReference)
	{
		for (const char* name : kShapes)
		{
			Shape shape{};
			ASSERT_TRUE(LoadShape(name, shape)) << name;

			PhysicsWorld world{};
			std::vector<float> sectorHeights[4]{};
			for (uint32_t gz = 0; gz < 2; ++gz)
			{
				for (uint32_t gx = 0; gx < 2; ++gx)
				{
					std::vector<float>& sector{ sectorHeights[gz * 2 + gx] };
					sector.resize(static_cast<size_t>(kSamples) * kSamples);
					for (uint32_t j = 0; j < kSamples; ++j)
						for (uint32_t i = 0; i < kSamples; ++i)
							sector[j * kSamples + i] = shape.heights[(gz * kQuads + j) * kW + gx * kQuads + i];
					PhysicsBodyDesc desc{};
					desc.shape.type = PhysicsShapeType::HeightField;
					desc.shape.heightSamples = sector.data();
					desc.shape.heightSampleCount = kSamples;
					desc.shape.heightOffset = Vector3f{ static_cast<float>(gx) * kSpacing * kQuads, 0.0f, static_cast<float>(gz) * kSpacing * kQuads };
					desc.shape.heightScale = Vector3f{ kSpacing, 1.0f, kSpacing };
					desc.motionType = PhysicsMotionType::Static;
					ASSERT_TRUE(world.CreateBody(desc).IsValid()) << name;
				}
			}

			const float fractions[][2]{ { 0.5f, 0.5f }, { 0.25f, 0.75f }, { 0.75f, 0.25f }, { 0.1f, 0.1f }, { 0.9f, 0.6f } };
			float maxErrVsR16{ 0.0f }, maxErrVsObj{ 0.0f }, maxExcess{ -1e30f };
			uint32_t casts{ 0 }, misses{ 0 };
			for (uint32_t qz = 0; qz < kW - 1; qz += 5)
			{
				for (uint32_t qx = 0; qx < kW - 1; qx += 7)
				{
					for (const auto& f : fractions)
					{
						const float x{ (static_cast<float>(qx) + f[0]) * kSpacing };
						const float z{ (static_cast<float>(qz) + f[1]) * kSpacing };
						PhysicsRayHit hit{};
						++casts;
						if (!world.CastRay(Vector3f{ x, 1000.0f, z }, Vector3f{ 0.0f, -1.0f, 0.0f }, 2000.0f, hit))
						{
							++misses;
							continue;
						}
						const float expectR16{ Interpolate(shape.heights, qx, qz, f[0], f[1]) };
						const float expectObj{ Interpolate(shape.objHeights, qx, qz, f[0], f[1]) };
						const float errR16{ std::fabs(hit.position.GetY() - expectR16) };
						maxErrVsR16 = (std::max)(maxErrVsR16, errR16);
						maxErrVsObj = (std::max)(maxErrVsObj, std::fabs(hit.position.GetY() - expectObj));
						// Jolt は既定 8bit/サンプル・ブロック(2 quad)ごとの offset+scale 圧縮 → 許容 = ブロック内レンジ/255。
						const float tolerance{ BlockRange(shape.heights, qx, qz) / 255.0f + 3.0e-3f };
						maxExcess = (std::max)(maxExcess, errR16 - tolerance);
					}
				}
			}
			EXPECT_EQ(misses, 0u) << name;
			EXPECT_LE(maxExcess, 0.0f) << name << " Jolt の量子化許容(ブロックレンジ/255)を超える誤差";
			std::printf("[analytic-physics] %-8s casts=%u maxErr(vs r16)=%.2fmm maxErr(vs OBJ)=%.2fmm\n",
				name, casts, maxErrVsR16 * 1000.0f, maxErrVsObj * 1000.0f);
		}
	}
}
