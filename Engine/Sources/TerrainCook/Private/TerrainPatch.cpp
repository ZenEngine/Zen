// 決定性: このモジュールの純関数は GPU(precise)とバイト一致する契約なので、プロジェクト既定の /fp:fast を
// TU 単位で外す(縮約 FMA・再結合を禁止)。ProceduralLandscape.md §3.2/§4.3。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/TerrainPatch.h>
#include <ZnTerrainCook/WorldDataBuild.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numeric>
#include <vector>
#include <cstdint>
#include <cstddef>

namespace zen
{
	namespace
	{
		[[nodiscard]] inline bool TerrainPatchIsHole(const float h) noexcept { return h >= FLT_MAX; }

		[[nodiscard]] inline float SmoothStep01(const float t) noexcept
		{
			const float c{ std::clamp(t, 0.0f, 1.0f) };
			return c * c * (3.0f - 2.0f * c);
		}

		/** 高さ差分の int16 量子化(BrushApply と同じ「±0.5 して 0 方向へ切り捨て」)。 */
		[[nodiscard]] inline int16_t QuantizeDelta(const float d) noexcept
		{
			const float rounded{ d + (d >= 0.0f ? 0.5f : -0.5f) };
			const float clamped{ std::clamp(rounded, -32768.0f, 32767.0f) };
			return static_cast<int16_t>(static_cast<int32_t>(clamped));
		}

		[[nodiscard]] inline uint8_t QuantizeWeight(const float w) noexcept
		{
			const float scaled{ std::clamp(w, 0.0f, 1.0f) * 255.0f };
			return static_cast<uint8_t>(static_cast<uint32_t>(scaled + 0.5f));
		}

		/** 実数 AABB [minX,maxX]×[minZ,maxZ] を場の範囲へ clamp した半開矩形(外側へ 1 テクセル余裕)。 */
		[[nodiscard]] TerrainWorldDataRect ClampBounds(
			const float minX, const float minZ, const float maxX, const float maxZ, const uint32_t width, const uint32_t height) noexcept
		{
			TerrainWorldDataRect r{};
			if (!(maxX >= minX) || !(maxZ >= minZ))
			{
				return r; // NaN / 退化
			}
			const auto lo{ [](const float v, const uint32_t n) {
				const float f{ std::floor(v) - 1.0f };
				return static_cast<uint32_t>(std::clamp(f, 0.0f, static_cast<float>(n)));
			} };
			const auto hi{ [](const float v, const uint32_t n) {
				const float f{ std::ceil(v) + 2.0f };
				return static_cast<uint32_t>(std::clamp(f, 0.0f, static_cast<float>(n)));
			} };
			r.x0 = lo(minX, width);
			r.z0 = lo(minZ, height);
			r.x1 = hi(maxX, width);
			r.z1 = hi(maxZ, height);
			return r;
		}

		[[nodiscard]] inline bool Intersects(const TerrainWorldDataRect& a, const TerrainWorldDataRect& b) noexcept
		{
			return !a.Empty() && !b.Empty() && a.x0 < b.x1 && b.x0 < a.x1 && a.z0 < b.z1 && b.z0 < a.z1;
		}

		/** ソース高さテクスチャのバイリニア標本(uv ∈ [0,1]²。テクセル中心 = (i+0.5)/n)。 */
		[[nodiscard]] float SampleSource(const TerrainPatchDesc& patch, const float u, const float v) noexcept
		{
			if (patch.sourceHeights == nullptr || patch.sourceW == 0 || patch.sourceH == 0)
			{
				return 0.0f;
			}
			const float fx{ std::clamp(u * static_cast<float>(patch.sourceW) - 0.5f, 0.0f, static_cast<float>(patch.sourceW - 1)) };
			const float fz{ std::clamp(v * static_cast<float>(patch.sourceH) - 0.5f, 0.0f, static_cast<float>(patch.sourceH - 1)) };
			const uint32_t x0{ static_cast<uint32_t>(fx) };
			const uint32_t z0{ static_cast<uint32_t>(fz) };
			const uint32_t x1{ (std::min)(x0 + 1, patch.sourceW - 1) };
			const uint32_t z1{ (std::min)(z0 + 1, patch.sourceH - 1) };
			const float tx{ fx - static_cast<float>(x0) };
			const float tz{ fz - static_cast<float>(z0) };
			const float* s{ patch.sourceHeights };
			const float a{ s[static_cast<size_t>(z0) * patch.sourceW + x0] };
			const float b{ s[static_cast<size_t>(z0) * patch.sourceW + x1] };
			const float c{ s[static_cast<size_t>(z1) * patch.sourceW + x0] };
			const float d{ s[static_cast<size_t>(z1) * patch.sourceW + x1] };
			const float top{ a + (b - a) * tx };
			const float bottom{ c + (d - c) * tx };
			return top + (bottom - top) * tz;
		}

		/** パッチのローカル座標(回転を戻した中心相対)。 */
		inline void PatchLocal(const TerrainPatchDesc& patch, const float x, const float z, float& lx, float& lz) noexcept
		{
			const float dx{ x - patch.centerX };
			const float dz{ z - patch.centerZ };
			const float c{ std::cos(patch.rotationRadians) };
			const float s{ std::sin(patch.rotationRadians) };
			lx = dx * c + dz * s;
			lz = dz * c - dx * s;
		}

		/** 1 テクセルにおけるパッチの (重み, 値)。重み 0 なら寄与なし。 */
		[[nodiscard]] float EvaluatePatch(const TerrainPatchDesc& patch, const float x, const float z, float& outValue) noexcept
		{
			const float w{ TerrainPatchWeight(patch, x, z) };
			if (w <= 0.0f)
			{
				return 0.0f;
			}
			float value{ patch.heightValue };
			if (patch.sourceHeights != nullptr)
			{
				float lx{}, lz{};
				PatchLocal(patch, x, z, lx, lz);
				const float u{ (lx / patch.halfSizeX) * 0.5f + 0.5f };
				const float v{ (lz / patch.halfSizeZ) * 0.5f + 0.5f };
				value = value + SampleSource(patch, u, v);
			}
			outValue = value;
			return w;
		}

		/** スプラインの (重み, 値, 内側か)。閉路なら末尾→先頭のセグメントも含む。 */
		[[nodiscard]] float EvaluateSpline(const TerrainSplineDesc& spline, const float x, const float z, float& outValue, bool& outInside) noexcept
		{
			outInside = false;
			const size_t n{ spline.points.size() };
			if (n == 0)
			{
				return 0.0f;
			}
			const size_t segmentCount{ n == 1 ? 1 : (spline.closed ? n : n - 1) };
			float bestDistSq{ FLT_MAX };
			size_t bestSeg{ 0 };
			float bestT{ 0.0f };
			for (size_t s = 0; s < segmentCount; ++s)
			{
				const TerrainSplinePoint& a{ spline.points[s] };
				const TerrainSplinePoint& b{ spline.points[(s + 1) % n] };
				const float ex{ b.x - a.x };
				const float ez{ b.z - a.z };
				const float lenSq{ ex * ex + ez * ez };
				float t{ 0.0f };
				if (lenSq > 0.0f)
				{
					t = std::clamp(((x - a.x) * ex + (z - a.z) * ez) / lenSq, 0.0f, 1.0f);
				}
				const float px{ a.x + ex * t };
				const float pz{ a.z + ez * t };
				const float dx{ x - px };
				const float dz{ z - pz };
				const float distSq{ dx * dx + dz * dz };
				if (distSq < bestDistSq)
				{
					bestDistSq = distSq;
					bestSeg = s;
					bestT = t;
				}
			}
			const TerrainSplinePoint& a{ spline.points[bestSeg] };
			const TerrainSplinePoint& b{ spline.points[(bestSeg + 1) % n] };
			const float halfWidth{ a.halfWidth + (b.halfWidth - a.halfWidth) * bestT };
			const float height{ a.height + (b.height - a.height) * bestT };
			const float shoulder{ a.shoulder + (b.shoulder - a.shoulder) * bestT };
			const float drop{ a.embankmentDrop + (b.embankmentDrop - a.embankmentDrop) * bestT };
			const float dist{ std::sqrt(bestDistSq) };
			if (dist <= halfWidth)
			{
				outInside = true;
				outValue = height;
				return 1.0f;
			}
			if (shoulder > 0.0f && dist < halfWidth + shoulder)
			{
				const float s{ (dist - halfWidth) / shoulder };
				outValue = height + drop * s;
				return 1.0f - SmoothStep01(s);
			}
			return 0.0f;
		}

		inline void ApplyBlend(const TerrainPatchBlend blend, float& target, const float value, const float w) noexcept
		{
			switch (blend)
			{
			case TerrainPatchBlend::Alpha: target = target + (value - target) * w; break;
			case TerrainPatchBlend::Additive: target = target + value * w; break;
			case TerrainPatchBlend::Min: target = target + ((std::min)(target, value) - target) * w; break;
			case TerrainPatchBlend::Max: target = target + ((std::max)(target, value) - target) * w; break;
			default: break;
			}
		}

		/** priority 昇順(同値は配列順)の添字列。 */
		template <typename T>
		[[nodiscard]] std::vector<size_t> SortedByPriority(const Span<const T> items)
		{
			std::vector<size_t> order(items.size());
			std::iota(order.begin(), order.end(), size_t{ 0 });
			std::stable_sort(order.begin(), order.end(), [&](const size_t l, const size_t r) { return items[l].priority < items[r].priority; });
			return order;
		}
	}

	void RasterizeTerrainPatchPaint(const uint32_t width, const uint32_t height, const Span<const TerrainPatchDesc> patches,
		const uint8_t slot, uint8_t* field)
	{
		if (field == nullptr || width == 0 || height == 0)
		{
			return;
		}
		for (const size_t i : SortedByPriority(patches))
		{
			const TerrainPatchDesc& patch{ patches[i] };
			if (patch.paintSlot != slot)
			{
				continue;
			}
			const TerrainWorldDataRect b{ TerrainPatchBounds(patch, width, height) };
			const float value{ static_cast<float>(patch.paintValue) };
			for (uint32_t z = b.z0; z < b.z1; ++z)
			{
				for (uint32_t x = b.x0; x < b.x1; ++x)
				{
					const float w{ TerrainPatchWeight(patch, static_cast<float>(x), static_cast<float>(z)) };
					if (w <= 0.0f)
					{
						continue;
					}
					uint8_t& cell{ field[static_cast<size_t>(z) * width + x] };
					const float v{ static_cast<float>(cell) };
					float next{ v };
					switch (patch.paintBlend)
					{
					case TerrainPatchBlend::Additive: next = v + value * w; break;
					case TerrainPatchBlend::Min: next = (std::min)(v, v + (value - v) * w); break;
					case TerrainPatchBlend::Max: next = (std::max)(v, v + (value - v) * w); break;
					default: next = v + (value - v) * w; break;
					}
					cell = static_cast<uint8_t>(std::clamp(next + 0.5f, 0.0f, 255.0f));
				}
			}
		}
	}

	float TerrainPatchWeight(const TerrainPatchDesc& patch, const float x, const float z) noexcept
	{
		if (!(patch.halfSizeX > 0.0f) || !(patch.halfSizeZ > 0.0f))
		{
			return 0.0f;
		}
		float lx{}, lz{};
		PatchLocal(patch, x, z, lx, lz);
		const float falloff{ std::clamp(patch.falloff, 0.0f, 1.0f) };
		if (patch.shape == TerrainPatchShape::Circle)
		{
			const float nx{ lx / patch.halfSizeX };
			const float nz{ lz / patch.halfSizeZ };
			const float n{ std::sqrt(nx * nx + nz * nz) };
			if (n >= 1.0f)
			{
				return 0.0f;
			}
			if (falloff <= 0.0f || n <= 1.0f - falloff)
			{
				return 1.0f;
			}
			return SmoothStep01((1.0f - n) / falloff);
		}
		// 角丸矩形の符号付き距離(内側が負)。
		const float minHalf{ (std::min)(patch.halfSizeX, patch.halfSizeZ) };
		const float r{ std::clamp(patch.cornerRadius, 0.0f, minHalf) };
		const float qx{ std::abs(lx) - (patch.halfSizeX - r) };
		const float qz{ std::abs(lz) - (patch.halfSizeZ - r) };
		const float ox{ (std::max)(qx, 0.0f) };
		const float oz{ (std::max)(qz, 0.0f) };
		const float outside{ std::sqrt(ox * ox + oz * oz) };
		const float inside{ (std::min)((std::max)(qx, qz), 0.0f) };
		const float sd{ outside + inside - r };
		if (sd >= 0.0f)
		{
			return 0.0f;
		}
		const float band{ falloff * minHalf };
		if (band <= 0.0f || sd <= -band)
		{
			return 1.0f;
		}
		return SmoothStep01(-sd / band);
	}

	TerrainWorldDataRect TerrainPatchBounds(const TerrainPatchDesc& patch, const uint32_t width, const uint32_t height) noexcept
	{
		if (!(patch.halfSizeX > 0.0f) || !(patch.halfSizeZ > 0.0f))
		{
			return {};
		}
		const float c{ std::abs(std::cos(patch.rotationRadians)) };
		const float s{ std::abs(std::sin(patch.rotationRadians)) };
		float ex{}, ez{};
		if (patch.shape == TerrainPatchShape::Circle)
		{
			const float ax{ patch.halfSizeX * c }, bx{ patch.halfSizeZ * s };
			const float az{ patch.halfSizeX * s }, bz{ patch.halfSizeZ * c };
			ex = std::sqrt(ax * ax + bx * bx);
			ez = std::sqrt(az * az + bz * bz);
		}
		else
		{
			ex = patch.halfSizeX * c + patch.halfSizeZ * s;
			ez = patch.halfSizeX * s + patch.halfSizeZ * c;
		}
		return ClampBounds(patch.centerX - ex, patch.centerZ - ez, patch.centerX + ex, patch.centerZ + ez, width, height);
	}

	TerrainWorldDataRect TerrainSplineBounds(const TerrainSplineDesc& spline, const uint32_t width, const uint32_t height) noexcept
	{
		if (spline.points.empty())
		{
			return {};
		}
		float minX{ FLT_MAX }, minZ{ FLT_MAX }, maxX{ -FLT_MAX }, maxZ{ -FLT_MAX };
		for (const TerrainSplinePoint& p : spline.points)
		{
			const float reach{ (std::max)(p.halfWidth, 0.0f) + (std::max)(p.shoulder, 0.0f) };
			minX = (std::min)(minX, p.x - reach);
			maxX = (std::max)(maxX, p.x + reach);
			minZ = (std::min)(minZ, p.z - reach);
			maxZ = (std::max)(maxZ, p.z + reach);
		}
		return ClampBounds(minX, minZ, maxX, maxZ, width, height);
	}

	void RasterizeTerrainPatchLayerRect(
		const float* baseHeights, const uint32_t width, const uint32_t height,
		const Span<const TerrainPatchDesc> patches, const Span<const TerrainSplineDesc> splines, const float heightUnit,
		const uint32_t x0, const uint32_t z0, uint32_t x1, uint32_t z1,
		int16_t* outHeightDelta, uint8_t* outMaterialId, uint8_t* outWeight)
	{
		x1 = (std::min)(x1, width);
		z1 = (std::min)(z1, height);
		const TerrainWorldDataRect rect{ x0, z0, x1, z1 };
		if (rect.Empty())
		{
			return;
		}
		// AABB が矩形に交差するものだけ、priority 昇順で。
		std::vector<size_t> patchOrder{};
		for (const size_t i : SortedByPriority(patches))
		{
			if (Intersects(TerrainPatchBounds(patches[i], width, height), rect))
			{
				patchOrder.push_back(i);
			}
		}
		std::vector<size_t> splineOrder{};
		for (const size_t i : SortedByPriority(splines))
		{
			if (Intersects(TerrainSplineBounds(splines[i], width, height), rect))
			{
				splineOrder.push_back(i);
			}
		}
		const float invUnit{ heightUnit > 0.0f ? 1.0f / heightUnit : 0.0f };
		for (uint32_t z = z0; z < z1; ++z)
		{
			for (uint32_t x = x0; x < x1; ++x)
			{
				const size_t i{ static_cast<size_t>(z) * width + x };
				const float base{ baseHeights[i] };
				int16_t delta{ 0 };
				uint8_t id{ 0 };
				uint8_t weight{ 0 };
				if (!TerrainPatchIsHole(base))
				{
					const float fx{ static_cast<float>(x) };
					const float fz{ static_cast<float>(z) };
					float target{ base };
					for (const size_t p : patchOrder)
					{
						const TerrainPatchDesc& patch{ patches[p] };
						float value{};
						const float w{ EvaluatePatch(patch, fx, fz, value) };
						if (w <= 0.0f)
						{
							continue;
						}
						ApplyBlend(patch.blend, target, value, w);
						if (patch.materialId != kTerrainPatchNoMaterial)
						{
							const float mw{ w * std::clamp(patch.weightScale, 0.0f, 1.0f) };
							if (mw >= 0.5f)
							{
								id = patch.materialId;
								weight = QuantizeWeight(mw);
							}
						}
					}
					for (const size_t s : splineOrder)
					{
						const TerrainSplineDesc& spline{ splines[s] };
						float value{};
						bool inside{};
						const float w{ EvaluateSpline(spline, fx, fz, value, inside) };
						if (w <= 0.0f)
						{
							continue;
						}
						ApplyBlend(spline.blend, target, value, w);
						if (spline.materialId != kTerrainPatchNoMaterial && w >= 0.5f)
						{
							id = spline.materialId;
							weight = QuantizeWeight(w);
						}
					}
					delta = QuantizeDelta((target - base) * invUnit);
				}
				if (outHeightDelta != nullptr) outHeightDelta[i] = delta;
				if (outMaterialId != nullptr) outMaterialId[i] = id;
				if (outWeight != nullptr) outWeight[i] = weight;
			}
		}
	}

	void RasterizeTerrainPatchLayer(
		const float* baseHeights, const uint32_t width, const uint32_t height,
		const Span<const TerrainPatchDesc> patches, const Span<const TerrainSplineDesc> splines, const float heightUnit,
		int16_t* outHeightDelta, uint8_t* outMaterialId, uint8_t* outWeight)
	{
		RasterizeTerrainPatchLayerRect(baseHeights, width, height, patches, splines, heightUnit, 0, 0, width, height,
			outHeightDelta, outMaterialId, outWeight);
	}

	void RasterizeSplineMask(const uint32_t width, const uint32_t height, const Span<const TerrainSplineDesc> splines, uint8_t* outOccupancy)
	{
		std::fill(outOccupancy, outOccupancy + static_cast<size_t>(width) * height, uint8_t{ 0 });
		for (const TerrainSplineDesc& spline : splines)
		{
			const TerrainWorldDataRect b{ TerrainSplineBounds(spline, width, height) };
			for (uint32_t z = b.z0; z < b.z1; ++z)
			{
				for (uint32_t x = b.x0; x < b.x1; ++x)
				{
					float value{};
					bool inside{};
					(void)EvaluateSpline(spline, static_cast<float>(x), static_cast<float>(z), value, inside);
					if (inside)
					{
						outOccupancy[static_cast<size_t>(z) * width + x] = 1;
					}
				}
			}
		}
	}
}
