#include <ZnRenderer/RiverFlowBake.h>
#include <ZnRenderer/RiverFeature.h>
#include <gtest/gtest.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <numbers>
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

		/** 開発用: along 流速と泡を文字で描く(`RIVER_FLOW_DUMP=1` のときだけ)。 */
		void Dump(const char* title, const RiverFlowDomain& domain, const RiverFlowField& field, float x0, float x1, float z0, float z1, float step)
		{
			char* env{ nullptr };
			size_t len{ 0 };
			if (_dupenv_s(&env, &len, "RIVER_FLOW_DUMP") != 0 || env == nullptr)
			{
				return;
			}
			free(env);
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
		EXPECT_GT(wakeFoam, 0.15f);
		EXPECT_GT(wakeFoam, upstream.foam + 0.1f);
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
		EXPECT_LT(field.meanFoam, 0.3f);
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
