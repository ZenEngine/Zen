#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRenderer/RiverFeature.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <gtest/gtest.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <numbers>
#include <string>
#include <vector>

// 川の流れの焼き込み(Docs/Design/River.md §7): 格子の張り方・LBM-SWE の流れ(直線 / 島の後ろの渦 / 曲がり)・泡・帯の座標への写し。
namespace zen::test
{
	namespace
	{
		constexpr float kSurface{ 10.0f };

		/** +X へ流れる直線の川(x0 = 0、z = 0 が中心線)。 */
		std::vector<RiverRibbonSample> StraightRiver(const float length, const float halfWidth, const float spacing = 1.0f)
		{
			std::vector<RiverRibbonSample> samples{};
			const uint32_t sections{ static_cast<uint32_t>(std::ceil(length / spacing)) + 1u };
			for (uint32_t i = 0; i < sections; ++i)
			{
				const float d{ (std::min)(static_cast<float>(i) * spacing, length) };
				RiverRibbonSample s{};
				s.position = Vector3f{ d, kSurface, 0.0f };
				s.flowDir = Vector3f{ 1.0f, 0.0f, 0.0f };
				s.halfWidth = halfWidth;
				s.distance = d;
				samples.push_back(s);
			}
			return samples;
		}

		/** 中心 (0, 0)・半径 radius の半円(+X から始まって反時計回り → −X へ)。直線の導入/流出を前後に付ける。 */
		std::vector<RiverRibbonSample> BendRiver(const float radius, const float halfWidth, const float lead)
		{
			std::vector<RiverRibbonSample> samples{};
			float distance{ 0.0f };
			const auto push{ [&](const float x, const float z, const float dx, const float dz) {
				if (!samples.empty())
				{
					const Vector3f& p{ samples.back().position };
					distance += std::hypot(x - p.GetX(), z - p.GetZ());
				}
				RiverRibbonSample s{};
				s.position = Vector3f{ x, kSurface, z };
				s.flowDir = Vector3f{ dx, 0.0f, dz };
				s.halfWidth = halfWidth;
				s.distance = distance;
				samples.push_back(s);
			} };
			// 導入: (lead 手前, −radius) → (0, −radius) を +X へ。
			for (float x = -lead; x < 0.0f; x += 1.0f) push(x, -radius, 1.0f, 0.0f);
			const uint32_t arcSteps{ 48 };
			for (uint32_t i = 0; i <= arcSteps; ++i)
			{
				const float a{ -0.5f * std::numbers::pi_v<float> + std::numbers::pi_v<float> * static_cast<float>(i) / arcSteps };
				push(radius * std::cos(a), radius * std::sin(a), -std::sin(a), std::cos(a));
			}
			for (float x = -1.0f; x >= -lead; x -= 1.0f) push(x, radius, -1.0f, 0.0f);
			return samples;
		}

		template <typename BedFn>
		void FillBed(RiverFlowDomain& domain, BedFn&& bed)
		{
			for (uint32_t i = 0; i < domain.CellCount(); ++i)
			{
				float x{}, z{};
				domain.CellCenter(i, x, z);
				domain.bed[i] = bed(x, z);
			}
		}

		/** 開発用: along 流速と泡を文字で描く(テスト exe の引数 `--river-flow-dump` があるときだけ)。 */
		void Dump(const char* title, const RiverFlowDomain& domain, const RiverFlowField& field, float x0, float x1, float z0, float z1, float step)
		{
			if (!PlatformMisc::FindCommandLineOption(L"--river-flow-dump", nullptr, 0))
			{
				return;
			}
			std::printf("---- %s (steps=%u fluid=%u cell=%.2f)\n", title, field.steps, field.fluidCells, domain.cellSize);
			for (float z = z1; z >= z0; z -= step)
			{
				std::printf("%7.1f ", z);
				for (float x = x0; x <= x1; x += step)
				{
					float vx{}, vz{}, fm{}, cov{};
					if (!SampleRiverFlow(domain, field, x, z, vx, vz, fm, cov)) { std::printf(" "); continue; }
					const char* speed{ " .:-=+*#%@" };
					const int k{ static_cast<int>(std::clamp(vx * 5.0f, 0.0f, 9.0f)) };
					std::printf("%c", vx < -0.05f ? '<' : speed[k]);
				}
				std::printf("   ");
				for (float x = x0; x <= x1; x += step)
				{
					float vx{}, vz{}, fm{}, cov{};
					if (!SampleRiverFlow(domain, field, x, z, vx, vz, fm, cov)) { std::printf(" "); continue; }
					const char* ramp{ " .:-=+*#%@" };
					std::printf("%c", ramp[static_cast<int>(std::clamp(fm * 9.99f, 0.0f, 9.0f))]);
				}
				std::printf("\n");
			}
			// 生成の内訳(セルを最近傍で): 左 = 水面勾配(最大で正規化)、右 = 巻き込み |∇U|(3 /m で飽和)。
			float maxShear{ 0.0f }, maxSteep{ 0.0f };
			for (uint32_t i = 0; i < domain.CellCount(); ++i)
			{
				if (field.cells[i] != RiverFlowCell::Fluid) continue;
				maxShear = (std::max)(maxShear, field.foamShear[i]);
				maxSteep = (std::max)(maxSteep, field.foamSteep[i]);
			}
			std::printf("max shear %.3f /m  max steep %.4f\n", maxShear, maxSteep);
			const auto cellAt{ [&](const float x, const float z) {
				const int32_t cell{ domain.CellAt(static_cast<int32_t>(std::floor((x - domain.originX) / domain.cellSize)),
					static_cast<int32_t>(std::floor((z - domain.originZ) / domain.cellSize))) };
				return cell >= 0 && field.cells[static_cast<size_t>(cell)] != RiverFlowCell::Solid ? cell : -1;
			} };
			for (float z = z1; z >= z0; z -= step * 2.0f)
			{
				std::printf("%7.1f ", z);
				for (float x = x0; x <= x1; x += step)
				{
					const int32_t cell{ cellAt(x, z) };
					if (cell < 0) { std::printf(" "); continue; }
					const float v{ field.foamSteep[static_cast<size_t>(cell)] / (maxSteep > 0.0f ? maxSteep : 1.0f) };
					std::printf("%c", " .:-=+*#%@"[static_cast<int>(std::clamp(v * 9.99f, 0.0f, 9.0f))]);
				}
				std::printf("   ");
				for (float x = x0; x <= x1; x += step)
				{
					const int32_t cell{ cellAt(x, z) };
					if (cell < 0) { std::printf(" "); continue; }
					const float v{ field.foamShear[static_cast<size_t>(cell)] / 3.0f };
					std::printf("%c", " .:-=+*#%@"[static_cast<int>(std::clamp(v * 9.99f, 0.0f, 9.0f))]);
				}
				std::printf("\n");
			}
		}

		struct Probe final
		{
			float vx{}, vz{}, foam{}, coverage{};
			bool ok{ false };
		};

		Probe At(const RiverFlowDomain& domain, const RiverFlowField& field, const float x, const float z)
		{
			Probe p{};
			p.ok = SampleRiverFlow(domain, field, x, z, p.vx, p.vz, p.foam, p.coverage);
			return p;
		}
	}

	TEST(RiverFlowBake, PlansCellsInsideTheRibbonOnly)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(40.0f, 4.0f) };
		RiverFlowBakeSettings settings{};
		const RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		ASSERT_FALSE(domain.Empty());
		EXPECT_NEAR(domain.cellSize, 0.5f, 1.0e-5f); // 幅 8 m / 16
		EXPECT_FLOAT_EQ(domain.length, 40.0f);
		uint32_t inside{ 0 };
		for (uint32_t i = 0; i < domain.CellCount(); ++i)
		{
			float x{}, z{};
			domain.CellCenter(i, x, z);
			const bool expected{ x >= 0.0f && x <= 40.0f && std::fabs(z) <= 4.0f };
			if (std::isnan(domain.surface[i]))
			{
				EXPECT_FALSE(expected && std::fabs(z) < 3.9f && x > 0.1f && x < 39.9f) << x << "," << z;
				continue;
			}
			++inside;
			EXPECT_TRUE(expected) << x << "," << z;
			EXPECT_FLOAT_EQ(domain.surface[i], kSurface);
			EXPECT_NEAR(domain.along[i], x, 1.0e-3f);
			EXPECT_NEAR(domain.dirX[i], 1.0f, 1.0e-5f);
			EXPECT_TRUE(std::isnan(domain.bed[i]));
		}
		EXPECT_EQ(inside, 80u * 16u); // 40 m × 8 m / 0.5²
		// 指紋は川底で変わる。
		RiverFlowDomain changed{ domain };
		const uint64_t before{ changed.Hash() };
		changed.bed[0] = 3.0f;
		EXPECT_NE(changed.Hash(), before);
		// 2 断面未満は空。
		EXPECT_TRUE(PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), 1 }, settings, 1.0f).Empty());
	}

	TEST(RiverFlowBake, CoarsensTheGridToStayWithinTheCellBudget)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(400.0f, 4.0f) };
		RiverFlowBakeSettings settings{};
		settings.maxCells = 4096;
		const RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		ASSERT_FALSE(domain.Empty());
		EXPECT_NEAR(domain.cellSize, std::sqrt(400.0f * 8.0f / 4096.0f), 1.0e-3f);
	}

	TEST(RiverFlowBake, StraightChannelFlowsDownstreamAndIsSlowerAtTheBanks)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(60.0f, 4.0f) };
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		// 横断は放物線の川底(中心 1.5 m・岸 0.1 m)。
		FillBed(domain, [](float, const float z) { return kSurface - (0.1f + 1.4f * (1.0f - (z / 4.0f) * (z / 4.0f))); });
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		EXPECT_FALSE(field.cancelled);
		EXPECT_FALSE(field.unstable);
		Dump("straight", domain, field, 0.0f, 60.0f, -4.0f, 4.0f, 0.5f);
		for (const float x : { 15.0f, 30.0f, 45.0f })
		{
			const Probe center{ At(domain, field, x, 0.0f) };
			const Probe bank{ At(domain, field, x, 3.6f) };
			ASSERT_TRUE(center.ok && bank.ok);
			EXPECT_GT(center.vx, 0.6f) << x;
			EXPECT_LT(center.vx, 2.0f) << x;
			EXPECT_LT(std::fabs(center.vz), 0.15f) << x;
			EXPECT_LT(bank.vx, center.vx) << x;
		}
		for (uint32_t i = 0; i < domain.CellCount(); ++i)
		{
			if (field.cells[i] == RiverFlowCell::Solid) continue;
			EXPECT_TRUE(std::isfinite(field.velocityX[i]) && std::isfinite(field.velocityZ[i]) && std::isfinite(field.foam[i]));
			EXPECT_GE(field.foam[i], 0.0f);
			EXPECT_LE(field.foam[i], 1.0f);
		}
	}

	TEST(RiverFlowBake, IslandMakesARecirculatingWakeAndFoamBehindIt)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(80.0f, 5.0f) };
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		// 平らな川底(水深 1.2 m)+ x = 25 の中心に半径 1.5 m の岩(水面より上 = 固体)。
		FillBed(domain, [](const float x, const float z) {
			const float r{ std::hypot(x - 25.0f, z) };
			return r < 1.5f ? kSurface + 0.5f : kSurface - 1.2f;
		});
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		EXPECT_FALSE(field.unstable);
		Dump("island", domain, field, 0.0f, 80.0f, -5.0f, 5.0f, 0.5f);

		// 岩の前は盛り上がり(よどみ点)、すぐ後ろより高い。
		{
			float vx{}, vz{}, fm{}, cov{}, front{}, back{};
			ASSERT_TRUE(SampleRiverFlow(domain, field, 23.0f, 0.0f, vx, vz, fm, cov, &front));
			ASSERT_TRUE(SampleRiverFlow(domain, field, 27.2f, 0.0f, vx, vz, fm, cov, &back));
			EXPECT_GT(front, 0.0f);
			EXPECT_GT(front, back);
		}
		// 岩のすぐ下流の中心線は流れが弱い(または逆流)。岩の横は速い。
		const Probe wake{ At(domain, field, 27.5f, 0.0f) };
		const Probe side{ At(domain, field, 25.0f, 3.2f) };
		const Probe upstream{ At(domain, field, 12.0f, 0.0f) };
		ASSERT_TRUE(wake.ok && side.ok && upstream.ok);
		EXPECT_LT(wake.vx, 0.5f * upstream.vx);
		EXPECT_GT(side.vx, upstream.vx);
		// 後流のどこかに逆流(along < 0)がある = 渦。
		float minVx{ 1.0f };
		for (float x = 26.6f; x < 34.0f; x += 0.25f)
		{
			for (float z = -1.5f; z <= 1.5f; z += 0.25f)
			{
				const Probe p{ At(domain, field, x, z) };
				if (p.ok && p.coverage > 0.99f) minVx = (std::min)(minVx, p.vx);
			}
		}
		EXPECT_LT(minVx, 0.0f);
		// 泡: 岩の後ろ(後流の縁)は上流の中心より濃い。
		float wakeFoam{ 0.0f };
		for (float x = 27.0f; x < 40.0f; x += 0.5f)
		{
			for (float z = -2.5f; z <= 2.5f; z += 0.5f)
			{
				const Probe p{ At(domain, field, x, z) };
				if (p.ok) wakeFoam = (std::max)(wakeFoam, p.foam);
			}
		}
		// 平均流速の川で岩 1 つの後ろの泡は薄い(焼きは泡の出る場所を決め、量は PS が実際の速さの 2 乗で決める)。
		EXPECT_GT(wakeFoam, 0.02f);
		EXPECT_GT(wakeFoam, upstream.foam + 0.02f);
	}

	TEST(RiverFlowBake, BendKeepsTheFlowAlongTheChannel)
	{
		const std::vector<RiverRibbonSample> samples{ BendRiver(12.0f, 3.0f, 15.0f) };
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		FillBed(domain, [](float, float) { return kSurface - 1.0f; });
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		EXPECT_FALSE(field.unstable);
		Dump("bend", domain, field, -16.0f, 16.0f, -16.0f, 16.0f, 0.5f);
		// 弧の頂点(x = 12, z = 0)で流れは +Z(中心線の向き)。
		const Probe apex{ At(domain, field, 12.0f, 0.0f) };
		ASSERT_TRUE(apex.ok);
		EXPECT_GT(apex.vz, 0.5f);
		EXPECT_LT(std::fabs(apex.vx), 0.5f * apex.vz);
		// 流出側の直線(x = −8, z = 12)は −X。
		const Probe outlet{ At(domain, field, -8.0f, 12.0f) };
		ASSERT_TRUE(outlet.ok);
		EXPECT_LT(outlet.vx, -0.5f);
		// 曲がりの片勾配: 弧の頂点で外側(半径 14)の水面が内側(半径 10)より高い(遠心力と釣り合う水面勾配)。
		float vx{}, vz{}, fm{}, cov{}, outer{}, inner{};
		ASSERT_TRUE(SampleRiverFlow(domain, field, 14.0f, 0.0f, vx, vz, fm, cov, &outer));
		ASSERT_TRUE(SampleRiverFlow(domain, field, 10.0f, 0.0f, vx, vz, fm, cov, &inner));
		EXPECT_GT(outer, inner);
	}

	TEST(RiverFlowBake, ResamplesIntoRibbonSpaceRelativeToTheCenterline)
	{
		const std::vector<RiverRibbonSample> samples{ BendRiver(12.0f, 3.0f, 10.0f) };
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		FillBed(domain, [](float, float) { return kSurface - 1.0f; });
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		const RiverFlowTexture texture{ ResampleRiverFlow(domain, field,
			Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings) };
		ASSERT_FALSE(texture.Empty());
		EXPECT_EQ(texture.columns, static_cast<uint32_t>(std::ceil(2.0f * domain.maxHalfWidth / domain.cellSize)) + 1u); // 幅 / セル + 1
		EXPECT_EQ(texture.texels.size(), static_cast<size_t>(texture.columns) * texture.rows * 4);
		// 中心列は曲がりの中でも along が正・across は小さい(帯の向き基準)。被覆 1。
		const uint32_t mid{ texture.columns / 2 };
		for (uint32_t r = texture.rows / 4; r < texture.rows * 3 / 4; r += 4)
		{
			const float* t{ &texture.texels[(static_cast<size_t>(r) * texture.columns + mid) * 4] };
			EXPECT_NEAR(t[3], 1.0f, 1.0e-3f) << r;
			EXPECT_GT(t[0], 0.5f) << r;
			EXPECT_LT(std::fabs(t[1]), 0.5f * t[0]) << r;
		}
		// 座標の写像: 行 0 の中心 = distance 0、最終行の中心 = length。
		EXPECT_NEAR(0.0f * texture.vScale + texture.vBias, 0.5f / texture.rows, 1.0e-6f);
		EXPECT_NEAR(domain.length * texture.vScale + texture.vBias, 1.0f - 0.5f / texture.rows, 1.0e-5f);
		EXPECT_NEAR(1.0f * texture.uScale + 0.5f, 1.0f - 0.5f / texture.columns, 1.0e-6f);
	}

	TEST(RiverFlowBake, UnevenBedKeepsTheSurfaceNearlyFlat)
	{
		// 凸凹の川底(水深 0.9〜1.9 m の斑・川底勾配 ≤ 12°)でほぼ静水 = 水面勾配は小さいまま(川底勾配の外力と静水圧が釣り合う
		// = well-balanced。Zhou の中心評価は 1 次まで釣り合い、急な川底では高次の誤差が残る = 砕けのしきい値はそれより上)。
		const std::vector<RiverRibbonSample> samples{ StraightRiver(60.0f, 5.0f) };
		RiverFlowBakeSettings settings{};
		settings.inflowSpeed = 0.01f;
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		FillBed(domain, [](const float x, const float z) {
			return kSurface - (1.4f + 0.5f * std::sin(x * 0.45f) * std::cos(z * 0.8f));
		});
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		EXPECT_FALSE(field.unstable);
		Dump("uneven", domain, field, 0.0f, 60.0f, -5.0f, 5.0f, 0.5f);
		// 泡は正規化流速(平均 ≈ 0)で測るので静水では意味を持たない = 水面勾配だけ見る(端の境界条件の乱れを除いた内部)。
		EXPECT_LT(field.steepActive, 0.1f) << "max steep " << field.maxSteep;
		EXPECT_LT(field.maxSteep, settings.foamSteepMax); // 静水はどこも「砕け」に達しない
	}

	TEST(RiverFlowBake, UnevenBedFlowDoesNotFoamEverywhere)
	{
		// 実地形の川(岸の傾き・深さの斑)を模した凸凹の川底で、普通の流れ = 泡は一部だけ。
		const std::vector<RiverRibbonSample> samples{ StraightRiver(60.0f, 5.0f) };
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		FillBed(domain, [](const float x, const float z) {
			return kSurface - (1.4f + 1.0f * std::sin(x * 0.45f) * std::cos(z * 0.8f)) + 0.15f * z; // 横に傾いた斜面
		});
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		EXPECT_FALSE(field.unstable);
		Dump("uneven flow", domain, field, 0.0f, 60.0f, -5.0f, 5.0f, 0.5f);
		EXPECT_LT(field.steepActive, 0.3f) << "max steep " << field.maxSteep;
		// 水深 1.4 m に ±1 m の凸凹 = 岩だらけの瀬。泡はかなり出てよいが全面ではない。
		EXPECT_LT(field.meanFoam, 0.45f);
	}

	TEST(RiverFlowBake, SlopedBendOnRoughTerrainFoamsOnlyInPlaces)
	{
		// 実地形の川を模す: 曲がり + 水面が下流へ 3% 下がる(地形に沿う帯)+ 川底の凸凹 + 横の傾き。泡は一部だけ・縞の格子振動なし。
		std::vector<RiverRibbonSample> samples{ BendRiver(14.0f, 5.0f, 20.0f) };
		for (RiverRibbonSample& s : samples)
		{
			s.position = Vector3f{ s.position.GetX(), kSurface - 0.03f * s.distance, s.position.GetZ() };
		}
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		for (uint32_t i = 0; i < domain.CellCount(); ++i)
		{
			if (std::isnan(domain.surface[i])) continue;
			float x{}, z{};
			domain.CellCenter(i, x, z);
			domain.bed[i] = domain.surface[i] - (1.35f + 0.3f * std::sin(x * 0.3f) * std::cos(z * 0.4f)) + 0.08f * (z - 0.5f * x) * 0.2f;
		}
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		EXPECT_FALSE(field.unstable);
		Dump("sloped bend", domain, field, -20.0f, 20.0f, -20.0f, 20.0f, 0.5f);
		EXPECT_LT(field.shearActive, 0.2f) << "max shear " << field.maxShear;
		EXPECT_LT(field.steepActive, 0.2f) << "max steep " << field.maxSteep;
		EXPECT_LT(field.meanFoam, 0.3f);
	}

	TEST(RiverFlowBake, DumpedDomainFromRealTerrain)
	{
		// 実地形の焼きの入力(r.River.DumpFlowDomain で書いたもの)をテスト exe の引数 --river-domain-file=<path> で渡すと、
		// 同じ焼きを回して診断を出す。--river-flow-dump = 中心線基準の地図も描く / --river-flow-sweep = 流れの設定の候補も比べる。
		wchar_t file[1024]{};
		if (!PlatformMisc::FindCommandLineOption(L"--river-domain-file", file, std::size(file)) || file[0] == L'\0')
		{
			GTEST_SKIP() << "--river-domain-file=<path> が無い";
		}
		const std::u8string path{ std::filesystem::path{ file }.u8string() };
		RiverFlowDomain domain{};
		std::vector<RiverRibbonSample> samples{};
		ASSERT_TRUE(LoadRiverFlowDomain(path.c_str(), domain, samples));
		const RiverFlowBakeSettings settings{};
		const RiverFlowField field{ SolveRiverFlow(domain, settings) };
		ASSERT_FALSE(field.Empty());
		std::printf("real: cells=%u steps=%u cell=%.2f halfWidth=%.2f length=%.1f foam mean=%.3f shear>min=%.3f (max %.3f) steep>min=%.3f (max %.3f)\n",
			field.fluidCells, field.steps, domain.cellSize, domain.maxHalfWidth, domain.length, field.meanFoam, field.shearActive,
			field.maxShear, field.steepActive, field.maxSteep);
		float minX{ 1e9f }, minZ{ 1e9f }, maxX{ -1e9f }, maxZ{ -1e9f };
		for (const RiverRibbonSample& s : samples)
		{
			minX = (std::min)(minX, s.position.GetX()); maxX = (std::max)(maxX, s.position.GetX());
			minZ = (std::min)(minZ, s.position.GetZ()); maxZ = (std::max)(maxZ, s.position.GetZ());
		}
		const float step{ (std::max)(maxX - minX, maxZ - minZ) / 110.0f };
		Dump("real", domain, field, minX - 6.0f, maxX + 6.0f, minZ - 6.0f, maxZ + 6.0f, step);
		// 水面の盛り上がり(η·g/U²)の範囲と、平均流速 1 m/s のときの高さ(m)。
		{
			float minE{ 1e9f }, maxE{ -1e9f };
			for (uint32_t i = 0; i < domain.CellCount(); ++i)
			{
				if (field.cells[i] != RiverFlowCell::Fluid) continue;
				minE = (std::min)(minE, field.elevation[i]);
				maxE = (std::max)(maxE, field.elevation[i]);
			}
			std::printf("elevation shape %.3f .. %.3f  = %.3f .. %.3f m at 1 m/s\n", minE, maxE, minE / 9.81f, maxE / 9.81f);
		}
		// 正規化流速(平均 ≈ 1)の分布。PS は × _flowSpeed(m/s)で急流の閾値と比べるので、芯がどこまで速いかを見る。
		{
			std::vector<float> speeds{};
			for (uint32_t i = 0; i < domain.CellCount(); ++i)
			{
				if (field.cells[i] != RiverFlowCell::Fluid) continue;
				speeds.push_back(std::sqrt(field.velocityX[i] * field.velocityX[i] + field.velocityZ[i] * field.velocityZ[i]));
			}
			std::sort(speeds.begin(), speeds.end());
			const auto at = [&](float q) { return speeds[static_cast<size_t>(q * static_cast<float>(speeds.size() - 1))]; };
			double sum{ 0.0 };
			for (const float s : speeds) sum += s;
			std::printf("speed mean=%.3f p10=%.3f p50=%.3f p90=%.3f p99=%.3f max=%.3f\n",
				sum / static_cast<double>(speeds.size()), at(0.1f), at(0.5f), at(0.9f), at(0.99f), speeds.back());
			// 流れと中心線の向きのずれ(along = u·dir の平均・逆流セルの割合・cos の平均)。
			double alongSum{ 0.0 }, cosSum{ 0.0 };
			uint32_t reverse{ 0 }, count{ 0 };
			for (uint32_t i = 0; i < domain.CellCount(); ++i)
			{
				if (field.cells[i] != RiverFlowCell::Fluid) continue;
				const float along{ field.velocityX[i] * domain.dirX[i] + field.velocityZ[i] * domain.dirZ[i] };
				const float speed{ std::sqrt(field.velocityX[i] * field.velocityX[i] + field.velocityZ[i] * field.velocityZ[i]) };
				alongSum += along;
				cosSum += speed > 1e-4f ? along / speed : 0.0f;
				reverse += along < 0.0f ? 1u : 0u;
				++count;
			}
			std::printf("along mean=%.3f cos mean=%.3f reverse=%.3f\n", alongSum / count, cosSum / count, static_cast<double>(reverse) / count);
			// 水深別(水際の浅いセルが暴れていないか): セル数・速さの平均・逆流の割合・泡の平均。
			{
				const float edges[]{ 0.0f, 0.15f, 0.3f, 0.6f, 0.9f, 100.0f };
				for (int b = 0; b < 5; ++b)
				{
					uint32_t cells{ 0 }, rev{ 0 };
					double sp{ 0.0 }, fm{ 0.0 };
					for (uint32_t i = 0; i < domain.CellCount(); ++i)
					{
						if (field.cells[i] != RiverFlowCell::Fluid) continue;
						const float d{ field.depth[i] };
						if (d < edges[b] || d >= edges[b + 1]) continue;
						const float along{ field.velocityX[i] * domain.dirX[i] + field.velocityZ[i] * domain.dirZ[i] };
						++cells;
						rev += along < 0.0f ? 1u : 0u;
						sp += std::sqrt(field.velocityX[i] * field.velocityX[i] + field.velocityZ[i] * field.velocityZ[i]);
						fm += field.foam[i];
					}
					if (cells == 0) continue;
					std::printf("depth %.2f-%.2f m: cells=%u speed=%.3f reverse=%.3f foam=%.3f\n", edges[b], edges[b + 1], cells,
						sp / cells, static_cast<double>(rev) / cells, fm / cells);
				}
			}
			// 中心線基準の地図(--river-flow-dump 時): 'R' = 逆流(along < 0)、それ以外 = 速さ(平均 1 の正規化)の濃淡。
			if (PlatformMisc::FindCommandLineOption(L"--river-flow-dump", nullptr, 0))
			{
				const uint32_t stride{ 3 };
				const uint32_t width{ domain.tilesX * 16 }, height{ domain.tilesZ * 16 };
				for (int32_t z = static_cast<int32_t>(height) - 1; z >= 0; z -= static_cast<int32_t>(stride))
				{
					for (uint32_t x = 0; x < width; x += stride)
					{
						const int32_t cell{ domain.CellAt(static_cast<int32_t>(x), z) };
						if (cell < 0 || field.cells[static_cast<size_t>(cell)] != RiverFlowCell::Fluid) { std::printf(" "); continue; }
						const size_t c{ static_cast<size_t>(cell) };
						const float along{ field.velocityX[c] * domain.dirX[c] + field.velocityZ[c] * domain.dirZ[c] };
						const float speed{ std::sqrt(field.velocityX[c] * field.velocityX[c] + field.velocityZ[c] * field.velocityZ[c]) };
						const char* ramp{ ".:-=+*#%@" };
						std::printf("%c", along < 0.0f ? 'R' : ramp[static_cast<int>(std::clamp(speed * 2.0f, 0.0f, 8.0f))]);
					}
					std::printf("\n");
				}
			}
		}
		// 流れの設定の候補を比べる(逆流の割合・水際の速さ・芯の速さ・泡)。--river-flow-sweep があるときだけ(重い)。
		{
			if (PlatformMisc::FindCommandLineOption(L"--river-flow-sweep", nullptr, 0))
			{
				struct FlowCandidate final { const char* name; float tau, friction, lengths, shallow, froude; bool bySpeed; };
				for (const FlowCandidate c : {
					FlowCandidate{ "current", 0.515f, 0.003f, 0.0f, 0.0f, 0.3f, false },
					FlowCandidate{ "lengths 1.5", 0.515f, 0.003f, 1.5f, 0.0f, 0.3f, false },
					FlowCandidate{ "shallow 0.05", 0.515f, 0.003f, 0.0f, 0.05f, 0.3f, false },
					FlowCandidate{ "shallow 0.1", 0.515f, 0.003f, 0.0f, 0.1f, 0.3f, false },
					FlowCandidate{ "shallow 0.2", 0.515f, 0.003f, 0.0f, 0.2f, 0.3f, false },
					FlowCandidate{ "froude 0.15", 0.515f, 0.003f, 0.0f, 0.0f, 0.15f, false },
					FlowCandidate{ "friction x5", 0.515f, 0.015f, 0.0f, 0.0f, 0.3f, false },
					FlowCandidate{ "len1.5 sh0.1", 0.515f, 0.003f, 1.5f, 0.1f, 0.3f, false },
					FlowCandidate{ "len1.5 sh0.1 fr0.15", 0.515f, 0.003f, 1.5f, 0.1f, 0.15f, false },
					FlowCandidate{ "len1.5 sh0.1 speed", 0.515f, 0.003f, 1.5f, 0.1f, 0.3f, true } })
				{
					RiverFlowBakeSettings trial{ settings };
					trial.relaxationTau = c.tau;
					trial.bedFriction = c.friction;
					trial.transitLengths = c.lengths;
					trial.shallowViscosity = c.shallow;
					trial.inflowFroude = c.froude;
					trial.normalizeBySpeed = c.bySpeed;
					trial.maxSteps = 20000;
					const RiverFlowField t{ SolveRiverFlow(domain, trial) };
					uint32_t cells{ 0 }, rev{ 0 }, strongRev{ 0 }, edgeCells{ 0 }, coreCells{ 0 };
					double alongSum{ 0.0 }, edgeSpeed{ 0.0 }, coreSpeed{ 0.0 };
					for (uint32_t i = 0; i < domain.CellCount(); ++i)
					{
						if (t.cells[i] != RiverFlowCell::Fluid) continue;
						const float along{ t.velocityX[i] * domain.dirX[i] + t.velocityZ[i] * domain.dirZ[i] };
						const float speed{ std::sqrt(t.velocityX[i] * t.velocityX[i] + t.velocityZ[i] * t.velocityZ[i]) };
						++cells;
						rev += along < 0.0f ? 1u : 0u;
						strongRev += along < -0.3f ? 1u : 0u;
						alongSum += along;
						if (t.depth[i] < 0.6f) { edgeSpeed += speed; ++edgeCells; } else { coreSpeed += speed; ++coreCells; }
					}
					std::printf("flow %-22s steps=%5u clamped=%.4f reverse=%.3f (<-0.3: %.3f) edge speed=%.3f core speed=%.3f foam mean=%.3f\n", c.name, t.steps,
						t.clampedFraction, static_cast<double>(rev) / cells, static_cast<double>(strongRev) / cells, edgeSpeed / (std::max)(edgeCells, 1u),
						coreSpeed / (std::max)(coreCells, 1u), t.meanFoam);
				}
			}
		}
		// しきい値と減衰の候補を比べる(泡の平均と、泡 > 0.3 のセルの割合)。
		struct Candidate final { float shearMin, shearMax, steepMin, steepMax, decayWidths; bool smooth; };
		for (const Candidate c : { Candidate{ 0.3f, 1.0f, 0.05f, 0.15f, 1.5f, true }, Candidate{ 0.3f, 1.0f, 0.05f, 0.15f, 1.5f, false },
			Candidate{ 0.4f, 1.2f, 0.05f, 0.15f, 1.5f, false }, Candidate{ 0.5f, 1.5f, 0.05f, 0.15f, 1.5f, false } })
		{
			RiverFlowBakeSettings trial{ settings };
			trial.foamSmoothGeneration = c.smooth;
			trial.foamShearMin = c.shearMin;
			trial.foamShearMax = c.shearMax;
			trial.foamSteepMin = c.steepMin;
			trial.foamSteepMax = c.steepMax;
			trial.foamDecayWidths = c.decayWidths;
			const RiverFlowField t{ SolveRiverFlow(domain, trial) };
			uint32_t dense{ 0 }, fluid{ 0 };
			for (uint32_t i = 0; i < domain.CellCount(); ++i)
			{
				if (t.cells[i] != RiverFlowCell::Fluid) continue;
				++fluid;
				dense += t.foam[i] > 0.3f ? 1u : 0u;
			}
			std::printf("candidate shear %.2f-%.2f steep %.2f-%.2f decay %.1fW smooth %d: foam mean=%.3f dense(>0.3)=%.3f\n", c.shearMin, c.shearMax,
				c.steepMin, c.steepMax, c.decayWidths, c.smooth ? 1 : 0, t.meanFoam, static_cast<float>(dense) / static_cast<float>((std::max)(fluid, 1u)));
		}
		// 川底の水深(m)の分布も出す(文字 = 0.25 m 刻み)。
		std::printf("depth map\n");
		for (float z = maxZ + 6.0f; z >= minZ - 6.0f; z -= step * 2.0f)
		{
			for (float x = minX - 6.0f; x <= maxX + 6.0f; x += step)
			{
				const int32_t cell{ domain.CellAt(static_cast<int32_t>(std::floor((x - domain.originX) / domain.cellSize)),
					static_cast<int32_t>(std::floor((z - domain.originZ) / domain.cellSize))) };
				if (cell < 0 || field.cells[static_cast<size_t>(cell)] == RiverFlowCell::Solid) { std::printf(" "); continue; }
				std::printf("%c", "0123456789ABCDEFGHIJ"[static_cast<int>(std::clamp(field.depth[static_cast<size_t>(cell)] * 4.0f, 0.0f, 19.0f))]);
			}
			std::printf("\n");
		}
	}

	TEST(RiverFlowBake, CancelReturnsEarly)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(60.0f, 4.0f) };
		RiverFlowBakeSettings settings{};
		RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings, 1.0f) };
		std::atomic<bool> cancel{ true };
		const RiverFlowField field{ SolveRiverFlow(domain, settings, &cancel) };
		EXPECT_TRUE(field.cancelled);
	}
}
