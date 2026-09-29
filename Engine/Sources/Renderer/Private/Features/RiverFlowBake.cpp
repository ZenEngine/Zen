#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRenderer/RiverFeature.h> // RiverRibbonSample
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>

namespace zen
{
	namespace
	{
		constexpr float kNaN{ std::numeric_limits<float>::quiet_NaN() };

		// D2Q9(Zhou 2004 の番号付け): 0 = 静止、奇数 = 軸、偶数 = 斜め。反対向き = (α − 1 + 4) mod 8 + 1。
		constexpr int kEx[9]{ 0, 1, 1, 0, -1, -1, -1, 0, 1 };
		constexpr int kEz[9]{ 0, 0, 1, 1, 1, 0, -1, -1, -1 };
		constexpr int kOpposite[9]{ 0, 5, 6, 7, 8, 1, 2, 3, 4 };

		[[nodiscard]] float Cross2(const float ax, const float az, const float bx, const float bz) noexcept
		{
			return ax * bz - az * bx;
		}

		/**
		* 四辺形 a(0,0) b(1,0) c(1,1) d(0,1) の双一次写像の逆(帯メッシュの 1 区画 = 描画の三角形とほぼ同じ写像)。
		* 内側なら (s, t) を返す。
		*/
		[[nodiscard]] bool InverseBilinear(const float px, const float pz, const float ax, const float az, const float bx, const float bz,
			const float cx, const float cz, const float dx, const float dz, float& outS, float& outT) noexcept
		{
			const float ex{ bx - ax }, ez{ bz - az };
			const float fx{ dx - ax }, fz{ dz - az };
			const float gx{ ax - bx + cx - dx }, gz{ az - bz + cz - dz };
			const float hx{ px - ax }, hz{ pz - az };
			const float k2{ Cross2(gx, gz, fx, fz) };
			const float k1{ Cross2(ex, ez, fx, fz) + Cross2(hx, hz, gx, gz) };
			const float k0{ Cross2(hx, hz, ex, ez) };
			const auto solveS{ [&](const float t, float& s) {
				const float denomX{ ex + gx * t }, denomZ{ ez + gz * t };
				if (std::fabs(denomX) >= std::fabs(denomZ))
				{
					if (std::fabs(denomX) < 1.0e-12f) return false;
					s = (hx - fx * t) / denomX;
				}
				else
				{
					s = (hz - fz * t) / denomZ;
				}
				return true;
			} };
			constexpr float kEps{ 1.0e-5f };
			const auto inside{ [](const float s, const float t) {
				return s >= -kEps && s <= 1.0f + kEps && t >= -kEps && t <= 1.0f + kEps;
			} };
			float s{}, t{};
			if (std::fabs(k2) < 1.0e-7f * (std::fabs(k1) + 1.0e-12f))
			{
				// 向かい合う辺が平行(平行四辺形)= 1 次式。
				if (std::fabs(k1) < 1.0e-12f) return false;
				t = -k0 / k1;
				if (!solveS(t, s) || !inside(s, t)) return false;
			}
			else
			{
				// k2 t² + k1 t + k0 = 0。台形に近い区画は k2 が小さく、素の解の公式は桁落ちする = 安定形(q = −(k1 + sign(k1)·√D)/2)。
				float w{ k1 * k1 - 4.0f * k0 * k2 };
				if (w < 0.0f) return false;
				w = std::sqrt(w);
				const float q{ -0.5f * (k1 + (k1 >= 0.0f ? w : -w)) };
				const float roots[2]{ q / k2, std::fabs(q) > 1.0e-20f ? k0 / q : q / k2 };
				bool found{ false };
				for (const float root : roots)
				{
					float candidate{};
					if (solveS(root, candidate) && inside(candidate, root))
					{
						t = root;
						s = candidate;
						found = true;
						break;
					}
				}
				if (!found) return false;
			}
			outS = std::clamp(s, 0.0f, 1.0f);
			outT = std::clamp(t, 0.0f, 1.0f);
			return true;
		}

		struct SectionFrame final
		{
			float cx, cy, cz;
			float dirX, dirZ;
			float halfWidth;
			float distance;
		};

		[[nodiscard]] std::vector<SectionFrame> MakeFrames(const Span<const RiverRibbonSample> samples)
		{
			std::vector<SectionFrame> frames{};
			frames.reserve(samples.size());
			float lastX{ 1.0f }, lastZ{ 0.0f };
			for (const RiverRibbonSample& sample : samples)
			{
				float fx{ sample.flowDir.GetX() }, fz{ sample.flowDir.GetZ() };
				const float len{ std::sqrt(fx * fx + fz * fz) };
				if (len > 1.0e-6f) { fx /= len; fz /= len; } else { fx = lastX; fz = lastZ; }
				lastX = fx;
				lastZ = fz;
				frames.push_back(SectionFrame{ sample.position.GetX(), sample.position.GetY(), sample.position.GetZ(), fx, fz,
					(std::max)(sample.halfWidth, 0.0f), sample.distance });
			}
			return frames;
		}

		/** clamp 関数(講演: (min(τmax, I) − min(τmin, I)) / (τmax − τmin))。 */
		[[nodiscard]] float FoamClamp(const float value, const float lo, const float hi) noexcept
		{
			if (!(hi > lo)) return value >= hi ? 1.0f : 0.0f;
			return ((std::min)(hi, value) - (std::min)(lo, value)) / (hi - lo);
		}

		[[nodiscard]] uint64_t Fnv1a(uint64_t hash, const void* data, const size_t bytes) noexcept
		{
			const auto* p{ static_cast<const uint8_t*>(data) };
			for (size_t i = 0; i < bytes; ++i)
			{
				hash ^= p[i];
				hash *= 1099511628211ull;
			}
			return hash;
		}
	}

	void RiverFlowDomain::CellCenter(const uint32_t cell, float& outX, float& outZ) const noexcept
	{
		const uint32_t coord{ tileCoord[cell >> (2 * kTileShift)] };
		const uint32_t local{ cell & (kTileCells - 1) };
		const uint32_t x{ ((coord & 0xFFFFu) << kTileShift) + (local & (kTileSize - 1)) };
		const uint32_t z{ ((coord >> 16) << kTileShift) + (local >> kTileShift) };
		outX = originX + (static_cast<float>(x) + 0.5f) * cellSize;
		outZ = originZ + (static_cast<float>(z) + 0.5f) * cellSize;
	}

	int32_t RiverFlowDomain::CellAt(const int32_t x, const int32_t z) const noexcept
	{
		if (x < 0 || z < 0 || x >= static_cast<int32_t>(cellsX) || z >= static_cast<int32_t>(cellsZ))
		{
			return -1;
		}
		const int32_t slot{ tileSlot[static_cast<size_t>(z >> kTileShift) * tilesX + static_cast<size_t>(x >> kTileShift)] };
		if (slot < 0)
		{
			return -1;
		}
		return slot * static_cast<int32_t>(kTileCells) + ((z & static_cast<int32_t>(kTileSize - 1)) << kTileShift)
			+ (x & static_cast<int32_t>(kTileSize - 1));
	}

	uint64_t RiverFlowDomain::Hash() const noexcept
	{
		uint64_t hash{ 14695981039346656037ull };
		const float header[5]{ originX, originZ, cellSize, length, fallbackDepth };
		hash = Fnv1a(hash, header, sizeof(header));
		const uint32_t dims[2]{ cellsX, cellsZ };
		hash = Fnv1a(hash, dims, sizeof(dims));
		hash = Fnv1a(hash, tileCoord.data(), tileCoord.size() * sizeof(uint32_t));
		hash = Fnv1a(hash, surface.data(), surface.size() * sizeof(float));
		hash = Fnv1a(hash, bed.data(), bed.size() * sizeof(float));
		hash = Fnv1a(hash, along.data(), along.size() * sizeof(float));
		return hash;
	}

	RiverFlowDomain PlanRiverFlowDomain(const Span<const RiverRibbonSample> samples, const RiverFlowBakeSettings& settings,
		const float fallbackDepth)
	{
		RiverFlowDomain domain{};
		if (samples.size() < 2)
		{
			return domain;
		}
		const std::vector<SectionFrame> frames{ MakeFrames(samples) };
		float maxHalf{ 0.0f };
		float minX{ FLT_MAX }, minZ{ FLT_MAX }, maxX{ -FLT_MAX }, maxZ{ -FLT_MAX };
		double area{ 0.0 };
		for (size_t i = 0; i < frames.size(); ++i)
		{
			const SectionFrame& f{ frames[i] };
			maxHalf = (std::max)(maxHalf, f.halfWidth);
			for (const float side : { -1.0f, 1.0f })
			{
				const float x{ f.cx + f.dirZ * side * f.halfWidth };
				const float z{ f.cz - f.dirX * side * f.halfWidth };
				minX = (std::min)(minX, x); maxX = (std::max)(maxX, x);
				minZ = (std::min)(minZ, z); maxZ = (std::max)(maxZ, z);
			}
			if (i > 0)
			{
				const SectionFrame& p{ frames[i - 1] };
				const float seg{ std::hypot(f.cx - p.cx, f.cz - p.cz) };
				area += static_cast<double>(seg) * (p.halfWidth + f.halfWidth);
			}
		}
		if (!(maxHalf > 1.0e-3f) || !(area > 0.0))
		{
			return domain;
		}
		float cellSize{ std::clamp(2.0f * maxHalf / (std::max)(settings.cellsAcross, 1.0f), settings.minCellSize, settings.maxCellSize) };
		const double budget{ static_cast<double>((std::max)(settings.maxCells, 64u)) };
		if (area / (static_cast<double>(cellSize) * cellSize) > budget)
		{
			cellSize = static_cast<float>(std::sqrt(area / budget));
		}
		domain.cellSize = cellSize;
		domain.originX = minX - 2.0f * cellSize;
		domain.originZ = minZ - 2.0f * cellSize;
		domain.cellsX = static_cast<uint32_t>(std::ceil((maxX - domain.originX) / cellSize)) + 2u;
		domain.cellsZ = static_cast<uint32_t>(std::ceil((maxZ - domain.originZ) / cellSize)) + 2u;
		domain.tilesX = (domain.cellsX + RiverFlowDomain::kTileSize - 1) >> RiverFlowDomain::kTileShift;
		domain.tilesZ = (domain.cellsZ + RiverFlowDomain::kTileSize - 1) >> RiverFlowDomain::kTileShift;
		domain.tileSlot.assign(static_cast<size_t>(domain.tilesX) * domain.tilesZ, -1);
		domain.length = frames.back().distance;
		domain.maxHalfWidth = maxHalf;
		domain.fallbackDepth = (std::max)(fallbackDepth, settings.minDepth);

		// 区画ごとの AABB(セル)。タイル確保 → セル分類の 2 回で使う。
		struct QuadBounds final { int32_t x0, z0, x1, z1; };
		std::vector<QuadBounds> bounds(frames.size() - 1);
		for (size_t k = 0; k + 1 < frames.size(); ++k)
		{
			float qMinX{ FLT_MAX }, qMinZ{ FLT_MAX }, qMaxX{ -FLT_MAX }, qMaxZ{ -FLT_MAX };
			for (size_t j = k; j <= k + 1; ++j)
			{
				const SectionFrame& f{ frames[j] };
				for (const float side : { -1.0f, 1.0f })
				{
					const float x{ f.cx + f.dirZ * side * f.halfWidth };
					const float z{ f.cz - f.dirX * side * f.halfWidth };
					qMinX = (std::min)(qMinX, x); qMaxX = (std::max)(qMaxX, x);
					qMinZ = (std::min)(qMinZ, z); qMaxZ = (std::max)(qMaxZ, z);
				}
			}
			QuadBounds& b{ bounds[k] };
			b.x0 = (std::max)(static_cast<int32_t>(std::floor((qMinX - domain.originX) / cellSize)) - 1, 0);
			b.z0 = (std::max)(static_cast<int32_t>(std::floor((qMinZ - domain.originZ) / cellSize)) - 1, 0);
			b.x1 = (std::min)(static_cast<int32_t>(std::ceil((qMaxX - domain.originX) / cellSize)) + 1, static_cast<int32_t>(domain.cellsX) - 1);
			b.z1 = (std::min)(static_cast<int32_t>(std::ceil((qMaxZ - domain.originZ) / cellSize)) + 1, static_cast<int32_t>(domain.cellsZ) - 1);
			for (int32_t tz = b.z0 >> RiverFlowDomain::kTileShift; tz <= (b.z1 >> RiverFlowDomain::kTileShift); ++tz)
			{
				for (int32_t tx = b.x0 >> RiverFlowDomain::kTileShift; tx <= (b.x1 >> RiverFlowDomain::kTileShift); ++tx)
				{
					int32_t& slot{ domain.tileSlot[static_cast<size_t>(tz) * domain.tilesX + static_cast<size_t>(tx)] };
					if (slot < 0)
					{
						slot = static_cast<int32_t>(domain.tileCoord.size());
						domain.tileCoord.push_back((static_cast<uint32_t>(tz) << 16) | static_cast<uint32_t>(tx));
					}
				}
			}
		}
		const size_t cellCount{ domain.tileCoord.size() * RiverFlowDomain::kTileCells };
		domain.surface.assign(cellCount, kNaN);
		domain.bed.assign(cellCount, kNaN);
		domain.along.assign(cellCount, 0.0f);
		domain.dirX.assign(cellCount, 1.0f);
		domain.dirZ.assign(cellCount, 0.0f);
		std::vector<float> bestAcross(cellCount, FLT_MAX);
		for (size_t k = 0; k + 1 < frames.size(); ++k)
		{
			const SectionFrame& f0{ frames[k] };
			const SectionFrame& f1{ frames[k + 1] };
			// a = 断面 k の u = −1(−right)、b = u = +1、c = 断面 k+1 の +1、d = −1(RiverFeature::BuildRibbon と同じ right)。
			const float ax{ f0.cx - f0.dirZ * f0.halfWidth }, az{ f0.cz + f0.dirX * f0.halfWidth };
			const float bx{ f0.cx + f0.dirZ * f0.halfWidth }, bz{ f0.cz - f0.dirX * f0.halfWidth };
			const float cx{ f1.cx + f1.dirZ * f1.halfWidth }, cz{ f1.cz - f1.dirX * f1.halfWidth };
			const float dx{ f1.cx - f1.dirZ * f1.halfWidth }, dz{ f1.cz + f1.dirX * f1.halfWidth };
			const QuadBounds& b{ bounds[k] };
			for (int32_t z = b.z0; z <= b.z1; ++z)
			{
				for (int32_t x = b.x0; x <= b.x1; ++x)
				{
					const int32_t cell{ domain.CellAt(x, z) };
					if (cell < 0) continue;
					const float px{ domain.originX + (static_cast<float>(x) + 0.5f) * cellSize };
					const float pz{ domain.originZ + (static_cast<float>(z) + 0.5f) * cellSize };
					float s{}, t{};
					if (!InverseBilinear(px, pz, ax, az, bx, bz, cx, cz, dx, dz, s, t)) continue;
					const float across{ std::fabs(2.0f * s - 1.0f) };
					if (across >= bestAcross[static_cast<size_t>(cell)]) continue; // 急カーブの重なりは中心に近い区画
					bestAcross[static_cast<size_t>(cell)] = across;
					float dirX{ f0.dirX + (f1.dirX - f0.dirX) * t }, dirZ{ f0.dirZ + (f1.dirZ - f0.dirZ) * t };
					const float len{ std::sqrt(dirX * dirX + dirZ * dirZ) };
					if (len > 1.0e-6f) { dirX /= len; dirZ /= len; } else { dirX = f0.dirX; dirZ = f0.dirZ; }
					domain.surface[static_cast<size_t>(cell)] = f0.cy + (f1.cy - f0.cy) * t;
					domain.along[static_cast<size_t>(cell)] = f0.distance + (f1.distance - f0.distance) * t;
					domain.dirX[static_cast<size_t>(cell)] = dirX;
					domain.dirZ[static_cast<size_t>(cell)] = dirZ;
				}
			}
		}
		return domain;
	}

	RiverFlowField SolveRiverFlow(const RiverFlowDomain& domain, const RiverFlowBakeSettings& settings, const std::atomic<bool>* cancel)
	{
		RiverFlowField field{};
		const uint32_t n{ domain.CellCount() };
		if (n == 0)
		{
			return field;
		}
		const float cellSize{ domain.cellSize };
		field.velocityX.assign(n, 0.0f);
		field.velocityZ.assign(n, 0.0f);
		field.foam.assign(n, 0.0f);
		field.foamShear.assign(n, 0.0f);
		field.foamSteep.assign(n, 0.0f);
		field.depth.assign(n, 0.0f);
		field.elevation.assign(n, 0.0f);
		field.cells.assign(n, RiverFlowCell::Solid);

		// ---- セルの分類と静水深(格子単位 = 水深 / セル幅。水平と同じ長さの単位)----
		std::vector<float> restH(n, 0.0f);
		float maxRest{ 0.0f };
		const float edge{ 1.5f * cellSize };
		for (uint32_t i = 0; i < n; ++i)
		{
			const float surface{ domain.surface[i] };
			if (std::isnan(surface)) continue;
			const float bed{ domain.bed[i] };
			const float depth{ std::isnan(bed) ? domain.fallbackDepth : surface - bed };
			if (!(depth >= settings.minDepth)) continue;
			const float along{ domain.along[i] };
			field.cells[i] = along < edge ? RiverFlowCell::Inflow
				: (along > domain.length - edge ? RiverFlowCell::Outflow : RiverFlowCell::Fluid);
			field.depth[i] = depth;
			restH[i] = (std::max)(depth, settings.depthFloor) / cellSize;
			maxRest = (std::max)(maxRest, restH[i]);
			++field.fluidCells;
		}
		if (field.fluidCells == 0)
		{
			return field;
		}

		// ---- 隣接表(α = 1..8。固体 / 格納外 = -1)----
		std::vector<int32_t> neighbour(static_cast<size_t>(n) * 8, -1);
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			float cx{}, cz{};
			domain.CellCenter(i, cx, cz);
			const int32_t x{ static_cast<int32_t>(std::floor((cx - domain.originX) / cellSize)) };
			const int32_t z{ static_cast<int32_t>(std::floor((cz - domain.originZ) / cellSize)) };
			for (int a = 1; a < 9; ++a)
			{
				const int32_t j{ domain.CellAt(x + kEx[a], z + kEz[a]) };
				if (j >= 0 && field.cells[static_cast<size_t>(j)] != RiverFlowCell::Solid)
				{
					neighbour[static_cast<size_t>(i) * 8 + static_cast<size_t>(a - 1)] = j;
				}
			}
		}

		// ---- 定数(格子単位: e = Δx = Δt = 1)----
		const float uIn{ std::clamp(settings.inflowSpeed, 0.005f, 0.2f) };
		const float froude{ std::clamp(settings.inflowFroude, 0.05f, 0.8f) };
		const float g{ (uIn / froude) * (uIn / froude) / maxRest };
		const float tau{ (std::max)(settings.relaxationTau, 0.505f) };
		// セルごとの緩和時間: 浅い所ほど粘性を足す(浅水の水際は底面摩擦が効く所なのに、低粘性の LBM では曲がりの内側の浅瀬が
		// 最も速くなり、その下流に長い逆流帯ができる)。
		std::vector<float> invTauCell(n, 1.0f / tau);
		const float cb{ (std::max)(settings.bedFriction, 0.0f) };
		const float widthCells{ 2.0f * domain.maxHalfWidth / cellSize };
		const float lengthCells{ domain.length / cellSize };
		const float transitCells{ (std::max)(settings.transitWidths * widthCells, settings.transitLengths * lengthCells) };
		const uint32_t steps{ std::clamp(static_cast<uint32_t>(transitCells / uIn), settings.minSteps,
			(std::max)(settings.maxSteps, settings.minSteps)) };
		// 後半の時間平均 = 出力の流れと泡の入力(起動時の過渡で立った重力波(スロッシング)は摩擦が小さく減衰しない。
		// 瞬時値で泡を作ると水路じゅうが「砕け」になる。平均すれば往復する波は消え、曲がりの水面上昇や障害物の
		// 前後の段差のような定常な形だけが残る)。
		const uint32_t averageStart{ static_cast<uint32_t>(static_cast<float>(steps) * std::clamp(settings.averageStartFraction, 0.0f, 0.95f)) };

		const auto equilibrium{ [g](const float h, const float ux, const float uz, float* out) {
			const float uu{ ux * ux + uz * uz };
			const float gh2{ g * h * h };
			out[0] = h - 5.0f * gh2 / 6.0f - 2.0f * h * uu / 3.0f;
			for (int a = 1; a < 9; ++a)
			{
				const float eu{ static_cast<float>(kEx[a]) * ux + static_cast<float>(kEz[a]) * uz };
				out[a] = (a & 1) != 0
					? gh2 / 6.0f + h * eu / 3.0f + h * eu * eu / 2.0f - h * uu / 6.0f
					: gh2 / 24.0f + h * eu / 12.0f + h * eu * eu / 8.0f - h * uu / 24.0f;
			}
		} };

		// ---- 初期状態: 静水深 + 中心線方向の流入速度(浅いほど遅い = √(h / hmax)。岸の浅瀬でフルード数を超えない)----
		std::vector<float> inflow(n, 0.0f);
		std::vector<float> f(static_cast<size_t>(n) * 9, 0.0f);
		std::vector<float> fNext(static_cast<size_t>(n) * 9, 0.0f);
		std::vector<float> h(n, 0.0f), ux(n, 0.0f), uz(n, 0.0f);
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			inflow[i] = uIn * std::sqrt(restH[i] / maxRest);
			h[i] = restH[i];
			ux[i] = inflow[i] * domain.dirX[i];
			uz[i] = inflow[i] * domain.dirZ[i];
			equilibrium(h[i], ux[i], uz[i], &f[static_cast<size_t>(i) * 9]);
		}

		// 駆動力(格子単位の加速度)。初期値 = 最深部の一様流の底面摩擦に見合う分。
		const float halfLengthCells{ (std::max)(0.5f * domain.length / cellSize, 1.0f) };
		constexpr float kDriveRate{ 0.002f };
		float drive{ cb * uIn * uIn / maxRest };
		std::vector<double> sumH(n, 0.0), sumUx(n, 0.0), sumUz(n, 0.0);
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			const float shallow{ std::clamp(1.0f - restH[i] / maxRest, 0.0f, 1.0f) };
			invTauCell[i] = 1.0f / (tau + (std::max)(settings.shallowViscosity, 0.0f) * shallow);
		}
		uint64_t clampedCount{ 0 }, clampedSamples{ 0 };
		uint32_t averaged{ 0 };
		uint32_t resets{ 0 };
		float feq[9];
		for (uint32_t step = 0; step < steps; ++step)
		{
			if (cancel != nullptr && (step & 31u) == 0 && cancel->load(std::memory_order_relaxed))
			{
				field.cancelled = true;
				return field;
			}
			// ---- 駆動力: 伸ばした座標で消した水面勾配の代わり(g·S を中心線方向へ)。流入(流速・水深固定)と下流端
			//      (水深固定)だけだと、摩擦に見合う水頭が上流に溜まって全体が傾く(= 砕けの泡が一様に出る)。
			//      上流半分と下流半分の平均水面差(大域の勾配)が 0 になるよう積分で駆動力を決める ----
			{
				double upSum{ 0.0 }, downSum{ 0.0 };
				uint32_t upCount{ 0 }, downCount{ 0 };
				for (uint32_t i = 0; i < n; ++i)
				{
					if (field.cells[i] != RiverFlowCell::Fluid) continue;
					const double eta{ static_cast<double>(h[i] - restH[i]) };
					if (domain.along[i] < 0.5f * domain.length) { upSum += eta; ++upCount; } else { downSum += eta; ++downCount; }
				}
				if (upCount > 0 && downCount > 0)
				{
					const float slope{ static_cast<float>(upSum / upCount - downSum / downCount) / halfLengthCells };
					drive = (std::max)(drive + kDriveRate * g * slope, 0.0f);
				}
			}

			// ---- 衝突 + 流し(固体へ向かう分は半格子 bounce-back = 滑りなし壁)----
			std::fill(fNext.begin(), fNext.end(), 0.0f);
			for (uint32_t i = 0; i < n; ++i)
			{
				if (field.cells[i] == RiverFlowCell::Solid) continue;
				const size_t base{ static_cast<size_t>(i) * 9 };
				equilibrium(h[i], ux[i], uz[i], feq);
				const float invTau{ invTauCell[i] };
				const float speed{ std::sqrt(ux[i] * ux[i] + uz[i] * uz[i]) };
				const float frictionX{ -cb * ux[i] * speed + h[i] * drive * domain.dirX[i] };
				const float frictionZ{ -cb * uz[i] * speed + h[i] * drive * domain.dirZ[i] };
				const float zb{ -restH[i] };
				for (int a = 0; a < 9; ++a)
				{
					float post{ f[base + static_cast<size_t>(a)] - (f[base + static_cast<size_t>(a)] - feq[a]) * invTau };
					if (a != 0)
					{
						const int32_t j{ neighbour[static_cast<size_t>(i) * 8 + static_cast<size_t>(a - 1)] };
						// 外力(Zhou の中心評価): 川底勾配 −g h̄ Δzb(eα 方向)+ 底面摩擦。係数 1/6 = Δt / (6 e²)。
						float force{ static_cast<float>(kEx[a]) * frictionX + static_cast<float>(kEz[a]) * frictionZ };
						if (j >= 0)
						{
							const float hBar{ 0.5f * (h[i] + h[static_cast<size_t>(j)]) };
							force += -g * hBar * (-restH[static_cast<size_t>(j)] - zb);
						}
						post += force / 6.0f;
						if (j >= 0)
						{
							fNext[static_cast<size_t>(j) * 9 + static_cast<size_t>(a)] += post;
						}
						else
						{
							fNext[base + static_cast<size_t>(kOpposite[a])] += post;
						}
					}
					else
					{
						fNext[base] += post;
					}
				}
			}
			f.swap(fNext);

			// ---- 巨視量 + 境界(上流 = 流入速度固定・下流 = 水深固定)+ 安定化(講演: 違反したら流速を clamp)----
			for (uint32_t i = 0; i < n; ++i)
			{
				const RiverFlowCell type{ field.cells[i] };
				if (type == RiverFlowCell::Solid) continue;
				float* fi{ &f[static_cast<size_t>(i) * 9] };
				if (type == RiverFlowCell::Inflow)
				{
					h[i] = restH[i];
					ux[i] = inflow[i] * domain.dirX[i];
					uz[i] = inflow[i] * domain.dirZ[i];
					equilibrium(h[i], ux[i], uz[i], fi);
					continue;
				}
				float hi{ 0.0f }, mx{ 0.0f }, mz{ 0.0f };
				for (int a = 0; a < 9; ++a)
				{
					hi += fi[a];
					mx += static_cast<float>(kEx[a]) * fi[a];
					mz += static_cast<float>(kEz[a]) * fi[a];
				}
				bool reset{ false };
				if (!std::isfinite(hi) || !std::isfinite(mx) || !std::isfinite(mz) || hi < 0.1f * restH[i])
				{
					hi = restH[i];
					mx = mz = 0.0f;
					reset = true;
					++resets;
				}
				float vx{ mx / hi }, vz{ mz / hi };
				const float speed{ std::sqrt(vx * vx + vz * vz) };
				const float limit{ (std::min)(0.3f, 0.9f * std::sqrt(g * hi)) }; // 格子音速・フルード数 < 1
				if (speed > limit)
				{
					vx *= limit / speed;
					vz *= limit / speed;
					reset = true;
					clampedCount += step >= averageStart && type == RiverFlowCell::Fluid ? 1u : 0u;
				}
				clampedSamples += step >= averageStart && type == RiverFlowCell::Fluid ? 1u : 0u;
				if (type == RiverFlowCell::Outflow)
				{
					hi = restH[i]; // 下流端 = 水深固定・流速は流れのまま
					reset = true;
				}
				h[i] = hi;
				ux[i] = vx;
				uz[i] = vz;
				if (reset)
				{
					equilibrium(hi, vx, vz, fi);
				}
			}

			// ---- 後半の時間平均 ----
			if (step < averageStart) continue;
			for (uint32_t i = 0; i < n; ++i)
			{
				if (field.cells[i] == RiverFlowCell::Solid) continue;
				sumH[i] += h[i];
				sumUx[i] += ux[i];
				sumUz[i] += uz[i];
			}
			++averaged;
		}
		const double invAveraged{ averaged > 0 ? 1.0 / averaged : 1.0 };
		double alongSum{ 0.0 }, speedSum{ 0.0 };
		uint32_t alongCount{ 0 };
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			if (averaged > 0)
			{
				h[i] = static_cast<float>(sumH[i] * invAveraged);
				ux[i] = static_cast<float>(sumUx[i] * invAveraged);
				uz[i] = static_cast<float>(sumUz[i] * invAveraged);
			}
			if (field.cells[i] == RiverFlowCell::Fluid)
			{
				alongSum += static_cast<double>(ux[i] * domain.dirX[i] + uz[i] * domain.dirZ[i]);
				speedSum += static_cast<double>(std::sqrt(ux[i] * ux[i] + uz[i] * uz[i]));
				++alongCount;
			}
		}
		// 内部の平均流速(出力と泡の正規化 = 平均 1)。
		// normalizeBySpeed = 流速の大きさの平均(逆流があっても芯が持ち上がらない)。
		const double meanNormalizer{ settings.normalizeBySpeed ? speedSum : alongSum };
		const float meanAlong{ (std::max)(alongCount > 0 ? static_cast<float>(meanNormalizer / alongCount) : uIn, 0.05f * uIn) };
		field.clampedFraction = clampedSamples > 0 ? static_cast<float>(static_cast<double>(clampedCount) / static_cast<double>(clampedSamples)) : 0.0f;

		// 泡の生成だけは平均場を 3×3(流体セルだけ)で 1 回ならした場で測る。低粘性の LBM に残る 2 セル周期の定常な
		// 格子振動(縞)のせん断で「巻き込み」が水路じゅうに出ないように。出力の流れはならさない(障害物の後ろの
		// 数セルの逆流が消える)。
		std::vector<float> sh(h), sx(ux), sz(uz);
		if (settings.foamSmoothGeneration)
		{
			for (uint32_t i = 0; i < n; ++i)
			{
				if (field.cells[i] != RiverFlowCell::Fluid) continue;
				const int32_t* nb{ &neighbour[static_cast<size_t>(i) * 8] };
				float wsum{ 1.0f };
				float ah{ h[i] - restH[i] }, ax{ ux[i] }, az{ uz[i] };
				for (int k = 0; k < 8; ++k)
				{
					const int32_t j{ nb[k] };
					if (j < 0) continue;
					const float w{ (k & 1) == 0 ? 0.5f : 0.25f }; // 軸 / 斜め(α − 1 が偶数 = 軸)
					ah += w * (h[static_cast<size_t>(j)] - restH[static_cast<size_t>(j)]);
					ax += w * ux[static_cast<size_t>(j)];
					az += w * uz[static_cast<size_t>(j)];
					wsum += w;
				}
				sh[i] = restH[i] + ah / wsum; // 水面(h − 静水深)をならす = 川底の段差をならさない
				sx[i] = ax / wsum;
				sz[i] = az / wsum;
			}
		}

		// ---- 泡(GDC 2023 の格子泡。平均場の上で): 生成 = 空気の巻き込み(流速の勾配)+ 砕け(水面の勾配)→ 移流 → 拡散 → 減衰 ----
		// 生成は平均場から 1 回だけ決まる(定常)。上流端 / 下流端の数セルは境界条件の人工の段差なので生成しない。
		std::vector<float> generation(n, 0.0f);
		std::vector<uint8_t> interior(n, 0);
		// 端の生成を止める幅 = 川幅の半分(流入の Dirichlet 条件は傾いた川底で力の釣り合いを満たさず、数セル内側まで乱れる)。
		const float endRamp{ (std::max)(3.0f * cellSize, domain.maxHalfWidth) };
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			const int32_t* nb{ &neighbour[static_cast<size_t>(i) * 8] };
			// 軸の隣: α = 1(+x)、3(+z)、5(−x)、7(−z)。固体は流速 0(滑りなし壁)・水面は自分の値(勾配 0)。
			const auto vel{ [&](const int32_t j, float& vx, float& vz) {
				if (j >= 0) { vx = sx[static_cast<size_t>(j)]; vz = sz[static_cast<size_t>(j)]; } else { vx = 0.0f; vz = 0.0f; }
			} };
			const auto eta{ [&](const int32_t j) {
				// 端のセルは水深を固定している = 段差は人工。自分の値で置き換える。
				const size_t k{ j >= 0 && field.cells[static_cast<size_t>(j)] == RiverFlowCell::Fluid ? static_cast<size_t>(j) : static_cast<size_t>(i) };
				return sh[k] - restH[k];
			} };
			float pxX{}, pxZ{}, mxX{}, mxZ{}, pzX{}, pzZ{}, mzX{}, mzZ{};
			vel(nb[0], pxX, pxZ);
			vel(nb[4], mxX, mxZ);
			vel(nb[2], pzX, pzZ);
			vel(nb[6], mzX, mzZ);
			const float inv{ 1.0f / (2.0f * cellSize * meanAlong) }; // 正規化流速(平均 = 1)/ m
			const float dUxDx{ (pxX - mxX) * inv }, dUzDx{ (pxZ - mxZ) * inv };
			const float dUxDz{ (pzX - mzX) * inv }, dUzDz{ (pzZ - mzZ) * inv };
			// 空気の巻き込み = 講演の「面内の速度差」(∂u/∂x, ∂v/∂y)を流れの枠で測る: 流れ方向の加減速 d·(J d) と
			// 横方向の収束・発散 n·(J n)。せん断(横に速さが変わるだけ = 滑らかな岸)は入れない(実地形では岸の法肩で
			// せん断が川じゅうに立ち、泡が全面に出た)。障害物の前の衝突・後ろの合流・曲がりの収束が拾える。
			float dirX{ sx[i] }, dirZ{ sz[i] };
			const float dirLen{ std::sqrt(dirX * dirX + dirZ * dirZ) };
			if (dirLen > 1.0e-6f) { dirX /= dirLen; dirZ /= dirLen; } else { dirX = domain.dirX[i]; dirZ = domain.dirZ[i]; }
			const float normalX{ -dirZ }, normalZ{ dirX };
			const auto strain{ [&](const float ax, const float az) {
				// a·(J a)、J_ij = ∂U_i/∂x_j。
				return ax * (dUxDx * ax + dUxDz * az) + az * (dUzDx * ax + dUzDz * az);
			} };
			const float alongStrain{ strain(dirX, dirZ) };
			const float acrossStrain{ strain(normalX, normalZ) };
			const float shear{ std::sqrt(alongStrain * alongStrain + acrossStrain * acrossStrain) };
			// 水面勾配(無次元 = 格子単位の水深差 / セル)。
			const float gradX{ 0.5f * (eta(nb[0]) - eta(nb[4])) };
			const float gradZ{ 0.5f * (eta(nb[2]) - eta(nb[6])) };
			const float steep{ std::sqrt(gradX * gradX + gradZ * gradZ) };
			field.foamShear[i] = shear;
			field.foamSteep[i] = steep;
			const float along{ domain.along[i] };
			const float endWeight{ std::clamp((along - endRamp) / endRamp, 0.0f, 1.0f)
				* std::clamp((domain.length - along - endRamp) / endRamp, 0.0f, 1.0f) };
			interior[i] = endWeight >= 1.0f ? 1u : 0u;
			generation[i] = endWeight * std::clamp(FoamClamp(shear, settings.foamShearMin, settings.foamShearMax)
				+ settings.foamSteepWeight * FoamClamp(steep, settings.foamSteepMin, settings.foamSteepMax), 0.0f, 1.0f);
		}

		// 減衰 = 平均流速で foamDecayWidths × 川幅を流れて 1/e。定常まで 5 時定数ぶん回す。
		const float foamDecay{ std::clamp(meanAlong * cellSize / (std::max)(settings.foamDecayWidths * 2.0f * domain.maxHalfWidth, cellSize),
			1.0e-4f, 0.5f) };
		const float foamGen{ std::clamp(meanAlong * cellSize / (std::max)(settings.foamRiseLength, cellSize), 1.0e-4f, 0.9f) };
		const float foamDiffusion{ std::clamp(settings.foamDiffusion, 0.0f, 0.25f) };
		const uint32_t foamSteps{ std::clamp(static_cast<uint32_t>(5.0f / foamDecay), 100u, 8000u) };
		std::vector<float> foam(n, 0.0f), foamNext(n, 0.0f);
		const auto foamAt{ [&](const float x, const float z, const float fallback) {
			// 格子座標(セル中心 = 整数 + 0.5)で双一次。固体は重み 0。
			const float gx{ x - 0.5f }, gz{ z - 0.5f };
			const int32_t x0{ static_cast<int32_t>(std::floor(gx)) }, z0{ static_cast<int32_t>(std::floor(gz)) };
			const float tx{ gx - static_cast<float>(x0) }, tz{ gz - static_cast<float>(z0) };
			float sum{ 0.0f }, wsum{ 0.0f };
			for (int dz = 0; dz < 2; ++dz)
			{
				for (int dx = 0; dx < 2; ++dx)
				{
					const int32_t j{ domain.CellAt(x0 + dx, z0 + dz) };
					if (j < 0 || field.cells[static_cast<size_t>(j)] == RiverFlowCell::Solid) continue;
					const float w{ (dx != 0 ? tx : 1.0f - tx) * (dz != 0 ? tz : 1.0f - tz) };
					sum += w * foam[static_cast<size_t>(j)];
					wsum += w;
				}
			}
			return wsum > 1.0e-4f ? sum / wsum : fallback;
		} };
		std::vector<float> backX(n, 0.0f), backZ(n, 0.0f); // 1 ステップの遡り先(格子座標)
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			float cx{}, cz{};
			domain.CellCenter(i, cx, cz);
			backX[i] = (cx - domain.originX) / cellSize - ux[i];
			backZ[i] = (cz - domain.originZ) / cellSize - uz[i];
		}
		for (uint32_t step = 0; step < foamSteps; ++step)
		{
			if (cancel != nullptr && (step & 63u) == 0 && cancel->load(std::memory_order_relaxed))
			{
				field.cancelled = true;
				return field;
			}
			for (uint32_t i = 0; i < n; ++i)
			{
				const RiverFlowCell type{ field.cells[i] };
				if (type == RiverFlowCell::Solid) continue;
				if (type == RiverFlowCell::Inflow)
				{
					foamNext[i] = 0.0f;
					continue;
				}
				const int32_t* nb{ &neighbour[static_cast<size_t>(i) * 8] };
				const float advected{ foamAt(backX[i], backZ[i], foam[i]) };
				float lap{ 0.0f };
				for (const int k : { 0, 2, 4, 6 })
				{
					lap += (nb[k] >= 0 ? foam[static_cast<size_t>(nb[k])] : foam[i]) - foam[i];
				}
				float value{ advected + foamDiffusion * lap };
				value += foamGen * generation[i] * (1.0f - value) - foamDecay * value;
				foamNext[i] = std::clamp(value, 0.0f, 1.0f);
			}
			foam.swap(foamNext);
		}

		field.steps = steps;
		field.unstable = resets > field.fluidCells; // 1 セル 1 回を超える初期化 = 設定が破綻している
		// 水面の盛り上がりから縦断方向の傾向(川幅ごとの平均)を引く = 局所の形だけ残す(曲がりの片勾配・障害物の前後)。
		// 伸ばした座標の水面は縦断方向にゆっくり傾いたまま残る(駆動力の積分が上下半分の差だけを見る)= 残すと上流ほど高い。
		std::vector<float> trendAlong{};
		{
			const float binLength{ (std::max)(2.0f * domain.maxHalfWidth, 2.0f * cellSize) };
			const uint32_t bins{ (std::max)(static_cast<uint32_t>(std::ceil(domain.length / binLength)), 1u) };
			std::vector<double> binSum(bins, 0.0);
			std::vector<uint32_t> binCount(bins, 0);
			for (uint32_t i = 0; i < n; ++i)
			{
				if (field.cells[i] == RiverFlowCell::Solid) continue;
				const uint32_t b{ (std::min)(static_cast<uint32_t>((std::max)(domain.along[i], 0.0f) / binLength), bins - 1) };
				binSum[b] += static_cast<double>(sh[i] - restH[i]);
				++binCount[b];
			}
			std::vector<float> binMean(bins, 0.0f);
			for (uint32_t b = 0; b < bins; ++b)
			{
				binMean[b] = binCount[b] > 0 ? static_cast<float>(binSum[b] / binCount[b]) : (b > 0 ? binMean[b - 1] : 0.0f);
			}
			trendAlong.assign(n, 0.0f);
			for (uint32_t i = 0; i < n; ++i)
			{
				if (field.cells[i] == RiverFlowCell::Solid) continue;
				// ビンの中心どうしを線形補間。
				const float x{ (std::max)(domain.along[i], 0.0f) / binLength - 0.5f };
				const int32_t b0{ std::clamp(static_cast<int32_t>(std::floor(x)), 0, static_cast<int32_t>(bins) - 1) };
				const int32_t b1{ (std::min)(b0 + 1, static_cast<int32_t>(bins) - 1) };
				const float t{ std::clamp(x - static_cast<float>(b0), 0.0f, 1.0f) };
				trendAlong[i] = binMean[static_cast<size_t>(b0)] + (binMean[static_cast<size_t>(b1)] - binMean[static_cast<size_t>(b0)]) * t;
			}
		}

		double foamSum{ 0.0 };
		uint32_t shearCount{ 0 }, steepCount{ 0 }, interiorCount{ 0 };
		for (uint32_t i = 0; i < n; ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			field.velocityX[i] = ux[i] / meanAlong;
			field.velocityZ[i] = uz[i] / meanAlong;
			field.foam[i] = foam[i];
			// 水面の盛り上がり(ならした平均場)を η·g/U² へ(格子単位どうしの比 = 無次元。流速を変えても形は同じ)。
			// 端は水深を固定している = 盛り上がりは 0 へ寄せる(endWeight と同じ半川幅)。
			const float along{ domain.along[i] };
			const float endFade{ std::clamp((along - endRamp) / endRamp, 0.0f, 1.0f)
				* std::clamp((domain.length - along - endRamp) / endRamp, 0.0f, 1.0f) };
			field.elevation[i] = (sh[i] - restH[i] - trendAlong[i]) * g / (meanAlong * meanAlong) * endFade;
			if (interior[i] == 0) continue; // 診断は端(境界条件の段差)を除く
			++interiorCount;
			foamSum += foam[i];
			shearCount += field.foamShear[i] > settings.foamShearMin ? 1u : 0u;
			steepCount += field.foamSteep[i] > settings.foamSteepMin ? 1u : 0u;
			field.maxShear = (std::max)(field.maxShear, field.foamShear[i]);
			field.maxSteep = (std::max)(field.maxSteep, field.foamSteep[i]);
		}
		const double diagnosticCells{ static_cast<double>((std::max)(interiorCount, 1u)) };
		field.meanFoam = static_cast<float>(foamSum / diagnosticCells);
		field.shearActive = static_cast<float>(shearCount / diagnosticCells);
		field.steepActive = static_cast<float>(steepCount / diagnosticCells);
		return field;
	}

	namespace
	{
		constexpr uint32_t kDomainFileMagic{ 0x31444652u }; // 'RFD1'

		template <typename T>
		void WriteVector(std::ofstream& out, const std::vector<T>& values)
		{
			const uint64_t count{ values.size() };
			out.write(reinterpret_cast<const char*>(&count), sizeof(count));
			out.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(count * sizeof(T)));
		}

		template <typename T>
		bool ReadVector(std::ifstream& in, std::vector<T>& values)
		{
			uint64_t count{ 0 };
			in.read(reinterpret_cast<char*>(&count), sizeof(count));
			if (!in || count > (1ull << 32))
			{
				return false;
			}
			values.resize(static_cast<size_t>(count));
			in.read(reinterpret_cast<char*>(values.data()), static_cast<std::streamsize>(count * sizeof(T)));
			return static_cast<bool>(in);
		}
	}

	bool SaveRiverFlowDomain(const char8_t* path, const RiverFlowDomain& domain, const Span<const RiverRibbonSample> samples)
	{
		std::ofstream out{ std::filesystem::path{ path }, std::ios::binary };
		if (!out)
		{
			return false;
		}
		const uint32_t magic{ kDomainFileMagic };
		out.write(reinterpret_cast<const char*>(&magic), sizeof(magic));
		const float header[6]{ domain.originX, domain.originZ, domain.cellSize, domain.length, domain.maxHalfWidth, domain.fallbackDepth };
		out.write(reinterpret_cast<const char*>(header), sizeof(header));
		const uint32_t dims[4]{ domain.cellsX, domain.cellsZ, domain.tilesX, domain.tilesZ };
		out.write(reinterpret_cast<const char*>(dims), sizeof(dims));
		WriteVector(out, domain.tileSlot);
		WriteVector(out, domain.tileCoord);
		WriteVector(out, domain.surface);
		WriteVector(out, domain.bed);
		WriteVector(out, domain.along);
		WriteVector(out, domain.dirX);
		WriteVector(out, domain.dirZ);
		const std::vector<RiverRibbonSample> sampleCopy(samples.begin(), samples.end());
		WriteVector(out, sampleCopy);
		return static_cast<bool>(out);
	}

	bool LoadRiverFlowDomain(const char8_t* path, RiverFlowDomain& outDomain, std::vector<RiverRibbonSample>& outSamples)
	{
		std::ifstream in{ std::filesystem::path{ path }, std::ios::binary };
		if (!in)
		{
			return false;
		}
		uint32_t magic{ 0 };
		in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
		if (!in || magic != kDomainFileMagic)
		{
			return false;
		}
		float header[6]{};
		in.read(reinterpret_cast<char*>(header), sizeof(header));
		uint32_t dims[4]{};
		in.read(reinterpret_cast<char*>(dims), sizeof(dims));
		RiverFlowDomain domain{};
		domain.originX = header[0];
		domain.originZ = header[1];
		domain.cellSize = header[2];
		domain.length = header[3];
		domain.maxHalfWidth = header[4];
		domain.fallbackDepth = header[5];
		domain.cellsX = dims[0];
		domain.cellsZ = dims[1];
		domain.tilesX = dims[2];
		domain.tilesZ = dims[3];
		const bool ok{ ReadVector(in, domain.tileSlot) && ReadVector(in, domain.tileCoord) && ReadVector(in, domain.surface)
			&& ReadVector(in, domain.bed) && ReadVector(in, domain.along) && ReadVector(in, domain.dirX) && ReadVector(in, domain.dirZ)
			&& ReadVector(in, outSamples) };
		if (!ok)
		{
			return false;
		}
		outDomain = std::move(domain);
		return true;
	}

	bool SampleRiverFlow(const RiverFlowDomain& domain, const RiverFlowField& field, const float x, const float z,
		float& outVelocityX, float& outVelocityZ, float& outFoam, float& outCoverage, float* const outElevation)
	{
		outVelocityX = outVelocityZ = outFoam = outCoverage = 0.0f;
		if (outElevation != nullptr)
		{
			*outElevation = 0.0f;
		}
		if (field.Empty())
		{
			return false;
		}
		const float gx{ (x - domain.originX) / domain.cellSize - 0.5f };
		const float gz{ (z - domain.originZ) / domain.cellSize - 0.5f };
		const int32_t x0{ static_cast<int32_t>(std::floor(gx)) }, z0{ static_cast<int32_t>(std::floor(gz)) };
		const float tx{ gx - static_cast<float>(x0) }, tz{ gz - static_cast<float>(z0) };
		float vx{ 0.0f }, vz{ 0.0f }, fm{ 0.0f }, el{ 0.0f }, wsum{ 0.0f };
		for (int dz = 0; dz < 2; ++dz)
		{
			for (int dx = 0; dx < 2; ++dx)
			{
				const int32_t j{ domain.CellAt(x0 + dx, z0 + dz) };
				if (j < 0 || field.cells[static_cast<size_t>(j)] == RiverFlowCell::Solid) continue;
				const float w{ (dx != 0 ? tx : 1.0f - tx) * (dz != 0 ? tz : 1.0f - tz) };
				vx += w * field.velocityX[static_cast<size_t>(j)];
				vz += w * field.velocityZ[static_cast<size_t>(j)];
				fm += w * field.foam[static_cast<size_t>(j)];
				el += w * (field.elevation.empty() ? 0.0f : field.elevation[static_cast<size_t>(j)]);
				wsum += w;
			}
		}
		if (!(wsum > 1.0e-4f))
		{
			return false;
		}
		outVelocityX = vx / wsum;
		outVelocityZ = vz / wsum;
		outFoam = fm / wsum;
		outCoverage = (std::min)(wsum, 1.0f);
		if (outElevation != nullptr)
		{
			*outElevation = el / wsum;
		}
		return true;
	}

	RiverFlowTexture ResampleRiverFlow(const RiverFlowDomain& domain, const RiverFlowField& field,
		const Span<const RiverRibbonSample> samples, const RiverFlowBakeSettings& settings)
	{
		RiverFlowTexture texture{};
		if (field.Empty() || samples.size() < 2 || !(domain.length > 0.0f))
		{
			return texture;
		}
		const std::vector<SectionFrame> frames{ MakeFrames(samples) };
		const float cellSize{ domain.cellSize };
		const uint32_t columns{ settings.textureColumns != 0 ? settings.textureColumns
			: std::clamp(static_cast<uint32_t>(std::ceil(2.0f * domain.maxHalfWidth / cellSize)) + 1u, 8u, 64u) };
		const uint32_t rows{ std::clamp(static_cast<uint32_t>(std::ceil(domain.length / cellSize)) + 1u, 2u, 8192u) };
		texture.columns = columns;
		texture.rows = rows;
		texture.texels.assign(static_cast<size_t>(columns) * rows * 4, 0.0f);
		texture.elevation.assign(static_cast<size_t>(columns) * rows, 0.0f);
		texture.uScale = 0.5f * static_cast<float>(columns - 1) / static_cast<float>(columns);
		texture.vScale = static_cast<float>(rows - 1) / (static_cast<float>(rows) * domain.length);
		texture.vBias = 0.5f / static_cast<float>(rows);
		size_t k{ 0 };
		for (uint32_t r = 0; r < rows; ++r)
		{
			const float d{ domain.length * static_cast<float>(r) / static_cast<float>(rows - 1) };
			while (k + 2 < frames.size() && frames[k + 1].distance < d)
			{
				++k;
			}
			const SectionFrame& f0{ frames[k] };
			const SectionFrame& f1{ frames[k + 1] };
			const float span{ f1.distance - f0.distance };
			const float t{ span > 1.0e-6f ? std::clamp((d - f0.distance) / span, 0.0f, 1.0f) : 0.0f };
			const float cx{ f0.cx + (f1.cx - f0.cx) * t };
			const float cz{ f0.cz + (f1.cz - f0.cz) * t };
			float dirX{ f0.dirX + (f1.dirX - f0.dirX) * t }, dirZ{ f0.dirZ + (f1.dirZ - f0.dirZ) * t };
			const float len{ std::sqrt(dirX * dirX + dirZ * dirZ) };
			if (len > 1.0e-6f) { dirX /= len; dirZ /= len; } else { dirX = f0.dirX; dirZ = f0.dirZ; }
			const float rightX{ dirZ }, rightZ{ -dirX };
			const float half{ f0.halfWidth + (f1.halfWidth - f0.halfWidth) * t };
			for (uint32_t a = 0; a < columns; ++a)
			{
				const float u{ -1.0f + 2.0f * static_cast<float>(a) / static_cast<float>(columns - 1) };
				float vx{}, vz{}, fm{}, coverage{}, elevation{};
				if (!SampleRiverFlow(domain, field, cx + rightX * u * half, cz + rightZ * u * half, vx, vz, fm, coverage, &elevation))
				{
					continue;
				}
				texture.elevation[static_cast<size_t>(r) * columns + a] = elevation * coverage;
				float* texel{ &texture.texels[(static_cast<size_t>(r) * columns + a) * 4] };
				texel[0] = (vx * dirX + vz * dirZ) * coverage;
				texel[1] = (vx * rightX + vz * rightZ) * coverage;
				texel[2] = fm * coverage;
				texel[3] = coverage;
			}
		}
		return texture;
	}
}
