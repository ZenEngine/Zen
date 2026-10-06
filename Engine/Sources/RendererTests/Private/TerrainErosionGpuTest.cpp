#include <ZnRenderer/TerrainErosionBake.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnTerrainCook/Erosion.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 侵食 GPU ベイク(ProceduralLandscape.md §9 L7)。GPU の液滴は排他箱の中で CPU 参照(ZnTerrainCook/Erosion.h)と同じ式を
// in-place に回すが、開始位置と順序が違う = ビット一致は要求しない。液滴は統計量(質量保存・変化の空間相関)で、熱侵食は
// 同じ gather 式なので値の近さで固定する。差分化(ToDelta)は ErosionToLayerDelta と同じ丸め。箱の排他性は PlanBatch で固定。
namespace
{
	using namespace zen;

	// 箱の書き込み範囲 [o, o + boxSize) が互いに重ならず、出発領域が場の中に入ること(並列 in-place 書き込みの前提)。
	TEST(TerrainErosionPlanTest, BoxesAreDisjointAndStartRegionsInsideField)
	{
		TerrainErosionParams params{};
		params.seed = 3;
		for (const uint32_t extent : { 257u, 513u, 2049u })
		{
			for (uint32_t batch = 0; batch < 64; ++batch)
			{
				const TerrainErosionBake::DropletBatchPlan plan{ TerrainErosionBake::PlanBatch(extent, extent, params, batch) };
				ASSERT_GT(plan.boxesX, 0u);
				ASSERT_GT(plan.dropletCount, 0u);
				// 液滴は 1 ステップ最大 1 セル + ブラシ半径 + バイリニア隣接 = reach 以内。
				EXPECT_GE(plan.reach, params.maxLifetime + params.erosionRadius + 1u);
				EXPECT_EQ(plan.boxSize, 2u * plan.reach + plan.jitter);
				// 最初の箱の出発領域は場の右端より手前、最後の箱の出発領域も場と交わる。
				const int32_t firstStartEnd{ plan.boxOriginX + static_cast<int32_t>(plan.reach + plan.jitter) };
				EXPECT_GT(firstStartEnd, 0);
				const int32_t lastStart{ plan.boxOriginX + static_cast<int32_t>((plan.boxesX - 1) * plan.boxSize + plan.reach) };
				EXPECT_LT(lastStart, static_cast<int32_t>(extent) - 1);
				// 液滴数 ≤ 箱数 × kDropletsPerBox(欠けた箱は面積比で減る)。
				EXPECT_LE(plan.dropletCount, plan.boxesX * plan.boxesZ * TerrainErosionBake::kDropletsPerBox);
			}
		}
	}

	constexpr uint32_t kErosionTestN{ kTerrainSamplesPerNode };
	constexpr float kErosionTestSpacing{ kTerrainSampleSpacingMeters };
	constexpr float kErosionTestHeightScale{ 64.0f };

	/** 円錐 + 低周波の揺らぎ(水路ができる形)。 */
	std::vector<float> MakeErosionCone()
	{
		std::vector<float> h(static_cast<size_t>(kErosionTestN) * kErosionTestN);
		const float c{ static_cast<float>(kErosionTestN - 1) * 0.5f };
		for (uint32_t z = 0; z < kErosionTestN; ++z)
		{
			for (uint32_t x = 0; x < kErosionTestN; ++x)
			{
				const float dx{ static_cast<float>(x) - c }, dz{ static_cast<float>(z) - c };
				const float d{ std::sqrt(dx * dx + dz * dz) };
				h[static_cast<size_t>(z) * kErosionTestN + x] = (std::max)(2.0f, 48.0f - d * 0.35f)
					+ 1.5f * std::sin(static_cast<float>(x) * 0.11f) * std::cos(static_cast<float>(z) * 0.07f);
			}
		}
		return h;
	}

	/** 16×16 ブロック平均の相関係数(液滴の配置は GPU/CPU で違うので、画素単位ではなく領域の傾向を比べる)。 */
	double BlockCorrelation(const std::vector<float>& a, const std::vector<float>& b)
	{
		constexpr uint32_t kBlock{ 16 };
		const uint32_t blocks{ kErosionTestN / kBlock };
		std::vector<double> av{}, bv{};
		for (uint32_t bz = 0; bz < blocks; ++bz)
		{
			for (uint32_t bx = 0; bx < blocks; ++bx)
			{
				double sa{ 0.0 }, sb{ 0.0 };
				for (uint32_t z = 0; z < kBlock; ++z)
				{
					for (uint32_t x = 0; x < kBlock; ++x)
					{
						const size_t i{ static_cast<size_t>(bz * kBlock + z) * kErosionTestN + (bx * kBlock + x) };
						sa += std::fabs(a[i]);
						sb += std::fabs(b[i]);
					}
				}
				av.push_back(sa);
				bv.push_back(sb);
			}
		}
		double ma{ 0.0 }, mb{ 0.0 };
		for (size_t i = 0; i < av.size(); ++i) { ma += av[i]; mb += bv[i]; }
		ma /= static_cast<double>(av.size());
		mb /= static_cast<double>(bv.size());
		double cov{ 0.0 }, va{ 0.0 }, vb{ 0.0 };
		for (size_t i = 0; i < av.size(); ++i)
		{
			cov += (av[i] - ma) * (bv[i] - mb);
			va += (av[i] - ma) * (av[i] - ma);
			vb += (bv[i] - mb) * (bv[i] - mb);
		}
		return (va > 0.0 && vb > 0.0) ? cov / std::sqrt(va * vb) : 0.0;
	}

	double SumFinite(const std::vector<float>& h)
	{
		double s{ 0.0 };
		for (const float v : h)
		{
			if (v < 3.0e38f) s += v;
		}
		return s;
	}

	class TerrainErosionGpuTest : public ::testing::Test
	{
	protected:
		void SetUp() override
		{
			_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
			if (!_device)
			{
				GTEST_SKIP() << "RHI デバイスを生成できません。";
			}
			_device->ClearValidationMessages();
			_pool = std::make_unique<RenderGraphResourcePool>(*_device);
			_shaders = std::make_unique<ShaderLibrary>();
			_psoCache = std::make_unique<PsoCache>(*_device);
			_uploads = std::make_unique<GpuUploadManager>(*_device);
			_materials = std::make_unique<MaterialSystem>(*_device);
			_bake = std::make_unique<TerrainErosionBake>(*_device, *_uploads, *_shaders, *_psoCache);
		}

		void TearDown() override
		{
			if (!_device) return;
			_device->WaitIdle();
			_bake.reset();
			if (_resource) { _resource->Destroy(*_device); _resource.reset(); }
			_materials.reset();
			_uploads.reset();
			_psoCache.reset();
			_pool.reset();
			for (const String& message : _device->DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) continue;
				ADD_FAILURE() << text;
			}
		}

		/** 1×1 セクタ・1 段の地形リソース(ベイクはセクタ数だけを読む)。 */
		void CreateResource(const std::vector<float>& heights)
		{
			float mn{}, mx{};
			QuantizeTerrainHeights(Span<const float>{ heights.data(), heights.size() }, 0.0f, kErosionTestHeightScale, _heightsU16, mn, mx);
			TerrainNodeDesc node{};
			node.lod = 0;
			node.gridX = 0;
			node.gridZ = 0;
			node.minHeight = mn;
			node.maxHeight = mx;
			node.heights = Span<const uint16_t>{ _heightsU16.data(), _heightsU16.size() };
			_nodeDesc = node;
			TerrainRenderView view{};
			view.sampleSpacing = kErosionTestSpacing;
			view.heightOffset = 0.0f;
			view.heightScale = kErosionTestHeightScale;
			view.sectorsX = 1;
			view.sectorsZ = 1;
			view.lodCount = 1;
			view.rootCount = 1;
			view.nodes = Span<const TerrainNodeDesc>{ &_nodeDesc, 1 };
			_resource = TerrainRenderResource::Create(*_device, *_uploads, *_materials, view);
			ASSERT_NE(_resource, nullptr);
			_uploads->Flush();
		}

		/** 完了までフレームを回す。戻り値 = 回したフレーム数(上限で打ち切りなら 0)。 */
		uint32_t RunToCompletion(const uint32_t maxFrames = 2000)
		{
			for (uint32_t frame = 1; frame <= maxFrames; ++frame)
			{
				_uploads->Flush();
				RenderGraph graph{ *_device, *_pool };
				_bake->AddPasses(graph);
				graph.Compile();
				const rhi::SyncPoint sync{ graph.Execute() };
				_device->WaitCpu(sync);
				if (_bake->IsComplete())
				{
					return frame;
				}
			}
			return 0;
		}

		std::unique_ptr<rhi::Device> _device{};
		std::unique_ptr<RenderGraphResourcePool> _pool{};
		std::unique_ptr<ShaderLibrary> _shaders{};
		std::unique_ptr<PsoCache> _psoCache{};
		std::unique_ptr<GpuUploadManager> _uploads{};
		std::unique_ptr<MaterialSystem> _materials{};
		std::unique_ptr<TerrainErosionBake> _bake{};
		std::unique_ptr<TerrainRenderResource> _resource{};
		std::vector<uint16_t> _heightsU16{};
		TerrainNodeDesc _nodeDesc{};
	};

	TEST_F(TerrainErosionGpuTest, DropletsConserveMassAndCorrelateWithCpuReference)
	{
		const std::vector<float> before{ MakeErosionCone() };
		CreateResource(before);
		TerrainErosionParams params{};
		params.seed = 7;
		params.dropletCount = 20000;
		params.thermalIterations = 0;
		const float heightUnit{ 0.01f };
		ASSERT_TRUE(_bake->Begin(*_resource, Span<const float>{ before.data(), before.size() }, params, heightUnit));
		ASSERT_GT(RunToCompletion(), 0u);

		std::vector<float> gpuAfter{};
		ASSERT_TRUE(_bake->ReadbackSectorHeights(0, 0, gpuAfter));
		ASSERT_EQ(gpuAfter.size(), before.size());
		std::vector<int16_t> gpuDelta{};
		ASSERT_TRUE(_bake->ReadbackSectorDelta(0, 0, gpuDelta));
		ASSERT_EQ(gpuDelta.size(), before.size());

		std::vector<float> cpuAfter(before.size());
		SimulateTerrainErosion(before.data(), kErosionTestN, kErosionTestN, kErosionTestSpacing, params, cpuAfter.data(), nullptr, nullptr);

		const double sumBefore{ SumFinite(before) };
		const double sumGpu{ SumFinite(gpuAfter) };
		const double sumCpu{ SumFinite(cpuAfter) };
		const float gpuChange{ ErosionChangeMetric(before.data(), gpuAfter.data(), before.size()) };
		std::vector<float> dGpu(before.size()), dCpu(before.size());
		for (size_t i = 0; i < before.size(); ++i)
		{
			dGpu[i] = gpuAfter[i] - before[i];
			dCpu[i] = cpuAfter[i] - before[i];
		}
		const double correlation{ BlockCorrelation(dGpu, dCpu) };
		std::printf("[erosion-gpu] droplets: sum before=%.3f gpu=%.3f cpu=%.3f maxChange=%.4f blockCorr=%.3f\n",
			sumBefore, sumGpu, sumCpu, gpuChange, correlation);
		EXPECT_GT(gpuChange, 0.0f);
		EXPECT_LT(std::fabs(sumGpu - sumBefore) / sumBefore, 1.0e-4) << "質量保存(float の丸めだけ。CPU 参照と同じ)";
		EXPECT_GT(correlation, 0.7) << "削れる/溜まる領域の傾向が CPU 参照と一致";

		// 差分化 = ErosionToLayerDelta と同じ丸め(float の読み戻し誤差で境界の 1 単位だけ許容)。
		std::vector<int16_t> expected(before.size());
		ErosionToLayerDelta(before.data(), gpuAfter.data(), before.size(), heightUnit, expected.data());
		size_t off{ 0 };
		for (size_t i = 0; i < expected.size(); ++i)
		{
			off += std::abs(static_cast<int32_t>(expected[i]) - gpuDelta[i]) > 1 ? 1u : 0u;
		}
		EXPECT_EQ(off, 0u);
	}

	TEST_F(TerrainErosionGpuTest, ThermalOnlyMatchesCpuReferenceClosely)
	{
		// 急な段差(安息角を超える)に熱侵食だけを掛ける。GPU/CPU とも同じダブルバッファの gather = 近い値。
		std::vector<float> before(static_cast<size_t>(kErosionTestN) * kErosionTestN);
		for (uint32_t z = 0; z < kErosionTestN; ++z)
		{
			for (uint32_t x = 0; x < kErosionTestN; ++x)
			{
				before[static_cast<size_t>(z) * kErosionTestN + x] = x < kErosionTestN / 2 ? 30.0f : 10.0f;
			}
		}
		// 穴の帯は動かない。
		for (uint32_t z = 20; z < 24; ++z)
		{
			for (uint32_t x = 0; x < kErosionTestN; ++x)
			{
				before[static_cast<size_t>(z) * kErosionTestN + x] = FLT_MAX;
			}
		}
		CreateResource(before);
		TerrainErosionParams params{};
		params.dropletCount = 0;
		params.thermalIterations = 32;
		ASSERT_TRUE(_bake->Begin(*_resource, Span<const float>{ before.data(), before.size() }, params, 0.01f));
		ASSERT_GT(RunToCompletion(), 0u);
		std::vector<float> gpuAfter{};
		ASSERT_TRUE(_bake->ReadbackSectorHeights(0, 0, gpuAfter));
		std::vector<float> cpuAfter(before.size());
		SimulateTerrainErosion(before.data(), kErosionTestN, kErosionTestN, kErosionTestSpacing, params, cpuAfter.data(), nullptr, nullptr);

		float maxDiff{ 0.0f };
		size_t holesMoved{ 0 };
		for (size_t i = 0; i < before.size(); ++i)
		{
			if (before[i] >= 3.0e38f)
			{
				holesMoved += gpuAfter[i] < 3.0e38f ? 1u : 0u;
				continue;
			}
			maxDiff = (std::max)(maxDiff, std::fabs(gpuAfter[i] - cpuAfter[i]));
		}
		const double sumBefore{ SumFinite(before) }, sumGpu{ SumFinite(gpuAfter) };
		std::printf("[erosion-gpu] thermal: maxDiff=%.6f sum before=%.3f gpu=%.3f\n", maxDiff, sumBefore, sumGpu);
		EXPECT_EQ(holesMoved, 0u);
		EXPECT_LT(maxDiff, 1.0e-3f);
		EXPECT_LT(std::fabs(sumGpu - sumBefore) / sumBefore, 1.0e-4);
		EXPECT_GT(ErosionChangeMetric(before.data(), gpuAfter.data(), before.size()), 1.0f) << "段差が崩れている";
	}
}
