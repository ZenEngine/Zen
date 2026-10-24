#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include <ZenTesting/AnalyticHeightmaps.h>
#include <cstring>

// 解析ハイトマップ(式から生成。ZenTesting/AnalyticHeightmaps.h)で cook の純関数を実データ検証する。
// 正解 = サンプル / 65535 × 100 の高さ(513²、x/z = index × 0.5。元の OBJ の頂点と同じ値)。
namespace
{
	using namespace zen;

	constexpr uint32_t kW{ 513 };
	constexpr float kHeightScale{ 100.0f }; // manifest.json obj.height_scale
	const char* const kShapes[]{ "plane", "slope", "sine", "pyramid", "saddle", "step" };

	struct Shape final
	{
		std::vector<uint8_t> r16Bytes{};   // 生ファイル(513² LE u16)
		std::vector<float> objHeights{};   // [row*513+col] m(正解。元の OBJ の頂点の高さと同じ値)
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

	/** 解析形状を式から作る(ZenTesting/AnalyticHeightmaps.h。r16 = 入力 / 正解の高さ = 元の OBJ と同じ値)。 */
	bool LoadShape(const char* name, Shape& out)
	{
		const std::vector<uint16_t> samples{ zen::test::analytic::GenerateR16(ShapeByName(name)) };
		const std::vector<std::byte> bytes{ zen::test::analytic::ToR16Bytes(samples) };
		out.r16Bytes.assign(reinterpret_cast<const uint8_t*>(bytes.data()), reinterpret_cast<const uint8_t*>(bytes.data()) + bytes.size());
		out.objHeights = zen::test::analytic::ReferenceHeights(samples);
		return true;
	}

}

TEST(TerrainAnalytic, CookNodesMatchAnalyticReference)
{
	EXPECT_EQ(TerrainSectorsForSamples(kW), 2u);
	for (const char* name : kShapes)
	{
		Shape shape{};
		ASSERT_TRUE(LoadShape(name, shape)) << name;

		uint32_t w{}, h{};
		std::vector<float> normalized{};
		ASSERT_TRUE(DecodeTerrainHeightSource(Span<const std::byte>{ reinterpret_cast<const std::byte*>(shape.r16Bytes.data()), shape.r16Bytes.size() },
			TerrainSourceFormat::R16, kW, kW, w, h, normalized)) << name;
		ASSERT_EQ(w, kW);
		ASSERT_EQ(h, kW);
		std::vector<float> field(normalized.size());
		for (size_t i = 0; i < field.size(); ++i) field[i] = normalized[i] * kHeightScale; // offset 0
		// デコード直後の高さ場は OBJ と一致(R16 量子化 1 段 = 100/65535 ≈ 1.5mm の半分以内)。
		float decodeErr{ 0.0f };
		for (size_t i = 0; i < field.size(); ++i) decodeErr = (std::max)(decodeErr, std::fabs(field[i] - shape.objHeights[i]));
		EXPECT_LT(decodeErr, 2.0e-3f) << name << " デコード誤差";

		const TerrainNodeBuild build{ BuildTerrainNodes(field.data(), kW, kW, nullptr, 2, 2, 2) };
		ASSERT_EQ(build.rootCount, 1u) << name;
		ASSERT_EQ(build.nodes.size(), 5u) << name;
		float lod0Err{ 0.0f }, lod1Err{ 0.0f };
		float fieldMin{}, fieldMax{};
		ComputeTerrainHeightRange(Span<const float>{ field.data(), field.size() }, fieldMin, fieldMax);
		float quantErr{ 0.0f };
		for (size_t n = 0; n < build.nodes.size(); ++n)
		{
			const TerrainNodeRecord& rec{ build.nodes[n] };
			const std::vector<float>& heights{ build.nodeHeights[n] };
			ASSERT_EQ(heights.size(), static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode);
			const uint32_t stride{ 1u << rec.lod };
			for (uint32_t j = 0; j < kTerrainSamplesPerNode; ++j)
			{
				for (uint32_t i = 0; i < kTerrainSamplesPerNode; ++i)
				{
					const uint32_t gcol{ static_cast<uint32_t>(rec.gridX) * kTerrainQuadsPerNode * stride + i * stride };
					const uint32_t grow{ static_cast<uint32_t>(rec.gridZ) * kTerrainQuadsPerNode * stride + j * stride };
					ASSERT_LT(gcol, kW); ASSERT_LT(grow, kW);
					const float err{ std::fabs(heights[j * kTerrainSamplesPerNode + i] - shape.objHeights[grow * kW + gcol]) };
					(rec.lod == 0 ? lod0Err : lod1Err) = (std::max)(rec.lod == 0 ? lod0Err : lod1Err, err);
				}
			}
			// 量子化 round-trip(全体 min/max 共通 offset/scale)。
			std::vector<uint16_t> q{};
			float mn{}, mx{};
			const float scale{ (std::max)(fieldMax - fieldMin, 1e-6f) };
			QuantizeTerrainHeights(Span<const float>{ heights.data(), heights.size() }, fieldMin, scale, q, mn, mx);
			for (size_t i = 0; i < q.size(); ++i)
			{
				const float back{ fieldMin + static_cast<float>(q[i]) / 65535.0f * scale };
				quantErr = (std::max)(quantErr, std::fabs(back - heights[i]));
			}
			EXPECT_LE(mn, mx);
		}
		EXPECT_LT(lod0Err, 2.0e-3f) << name << " LOD0 ノード vs OBJ";
		EXPECT_LT(lod1Err, 2.0e-3f) << name << " LOD1(2:1 間引き)vs OBJ の偶数サンプル";
		EXPECT_LE(quantErr, (fieldMax - fieldMin) / 65535.0f * 0.5f + 1.0e-4f) << name << " 量子化 round-trip";
		std::printf("[analytic] %-8s decode=%.2emm lod0=%.2emm lod1=%.2emm quant=%.2emm range=[%.2f,%.2f]\n",
			name, decodeErr * 1000.0f, lod0Err * 1000.0f, lod1Err * 1000.0f, quantErr * 1000.0f, fieldMin, fieldMax);
	}
}
