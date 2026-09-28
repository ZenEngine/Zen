#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

// 川の水面(Docs/Design/River.md §4): 帯メッシュの純関数と、実 GPU での登録 → params upload → グラフ実行(検証エラーなし)。
namespace zen::test
{
	namespace
	{
		std::vector<RiverRibbonSample> StraightRiver(const uint32_t sections, const float spacing, const float halfWidth)
		{
			std::vector<RiverRibbonSample> samples{};
			for (uint32_t i = 0; i < sections; ++i)
			{
				RiverRibbonSample s{};
				s.position = Vector3f{ 10.0f + static_cast<float>(i) * spacing, 5.0f - static_cast<float>(i) * 0.1f, 20.0f };
				s.flowDir = Vector3f{ 1.0f, 0.0f, 0.0f };
				s.halfWidth = halfWidth;
				s.distance = static_cast<float>(i) * spacing;
				samples.push_back(s);
			}
			return samples;
		}
	}

	TEST(RiverRibbon, BuildsLevelCrossSectionsWithFlowTangentAndUpwardWinding)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(4, 2.0f, 3.0f) };
		const RenderMeshData data{ RiverFeature::BuildRibbon(Span<const RiverRibbonSample>{ samples.data(), samples.size() }) };
		constexpr uint32_t kAcross{ RiverFeature::kAcrossSegments + 1 };
		ASSERT_EQ(data.vertices.size(), 4u * kAcross);
		ASSERT_EQ(data.indices.size(), 3u * RiverFeature::kAcrossSegments * 6u);
		ASSERT_EQ(data.subMeshes.size(), 1u);
		EXPECT_EQ(data.subMeshes[0].indexCount, static_cast<uint32_t>(data.indices.size()));
		// 断面は水平(y は断面で一定)、右ベクトル = (flow.z, 0, −flow.x) = +X の流れなら −Z 方向。
		for (uint32_t s = 0; s < 4; ++s)
		{
			const StaticMeshVertex& left{ data.vertices[s * kAcross] };
			const StaticMeshVertex& right{ data.vertices[s * kAcross + kAcross - 1] };
			EXPECT_FLOAT_EQ(left.position[1], samples[s].position.GetY());
			EXPECT_FLOAT_EQ(right.position[1], samples[s].position.GetY());
			EXPECT_NEAR(left.position[2], 20.0f + 3.0f, 1.0e-4f);   // u = −1 → −right = +Z
			EXPECT_NEAR(right.position[2], 20.0f - 3.0f, 1.0e-4f);  // u = +1 → right = −Z
			EXPECT_FLOAT_EQ(left.uv[0], -1.0f);
			EXPECT_FLOAT_EQ(right.uv[0], 1.0f);
			EXPECT_FLOAT_EQ(left.uv[1], samples[s].distance);
			EXPECT_FLOAT_EQ(left.tangent[0], 1.0f);
			EXPECT_FLOAT_EQ(left.tangent[2], 0.0f);
			EXPECT_FLOAT_EQ(left.normal[1], 1.0f);
		}
		// 巻き: 最初の三角形の法線が +Y。
		const auto p{ [&](const uint32_t i) { return data.vertices[data.indices[i]].position; } };
		const float* a{ p(0) };
		const float* b{ p(1) };
		const float* c{ p(2) };
		const float e1[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
		const float e2[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
		const float ny{ e1[2] * e2[0] - e1[0] * e2[2] };
		EXPECT_GT(ny, 0.0f);
		// 範囲。
		EXPECT_LE(data.boundsMin.GetX(), 10.0f);
		EXPECT_GE(data.boundsMax.GetX(), 16.0f);
		// 2 断面未満は空。
		const RenderMeshData empty{ RiverFeature::BuildRibbon(Span<const RiverRibbonSample>{ samples.data(), 1 }) };
		EXPECT_TRUE(empty.vertices.empty());
	}

	TEST(RiverRibbon, DegenerateFlowReusesPreviousDirection)
	{
		std::vector<RiverRibbonSample> samples{ StraightRiver(3, 1.0f, 2.0f) };
		samples[1].flowDir = Vector3f{ 0.0f, 0.0f, 0.0f };
		const RenderMeshData data{ RiverFeature::BuildRibbon(Span<const RiverRibbonSample>{ samples.data(), samples.size() }) };
		constexpr uint32_t kAcross{ RiverFeature::kAcrossSegments + 1 };
		EXPECT_FLOAT_EQ(data.vertices[1 * kAcross].tangent[0], 1.0f);
		EXPECT_FLOAT_EQ(data.vertices[1 * kAcross].tangent[2], 0.0f);
	}

	TEST(RiverFeatureGpu, AcquireUploadAndReleaseRunWithoutValidationErrors)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			RenderGraphResourcePool pool{ *device };
			ShaderLibrary shaders{};
			PsoCache psoCache{ *device };
			GpuUploadManager uploads{ *device };
			MaterialSystem materials{ *device };
			MaterialShaderCache materialShaders{ *device, shaders };
			MeshFeature meshFeature{ *device };
			meshFeature.SetMaterialSystem(&materials);
			RiverFeature river{ *device, uploads, shaders, psoCache, materialShaders, materials, meshFeature };

			const std::vector<RiverRibbonSample> samples{ StraightRiver(16, 1.0f, 2.5f) };
			RiverSettings settings{};
			const RiverHandle handle{ river.Acquire(settings, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, 7u) };
			ASSERT_NE(river.GetInstance(handle), nullptr);
			EXPECT_EQ(river.RiverCount(), 1u);
			EXPECT_TRUE(river.GetInstance(handle)->resourceValid);

			// forward 入力は無効(フォールバック)のまま params を upload してグラフを回す。
			river.SetForwardInputs(OceanForwardInputs{});
			river.UploadParams();
			uploads.Flush();
			RenderGraph graph{ *device, pool };
			materials.Flush(graph);
			uploads.Flush();
			graph.Compile();
			graph.Execute();
			device->WaitIdle();

			// 流れの焼き(TaskSystem なし = 同期)→ UploadParams がテクスチャにして params へ SRV を載せる → グラフが回る。
			RiverFlowDomain domain{ PlanRiverFlowDomain(Span<const RiverRibbonSample>{ samples.data(), samples.size() },
				RiverFeature::FlowBakeSettings(), 1.0f) };
			ASSERT_FALSE(domain.Empty());
			river.SetRibbon(handle, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, std::move(domain));
			river.SetDebugView(1);
			river.UploadParams();
			EXPECT_TRUE(river.HasFlowTexture(handle));
			{
				uploads.Flush();
				RenderGraph flowGraph{ *device, pool };
				materials.Flush(flowGraph);
				uploads.Flush();
				flowGraph.Compile();
				flowGraph.Execute();
				device->WaitIdle();
			}

			// 帯の差し替え(同じ内容 = 触らない / 違う内容 = 作り直す)。
			river.SetRibbon(handle, Span<const RiverRibbonSample>{ samples.data(), samples.size() });
			const std::vector<RiverRibbonSample> longer{ StraightRiver(24, 1.0f, 2.5f) };
			river.SetRibbon(handle, Span<const RiverRibbonSample>{ longer.data(), longer.size() });
			EXPECT_EQ(river.GetInstance(handle)->samples.size(), 24u);
			uploads.Flush(); // 作り直した帯の頂点 upload を流してから壊す(GpuUploadManager は未 flush を Expects で拒む)
			device->WaitIdle();
			river.Release(handle);
			EXPECT_TRUE(river.IsEmpty());
			uploads.Flush();
			device->WaitIdle();
		}
		for (const String& message : device->DrainValidationMessages())
		{
			const char* text{ AsChar(message.c_str()) };
			if (std::strstr(text, "WARNING") != nullptr) { continue; }
			ADD_FAILURE() << text;
		}
	}
}
