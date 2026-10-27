// 決定性: このモジュールの純関数は GPU(precise)とバイト一致する契約なので、プロジェクト既定の /fp:fast を
// TU 単位で外す(縮約 FMA・再結合を禁止)。ProceduralLandscape.md §3.2/§4.3。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/WorldDataBuild.h>
#include <ZnCore/Math/MathUtility.h> // Math::RadiansToDegrees(円周率/角度変換の正典)
#include <ZnCore/Containers/Span.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace zen
{
	namespace
	{
		// unity ビルドで他の TU の同名の関数と衝突しないよう、ファイルの接頭辞を付ける(FlowIsHole / OcclIsHole と同じ)。
		[[nodiscard]] inline bool WorldDataIsHole(float h) noexcept { return h >= FLT_MAX; }

		[[nodiscard]] inline uint32_t ClampIndex(int64_t v, uint32_t n) noexcept
		{
			return static_cast<uint32_t>(std::clamp<int64_t>(v, 0, static_cast<int64_t>(n) - 1));
		}
	}

	Span<const float> TerrainSlopeGradientSqThresholds() noexcept
	{
		static const std::array<float, 255> kTable{ []() {
			std::array<float, 255> table{};
			for (size_t k = 0; k < table.size(); ++k)
			{
				const double deg{ (static_cast<double>(k) + 0.5) / 255.0 * static_cast<double>(kTerrainSlopeMaxDegrees) };
				const double t{ std::tan(deg * 3.14159265358979323846 / 180.0) };
				table[k] = static_cast<float>(t * t);
			}
			return table;
		}() };
		return Span<const float>{ kTable.data(), kTable.size() };
	}

	uint8_t QuantizeTerrainSlopeGradientSq(const float gradientSq) noexcept
	{
		// 二分探索(GPU と同じ 8 段)。表は単調増加。
		const Span<const float> t{ TerrainSlopeGradientSqThresholds() };
		uint32_t lo{ 0 }, hi{ 255 }; // 答え ∈ [lo, hi]
		while (lo < hi)
		{
			const uint32_t mid{ (lo + hi) / 2 }; // threshold[mid] を満たせば答え ≥ mid+1
			if (gradientSq >= t[mid]) lo = mid + 1; else hi = mid;
		}
		return static_cast<uint8_t>(lo);
	}

	uint8_t QuantizeTerrainSlope(float degrees) noexcept
	{
		const float clamped{ std::clamp(degrees, 0.0f, kTerrainSlopeMaxDegrees) };
		if (clamped >= kTerrainSlopeMaxDegrees) return 255u;
		const float g{ std::tan(Math::DegreesToRadians(clamped)) };
		return QuantizeTerrainSlopeGradientSq(g * g);
	}

	float DequantizeTerrainSlope(uint8_t v) noexcept
	{
		return static_cast<float>(v) / 255.0f * kTerrainSlopeMaxDegrees;
	}

	uint8_t QuantizeTerrainCurvature(float curvature) noexcept
	{
		const float t{ std::clamp(curvature / kTerrainCurvatureRange, -1.0f, 1.0f) };
		// 0 から遠い方へ丸める(GPU TerrainWorldDataGen と同じ式: t×127 ± 0.5 を 0 方向へ切り捨て)。
		const int32_t q{ static_cast<int32_t>(t * 127.0f + (t >= 0.0f ? 0.5f : -0.5f)) };
		return static_cast<uint8_t>(static_cast<int32_t>(kTerrainCurvatureZero) + q);
	}

	float DequantizeTerrainCurvature(uint8_t v) noexcept
	{
		return static_cast<float>(static_cast<int32_t>(v) - static_cast<int32_t>(kTerrainCurvatureZero)) / 127.0f * kTerrainCurvatureRange;
	}

	float ComputeTerrainSlopeGradientSq(
		const float* heights, uint32_t width, uint32_t height, float spacing, uint32_t x, uint32_t z) noexcept
	{
		if (width == 0 || height == 0 || spacing <= 0.0f) return 0.0f;
		const uint32_t xm{ ClampIndex(static_cast<int64_t>(x) - 1, width) };
		const uint32_t xp{ ClampIndex(static_cast<int64_t>(x) + 1, width) };
		const uint32_t zm{ ClampIndex(static_cast<int64_t>(z) - 1, height) };
		const uint32_t zp{ ClampIndex(static_cast<int64_t>(z) + 1, height) };
		const float hxm{ heights[static_cast<size_t>(z) * width + xm] };
		const float hxp{ heights[static_cast<size_t>(z) * width + xp] };
		const float hzm{ heights[static_cast<size_t>(zm) * width + x] };
		const float hzp{ heights[static_cast<size_t>(zp) * width + x] };
		if (WorldDataIsHole(hxm) || WorldDataIsHole(hxp) || WorldDataIsHole(hzm) || WorldDataIsHole(hzp)) return 0.0f;
		// GPU(TerrainWorldDataGen.slang)と同じ演算順: 差 / (サンプル数 × spacing)。
		const float dx{ xp > xm ? (hxp - hxm) / (static_cast<float>(xp - xm) * spacing) : 0.0f };
		const float dz{ zp > zm ? (hzp - hzm) / (static_cast<float>(zp - zm) * spacing) : 0.0f };
		return dx * dx + dz * dz;
	}

	float ComputeTerrainSlopeDegrees(
		const float* heights, uint32_t width, uint32_t height, float spacing, uint32_t x, uint32_t z) noexcept
	{
		if (width == 0 || height == 0 || spacing <= 0.0f) return 0.0f;
		const uint32_t xm{ ClampIndex(static_cast<int64_t>(x) - 1, width) };
		const uint32_t xp{ ClampIndex(static_cast<int64_t>(x) + 1, width) };
		const uint32_t zm{ ClampIndex(static_cast<int64_t>(z) - 1, height) };
		const uint32_t zp{ ClampIndex(static_cast<int64_t>(z) + 1, height) };
		const float hxm{ heights[static_cast<size_t>(z) * width + xm] };
		const float hxp{ heights[static_cast<size_t>(z) * width + xp] };
		const float hzm{ heights[static_cast<size_t>(zm) * width + x] };
		const float hzp{ heights[static_cast<size_t>(zp) * width + x] };
		if (WorldDataIsHole(hxm) || WorldDataIsHole(hxp) || WorldDataIsHole(hzm) || WorldDataIsHole(hzp)) return 0.0f;
		// 境界では xp-xm が 1 になる = 片側差分。
		const float dx{ xp > xm ? (hxp - hxm) / (static_cast<float>(xp - xm) * spacing) : 0.0f };
		const float dz{ zp > zm ? (hzp - hzm) / (static_cast<float>(zp - zm) * spacing) : 0.0f };
		const float grad{ std::sqrt(dx * dx + dz * dz) };
		return Math::RadiansToDegrees(std::atan(grad));
	}

	float ComputeTerrainCurvature(
		const float* heights, uint32_t width, uint32_t height, float spacing, uint32_t x, uint32_t z) noexcept
	{
		if (width == 0 || height == 0 || spacing <= 0.0f) return 0.0f;
		const uint32_t xm{ ClampIndex(static_cast<int64_t>(x) - 1, width) };
		const uint32_t xp{ ClampIndex(static_cast<int64_t>(x) + 1, width) };
		const uint32_t zm{ ClampIndex(static_cast<int64_t>(z) - 1, height) };
		const uint32_t zp{ ClampIndex(static_cast<int64_t>(z) + 1, height) };
		const float h0{ heights[static_cast<size_t>(z) * width + x] };
		float hxm{ heights[static_cast<size_t>(z) * width + xm] };
		float hxp{ heights[static_cast<size_t>(z) * width + xp] };
		float hzm{ heights[static_cast<size_t>(zm) * width + x] };
		float hzp{ heights[static_cast<size_t>(zp) * width + x] };
		if (WorldDataIsHole(h0) || WorldDataIsHole(hxm) || WorldDataIsHole(hxp) || WorldDataIsHole(hzm) || WorldDataIsHole(hzp)) return 0.0f;
		// 境界(index が clamp で自分に一致)は線形外挿 h[x−1] := 2h[x] − h[x+1] = 平面で曲率 0 を保つ。
		if (xm == x) hxm = 2.0f * h0 - hxp;
		if (xp == x) hxp = 2.0f * h0 - hxm;
		if (zm == z) hzm = 2.0f * h0 - hzp;
		if (zp == z) hzp = 2.0f * h0 - hzm;
		return (hxm + hxp + hzm + hzp - 4.0f * h0) / spacing;
	}

	namespace
	{
		void ComputeRect(const float* heights, uint32_t width, uint32_t height, float spacing,
			const TerrainWorldDataRect& r, uint8_t* slope, uint8_t* curvature)
		{
			for (uint32_t z = r.z0; z < r.z1; ++z)
			{
				for (uint32_t x = r.x0; x < r.x1; ++x)
				{
					const size_t i{ static_cast<size_t>(z) * width + x };
					if (slope != nullptr)
					{
						slope[i] = QuantizeTerrainSlopeGradientSq(ComputeTerrainSlopeGradientSq(heights, width, height, spacing, x, z));
					}
					if (curvature != nullptr)
					{
						curvature[i] = QuantizeTerrainCurvature(ComputeTerrainCurvature(heights, width, height, spacing, x, z));
					}
				}
			}
		}
	}

	void BuildTerrainWorldDataField(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint8_t* outSlope, uint8_t* outCurvature)
	{
		ComputeRect(heights, width, height, spacing, TerrainWorldDataRect{ 0, 0, width, height }, outSlope, outCurvature);
	}

	TerrainWorldDataRect UpdateTerrainWorldDataField(
		const float* heights, uint32_t width, uint32_t height, float spacing, const TerrainWorldDataRect& dirty,
		uint8_t* slope, uint8_t* curvature)
	{
		if (dirty.Empty() || width == 0 || height == 0) return TerrainWorldDataRect{};
		constexpr uint32_t halo{ kTerrainWorldDataMaxHalo };
		TerrainWorldDataRect r{};
		r.x0 = dirty.x0 > halo ? dirty.x0 - halo : 0;
		r.z0 = dirty.z0 > halo ? dirty.z0 - halo : 0;
		r.x1 = (std::min)(dirty.x1 + halo, width);
		r.z1 = (std::min)(dirty.z1 + halo, height);
		ComputeRect(heights, width, height, spacing, r, slope, curvature);
		return r;
	}

	uint32_t TerrainNodeWorldDataChunk(const TerrainNodeRecord& node, const TerrainWorldDataLayer layer) noexcept
	{
		switch (layer)
		{
		case TerrainWorldDataLayer::Slope: return node.slopeChunk;
		case TerrainWorldDataLayer::Curvature: return node.curvatureChunk;
		case TerrainWorldDataLayer::Flow: return node.flowChunk;
		case TerrainWorldDataLayer::Occlusion: return node.occlusionChunk;
		case TerrainWorldDataLayer::DistanceWater: return node.distanceWaterChunk;
		case TerrainWorldDataLayer::DistanceRoad: return node.distanceRoadChunk;
		case TerrainWorldDataLayer::DistanceObject: return node.distanceObjectChunk;
		case TerrainWorldDataLayer::Occupancy: return node.occupancyChunk;
		case TerrainWorldDataLayer::Paint0: return node.paint0Chunk;
		case TerrainWorldDataLayer::Paint1: return node.paint1Chunk;
		case TerrainWorldDataLayer::Paint2: return node.paint2Chunk;
		case TerrainWorldDataLayer::Paint3: return node.paint3Chunk;
		case TerrainWorldDataLayer::BiomeId: return node.biomeIdChunk;
		case TerrainWorldDataLayer::BiomeWeight: return node.biomeWeightChunk;
		case TerrainWorldDataLayer::Relief: return node.reliefChunk;
		case TerrainWorldDataLayer::SunExposure: return node.sunExposureChunk;
		default: return kTerrainInvalidChunk;
		}
	}

	void SetTerrainNodeWorldDataChunk(TerrainNodeRecord& node, const TerrainWorldDataLayer layer, const uint32_t chunk) noexcept
	{
		switch (layer)
		{
		case TerrainWorldDataLayer::Slope: node.slopeChunk = chunk; break;
		case TerrainWorldDataLayer::Curvature: node.curvatureChunk = chunk; break;
		case TerrainWorldDataLayer::Flow: node.flowChunk = chunk; break;
		case TerrainWorldDataLayer::Occlusion: node.occlusionChunk = chunk; break;
		case TerrainWorldDataLayer::DistanceWater: node.distanceWaterChunk = chunk; break;
		case TerrainWorldDataLayer::DistanceRoad: node.distanceRoadChunk = chunk; break;
		case TerrainWorldDataLayer::DistanceObject: node.distanceObjectChunk = chunk; break;
		case TerrainWorldDataLayer::Occupancy: node.occupancyChunk = chunk; break;
		case TerrainWorldDataLayer::Paint0: node.paint0Chunk = chunk; break;
		case TerrainWorldDataLayer::Paint1: node.paint1Chunk = chunk; break;
		case TerrainWorldDataLayer::Paint2: node.paint2Chunk = chunk; break;
		case TerrainWorldDataLayer::Paint3: node.paint3Chunk = chunk; break;
		case TerrainWorldDataLayer::BiomeId: node.biomeIdChunk = chunk; break;
		case TerrainWorldDataLayer::BiomeWeight: node.biomeWeightChunk = chunk; break;
		case TerrainWorldDataLayer::Relief: node.reliefChunk = chunk; break;
		case TerrainWorldDataLayer::SunExposure: node.sunExposureChunk = chunk; break;
		default: break;
		}
	}

	std::vector<std::vector<uint8_t>> BuildTerrainWorldDataNodeLayer(
		const TerrainNodeBuild& nodes, const uint32_t sectorsX, const uint32_t sectorsZ, uint32_t lodCount,
		const uint8_t* field, const uint32_t width, const uint32_t height)
	{
		constexpr size_t kSamples{ static_cast<size_t>(kTerrainSamplesPerNode) * kTerrainSamplesPerNode };
		std::vector<std::vector<uint8_t>> dst(nodes.nodes.size());
		if (field == nullptr) return dst;
		lodCount = (std::max)(lodCount, 1u);
		std::vector<uint32_t> gridW(lodCount), gridH(lodCount);
		for (uint32_t lod = 0; lod < lodCount; ++lod)
		{
			const uint32_t span{ 1u << lod };
			gridW[lod] = (sectorsX + span - 1) / span;
			gridH[lod] = (sectorsZ + span - 1) / span;
		}
		// LOD0: スライス(record は粗→細で並ぶので、まず葉を埋める)。
		for (size_t n = 0; n < nodes.nodes.size(); ++n)
		{
			const TerrainNodeRecord& rec{ nodes.nodes[n] };
			if (rec.lod != 0) continue;
			dst[n].resize(kSamples);
			SliceTerrainSectorU8(field, width, height,
				static_cast<uint32_t>(rec.gridX), static_cast<uint32_t>(rec.gridZ), dst[n].data());
		}
		// LOD1..: 子 4 個から間引き(細→粗)。childBase 規約は TerrainProduct.h。
		for (uint32_t lod = 1; lod < lodCount; ++lod)
		{
			for (size_t n = 0; n < nodes.nodes.size(); ++n)
			{
				const TerrainNodeRecord& rec{ nodes.nodes[n] };
				if (rec.lod != lod) continue;
				const auto child{ [&](uint32_t dx, uint32_t dz) -> const uint8_t* {
					const uint32_t cx{ static_cast<uint32_t>(rec.gridX) * 2 + dx };
					const uint32_t cz{ static_cast<uint32_t>(rec.gridZ) * 2 + dz };
					if (rec.childBase == kTerrainInvalidNode || cx >= gridW[lod - 1] || cz >= gridH[lod - 1]) return static_cast<const uint8_t*>(nullptr);
					const uint32_t ci{ rec.childBase + dz * gridW[lod - 1] + dx };
					return ci < dst.size() && !dst[ci].empty() ? dst[ci].data() : nullptr;
				} };
				dst[n].resize(kSamples);
				DownsampleTerrainNode(child(0, 0), child(1, 0), child(0, 1), child(1, 1), dst[n].data());
			}
		}
		return dst;
	}

	TerrainWorldDataNodeBuild BuildTerrainWorldDataNodes(
		const TerrainNodeBuild& nodes, const uint32_t sectorsX, const uint32_t sectorsZ, const uint32_t lodCount,
		const uint8_t* slopeField, const uint8_t* curvatureField, const uint32_t width, const uint32_t height)
	{
		TerrainWorldDataNodeBuild out{};
		for (uint32_t layer = 0; layer < kTerrainWorldDataLayerCount; ++layer)
		{
			out.layers[layer].resize(nodes.nodes.size());
		}
		out.layers[static_cast<uint32_t>(TerrainWorldDataLayer::Slope)] =
			BuildTerrainWorldDataNodeLayer(nodes, sectorsX, sectorsZ, lodCount, slopeField, width, height);
		out.layers[static_cast<uint32_t>(TerrainWorldDataLayer::Curvature)] =
			BuildTerrainWorldDataNodeLayer(nodes, sectorsX, sectorsZ, lodCount, curvatureField, width, height);
		return out;
	}

	void UpsampleNearest(
		const uint8_t* src, const uint32_t srcWidth, const uint32_t srcHeight, uint32_t factor,
		const uint32_t dstWidth, const uint32_t dstHeight, std::vector<uint8_t>& out)
	{
		out.assign(static_cast<size_t>(dstWidth) * dstHeight, 0);
		if (src == nullptr || srcWidth == 0 || srcHeight == 0) return;
		factor = (std::max)(factor, 1u);
		for (uint32_t z = 0; z < dstHeight; ++z)
		{
			const uint32_t sz{ (std::min)(z / factor, srcHeight - 1) };
			const uint8_t* row{ src + static_cast<size_t>(sz) * srcWidth };
			uint8_t* dstRow{ out.data() + static_cast<size_t>(z) * dstWidth };
			for (uint32_t x = 0; x < dstWidth; ++x)
			{
				dstRow[x] = row[(std::min)(x / factor, srcWidth - 1)];
			}
		}
	}
}
