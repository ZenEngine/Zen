// 決定性: このモジュールの純関数は同 seed でバイト一致する契約なので、プロジェクト既定の /fp:fast を
// TU 単位で外す(縮約 FMA・再結合を禁止)。ProceduralLandscape.md §3.2/§4.3。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/Erosion.h>
#include <ZnCore/Math/MathUtility.h> // Math::TwoPi(円周率の正典)
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <vector>

namespace zen
{
	namespace
	{
		[[nodiscard]] inline bool IsHole(const float h) noexcept { return h >= FLT_MAX; }

		/** 整数ハッシュ(RenderCore FoliageHashCell と同じ混合。液滴の開始位置/初期方向)。 */
		[[nodiscard]] uint32_t ErosionHash(const uint32_t seed, const uint32_t index, const uint32_t salt) noexcept
		{
			uint32_t h{ seed * 0x9E3779B1u };
			h ^= index * 0x85EBCA77u;
			h = (h ^ (h >> 15)) * 0xC2B2AE3Du;
			h ^= salt * 0x27D4EB2Fu;
			h = (h ^ (h >> 13)) * 0x165667B1u;
			h ^= h >> 16;
			return h;
		}

		[[nodiscard]] inline float HashUnit(const uint32_t h) noexcept
		{
			return static_cast<float>(h >> 8) * (1.0f / 16777216.0f); // [0,1)
		}

		/** 侵食ブラシ(半径 r の円錐重み)。中心相対オフセットと未正規化重み。 */
		struct ErosionBrush final
		{
			std::vector<int32_t> dx{};
			std::vector<int32_t> dz{};
			std::vector<float> weight{};
		};

		[[nodiscard]] ErosionBrush BuildBrush(const uint32_t radius)
		{
			ErosionBrush brush{};
			const int32_t r{ static_cast<int32_t>((std::max)(radius, 1u)) };
			const float fr{ static_cast<float>(r) };
			for (int32_t z = -r; z <= r; ++z)
			{
				for (int32_t x = -r; x <= r; ++x)
				{
					const float d{ std::sqrt(static_cast<float>(x * x + z * z)) };
					const float w{ fr - d };
					if (w > 0.0f)
					{
						brush.dx.push_back(x);
						brush.dz.push_back(z);
						brush.weight.push_back(w);
					}
				}
			}
			return brush;
		}

		struct Field final
		{
			std::vector<float>& h;
			uint32_t w;
			uint32_t d;
			[[nodiscard]] float& At(const uint32_t x, const uint32_t z) const noexcept { return h[static_cast<size_t>(z) * w + x]; }
		};

		/** 4 隅が全て有効(範囲内・穴でない)か。cx,cz = セル左上。 */
		[[nodiscard]] bool CellValid(const Field& f, const int32_t cx, const int32_t cz) noexcept
		{
			if (cx < 0 || cz < 0 || cx >= static_cast<int32_t>(f.w) - 1 || cz >= static_cast<int32_t>(f.d) - 1)
			{
				return false;
			}
			const uint32_t x{ static_cast<uint32_t>(cx) }, z{ static_cast<uint32_t>(cz) };
			return !IsHole(f.At(x, z)) && !IsHole(f.At(x + 1, z)) && !IsHole(f.At(x, z + 1)) && !IsHole(f.At(x + 1, z + 1));
		}

		/** バイリニア高さと勾配(セル単位)。位置はセル内 [cx, cx+1)。 */
		void SampleHeightGradient(const Field& f, const float px, const float pz, float& outH, float& outGx, float& outGz) noexcept
		{
			const int32_t cx{ static_cast<int32_t>(std::floor(px)) };
			const int32_t cz{ static_cast<int32_t>(std::floor(pz)) };
			const float u{ px - static_cast<float>(cx) };
			const float v{ pz - static_cast<float>(cz) };
			const uint32_t x{ static_cast<uint32_t>(cx) }, z{ static_cast<uint32_t>(cz) };
			const float h00{ f.At(x, z) }, h10{ f.At(x + 1, z) }, h01{ f.At(x, z + 1) }, h11{ f.At(x + 1, z + 1) };
			outGx = (h10 - h00) * (1.0f - v) + (h11 - h01) * v;
			outGz = (h01 - h00) * (1.0f - u) + (h11 - h10) * u;
			const float top{ h00 + (h10 - h00) * u };
			const float bottom{ h01 + (h11 - h01) * u };
			outH = top + (bottom - top) * v;
		}

		/** 位置の 4 隅へバイリニア重みで amount を足す(呼び手が CellValid 済み)。 */
		void DepositAt(const Field& f, const float px, const float pz, const float amount) noexcept
		{
			const int32_t cx{ static_cast<int32_t>(std::floor(px)) };
			const int32_t cz{ static_cast<int32_t>(std::floor(pz)) };
			const float u{ px - static_cast<float>(cx) };
			const float v{ pz - static_cast<float>(cz) };
			const uint32_t x{ static_cast<uint32_t>(cx) }, z{ static_cast<uint32_t>(cz) };
			f.At(x, z) = f.At(x, z) + amount * (1.0f - u) * (1.0f - v);
			f.At(x + 1, z) = f.At(x + 1, z) + amount * u * (1.0f - v);
			f.At(x, z + 1) = f.At(x, z + 1) + amount * (1.0f - u) * v;
			f.At(x + 1, z + 1) = f.At(x + 1, z + 1) + amount * u * v;
		}

		/** ブラシで amount を削る(穴/範囲外を除いた重みで正規化 = 実際に削れた量は amount に一致)。 */
		void ErodeAt(const Field& f, const ErosionBrush& brush, const float px, const float pz, const float amount) noexcept
		{
			const int32_t cx{ static_cast<int32_t>(std::floor(px)) };
			const int32_t cz{ static_cast<int32_t>(std::floor(pz)) };
			float sum{ 0.0f };
			for (size_t i = 0; i < brush.weight.size(); ++i)
			{
				const int32_t x{ cx + brush.dx[i] }, z{ cz + brush.dz[i] };
				if (x < 0 || z < 0 || x >= static_cast<int32_t>(f.w) || z >= static_cast<int32_t>(f.d))
				{
					continue;
				}
				if (IsHole(f.At(static_cast<uint32_t>(x), static_cast<uint32_t>(z))))
				{
					continue;
				}
				sum = sum + brush.weight[i];
			}
			if (sum <= 0.0f)
			{
				return;
			}
			const float scale{ amount / sum };
			for (size_t i = 0; i < brush.weight.size(); ++i)
			{
				const int32_t x{ cx + brush.dx[i] }, z{ cz + brush.dz[i] };
				if (x < 0 || z < 0 || x >= static_cast<int32_t>(f.w) || z >= static_cast<int32_t>(f.d))
				{
					continue;
				}
				float& cell{ f.At(static_cast<uint32_t>(x), static_cast<uint32_t>(z)) };
				if (IsHole(cell))
				{
					continue;
				}
				cell = cell - brush.weight[i] * scale;
			}
		}

		void SimulateDroplet(const Field& f, const ErosionBrush& brush, const float spacing, const TerrainErosionParams& p, const uint32_t index) noexcept
		{
			float px{ HashUnit(ErosionHash(p.seed, index, 1)) * static_cast<float>(f.w - 1) };
			float pz{ HashUnit(ErosionHash(p.seed, index, 2)) * static_cast<float>(f.d - 1) };
			float dx{ 0.0f }, dz{ 0.0f };
			float speed{ p.initialSpeed };
			float water{ p.initialWater };
			float sediment{ 0.0f };
			const float invSpacing{ spacing > 0.0f ? 1.0f / spacing : 1.0f };
			if (!CellValid(f, static_cast<int32_t>(std::floor(px)), static_cast<int32_t>(std::floor(pz))))
			{
				return;
			}
			for (uint32_t life = 0; life < p.maxLifetime; ++life)
			{
				float h0{}, gx{}, gz{};
				SampleHeightGradient(f, px, pz, h0, gx, gz);
				dx = dx * p.inertia - gx * (1.0f - p.inertia);
				dz = dz * p.inertia - gz * (1.0f - p.inertia);
				const float len{ std::sqrt(dx * dx + dz * dz) };
				if (len > 0.0f)
				{
					dx = dx / len;
					dz = dz / len;
				}
				else
				{
					const float a{ HashUnit(ErosionHash(p.seed, index, 16 + life)) * Math::TwoPi };
					dx = std::cos(a);
					dz = std::sin(a);
				}
				const float nx{ px + dx };
				const float nz{ pz + dz };
				if (!CellValid(f, static_cast<int32_t>(std::floor(nx)), static_cast<int32_t>(std::floor(nz))))
				{
					DepositAt(f, px, pz, sediment); // 場外/穴 = 最後の有効位置へ置いて終了
					return;
				}
				float h1{}, ngx{}, ngz{};
				SampleHeightGradient(f, nx, nz, h1, ngx, ngz);
				const float dh{ h1 - h0 };
				const float capacity{ (std::max)(-dh * invSpacing, p.minSedimentCapacity) * speed * water * p.sedimentCapacityFactor };
				if (sediment > capacity || dh > 0.0f)
				{
					const float amount{ dh > 0.0f ? (std::min)(dh, sediment) : (sediment - capacity) * p.depositSpeed };
					sediment = sediment - amount;
					DepositAt(f, px, pz, amount);
				}
				else
				{
					const float amount{ (std::min)((capacity - sediment) * p.erodeSpeed, -dh) };
					sediment = sediment + amount;
					ErodeAt(f, brush, px, pz, amount);
				}
				speed = std::sqrt((std::max)(speed * speed - dh * p.gravity, 0.0f));
				water = water * (1.0f - p.evaporateSpeed);
				px = nx;
				pz = nz;
			}
			DepositAt(f, px, pz, sediment); // 寿命切れ
		}

		void ThermalPass(const Field& f, std::vector<float>& delta, const float spacing, const TerrainErosionParams& p) noexcept
		{
			constexpr int32_t kDx[8]{ -1, 0, 1, -1, 1, -1, 0, 1 };
			constexpr int32_t kDz[8]{ -1, -1, -1, 0, 0, 1, 1, 1 };
			const float talusOrtho{ p.thermalTalusTan * spacing };
			const float talusDiag{ talusOrtho * 1.41421356f };
			std::fill(delta.begin(), delta.end(), 0.0f);
			for (uint32_t z = 0; z < f.d; ++z)
			{
				for (uint32_t x = 0; x < f.w; ++x)
				{
					const float h{ f.At(x, z) };
					if (IsHole(h))
					{
						continue;
					}
					float excess[8]{};
					float sum{ 0.0f }, maxExcess{ 0.0f };
					for (uint32_t n = 0; n < 8; ++n)
					{
						const int32_t nx{ static_cast<int32_t>(x) + kDx[n] }, nz{ static_cast<int32_t>(z) + kDz[n] };
						if (nx < 0 || nz < 0 || nx >= static_cast<int32_t>(f.w) || nz >= static_cast<int32_t>(f.d))
						{
							continue;
						}
						const float hn{ f.At(static_cast<uint32_t>(nx), static_cast<uint32_t>(nz)) };
						if (IsHole(hn))
						{
							continue;
						}
						const bool diag{ kDx[n] != 0 && kDz[n] != 0 };
						const float e{ (h - hn) - (diag ? talusDiag : talusOrtho) };
						if (e > 0.0f)
						{
							excess[n] = e;
							sum = sum + e;
							maxExcess = (std::max)(maxExcess, e);
						}
					}
					if (sum <= 0.0f)
					{
						continue;
					}
					const float move{ p.thermalRate * 0.5f * maxExcess };
					const size_t self{ static_cast<size_t>(z) * f.w + x };
					for (uint32_t n = 0; n < 8; ++n)
					{
						if (excess[n] <= 0.0f)
						{
							continue;
						}
						const float amount{ move * (excess[n] / sum) };
						const size_t ni{ static_cast<size_t>(static_cast<int32_t>(z) + kDz[n]) * f.w + static_cast<size_t>(static_cast<int32_t>(x) + kDx[n]) };
						delta[ni] = delta[ni] + amount;
						delta[self] = delta[self] - amount;
					}
				}
			}
			for (size_t i = 0; i < f.h.size(); ++i)
			{
				if (!IsHole(f.h[i]))
				{
					f.h[i] = f.h[i] + delta[i];
				}
			}
		}

		[[nodiscard]] inline uint8_t QuantizeUnit(const float v) noexcept
		{
			return static_cast<uint8_t>(static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f));
		}
	}

	void SimulateTerrainErosion(
		const float* heights, const uint32_t width, const uint32_t height, const float spacing, const TerrainErosionParams& params,
		float* outHeights, uint8_t* outWear, uint8_t* outDeposition)
	{
		const size_t count{ static_cast<size_t>(width) * height };
		std::vector<float> work(heights, heights + count);
		const Field field{ work, width, height };
		if (width >= 2 && height >= 2)
		{
			const ErosionBrush brush{ BuildBrush(params.erosionRadius) };
			for (uint32_t i = 0; i < params.dropletCount; ++i)
			{
				SimulateDroplet(field, brush, spacing, params, i);
			}
			std::vector<float> delta(count);
			for (uint32_t it = 0; it < params.thermalIterations; ++it)
			{
				ThermalPass(field, delta, spacing, params);
			}
		}
		if (outWear != nullptr || outDeposition != nullptr)
		{
			const float maxChange{ ErosionChangeMetric(heights, work.data(), count) };
			const float inv{ maxChange > 0.0f ? 1.0f / maxChange : 0.0f };
			for (size_t i = 0; i < count; ++i)
			{
				const bool hole{ IsHole(heights[i]) };
				const float d{ hole ? 0.0f : work[i] - heights[i] };
				if (outWear != nullptr) outWear[i] = QuantizeUnit((std::max)(-d, 0.0f) * inv);
				if (outDeposition != nullptr) outDeposition[i] = QuantizeUnit((std::max)(d, 0.0f) * inv);
			}
		}
		std::copy(work.begin(), work.end(), outHeights);
	}

	void ErosionToLayerDelta(const float* before, const float* after, const size_t count, const float heightUnit, int16_t* outDelta) noexcept
	{
		const float invUnit{ heightUnit > 0.0f ? 1.0f / heightUnit : 0.0f };
		for (size_t i = 0; i < count; ++i)
		{
			if (IsHole(before[i]) || IsHole(after[i]))
			{
				outDelta[i] = 0;
				continue;
			}
			const float d{ (after[i] - before[i]) * invUnit };
			const float rounded{ d + (d >= 0.0f ? 0.5f : -0.5f) };
			const float clamped{ std::clamp(rounded, -32768.0f, 32767.0f) };
			outDelta[i] = static_cast<int16_t>(static_cast<int32_t>(clamped));
		}
	}

	float ErosionChangeMetric(const float* before, const float* after, const size_t count) noexcept
	{
		float m{ 0.0f };
		for (size_t i = 0; i < count; ++i)
		{
			if (IsHole(before[i]) || IsHole(after[i]))
			{
				continue;
			}
			m = (std::max)(m, std::abs(after[i] - before[i]));
		}
		return m;
	}
}
