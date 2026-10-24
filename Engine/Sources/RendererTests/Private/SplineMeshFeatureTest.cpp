#include <ZnRenderer/SplineMeshFeature.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/MaterialSystem.h>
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

// スプライン沿いの帯メッシュ(ProceduralLandscape.md §13.14 道路メッシュ): 断面ごとの高さに沿う帯の純関数と、実 GPU での登録 → 差し替え → 解放。
namespace zen::test
{
	namespace
	{
		std::vector<SplineMeshSample> SlopedRoad(const uint32_t sections, const float spacing, const float halfWidth)
		{
			std::vector<SplineMeshSample> samples{};
			for (uint32_t i = 0; i < sections; ++i)
			{
				SplineMeshSample s{};
				s.center = Vector3f{ 10.0f + static_cast<float>(i) * spacing, 0.0f, 20.0f };
				s.dir = Vector3f{ 1.0f, 0.0f, 0.0f };
				s.halfWidth = halfWidth;
				s.distance = static_cast<float>(i) * spacing;
				for (uint32_t a = 0; a < SplineMeshSample::kAcross; ++a)
				{
					// 進行方向に 0.1 m/m 上り、幅方向に u に比例して傾く(片側が高い)。
					const float u{ -1.0f + 2.0f * static_cast<float>(a) / static_cast<float>(SplineMeshSample::kAcrossSegments) };
					s.heights[a] = 5.0f + static_cast<float>(i) * spacing * 0.1f + u * 0.5f;
				}
				samples.push_back(s);
			}
			return samples;
		}
	}

	TEST(SplineMeshRibbon, FollowsPerVertexHeightsWithTiltedNormalsAndTiledUv)
	{
		const std::vector<SplineMeshSample> samples{ SlopedRoad(4, 2.0f, 3.0f) };
		const RenderMeshData data{ SplineMeshFeature::BuildRibbon(Span<const SplineMeshSample>{ samples.data(), samples.size() }, 4.0f) };
		constexpr uint32_t kAcross{ SplineMeshSample::kAcross };
		ASSERT_EQ(data.vertices.size(), 4u * kAcross);
		ASSERT_EQ(data.indices.size(), 3u * SplineMeshSample::kAcrossSegments * 6u);
		ASSERT_EQ(data.subMeshes.size(), 1u);
		for (uint32_t s = 0; s < 4; ++s)
		{
			const StaticMeshVertex& left{ data.vertices[s * kAcross] };
			const StaticMeshVertex& right{ data.vertices[s * kAcross + kAcross - 1] };
			EXPECT_FLOAT_EQ(left.position[1], samples[s].heights[0]);
			EXPECT_FLOAT_EQ(right.position[1], samples[s].heights[kAcross - 1]);
			EXPECT_NEAR(left.position[2], 20.0f + 3.0f, 1.0e-4f);
			EXPECT_NEAR(right.position[2], 20.0f - 3.0f, 1.0e-4f);
			EXPECT_FLOAT_EQ(left.uv[0], 0.0f);
			EXPECT_FLOAT_EQ(right.uv[0], 1.0f);
			EXPECT_FLOAT_EQ(left.uv[1], samples[s].distance / 4.0f);
			EXPECT_FLOAT_EQ(left.tangent[0], 1.0f);
			// 法線: 単位・上向き・幅方向に傾く(片側が高い断面 = 法線が低い側へ倒れる)。
			const float len{ std::sqrt(left.normal[0] * left.normal[0] + left.normal[1] * left.normal[1] + left.normal[2] * left.normal[2]) };
			EXPECT_NEAR(len, 1.0f, 1.0e-4f);
			EXPECT_GT(left.normal[1], 0.9f);
			EXPECT_GT(std::abs(left.normal[2]), 0.05f) << "the cross slope should tilt the normal";
			EXPECT_LT(left.normal[0], 0.0f) << "climbing along +X tilts the normal toward -X";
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
		EXPECT_TRUE(SplineMeshFeature::BuildRibbon(Span<const SplineMeshSample>{ samples.data(), 1 }, 4.0f).vertices.empty());
	}

	TEST(SplineMeshFeatureGpu, AcquireReplaceAndReleaseRunWithoutValidationErrors)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			RenderGraphResourcePool pool{ *device };
			GpuUploadManager uploads{ *device };
			MaterialSystem materials{ *device };
			MeshFeature meshFeature{ *device };
			meshFeature.SetMaterialSystem(&materials);
			SplineMeshFeature feature{ *device, uploads, meshFeature };

			const std::vector<SplineMeshSample> samples{ SlopedRoad(16, 1.0f, 2.5f) };
			const MeshMaterialBinding material{}; // PSO 無し = 結線層の fallback 相当(登録・差し替え・解放の経路だけを見る)
			const SplineMeshHandle handle{ feature.Acquire(Span<const SplineMeshSample>{ samples.data(), samples.size() }, 4.0f, material, 9u) };
			ASSERT_NE(feature.GetInstance(handle), nullptr);
			EXPECT_EQ(feature.Count(), 1u);
			EXPECT_TRUE(feature.GetInstance(handle)->resourceValid);
			uploads.Flush();
			RenderGraph graph{ *device, pool };
			materials.Flush(graph);
			uploads.Flush();
			graph.Compile();
			graph.Execute();
			device->WaitIdle();

			feature.SetRibbon(handle, Span<const SplineMeshSample>{ samples.data(), samples.size() }, 4.0f); // 同じ = 触らない
			const std::vector<SplineMeshSample> longer{ SlopedRoad(24, 1.0f, 2.5f) };
			feature.SetRibbon(handle, Span<const SplineMeshSample>{ longer.data(), longer.size() }, 4.0f);
			EXPECT_EQ(feature.GetInstance(handle)->samples.size(), 24u);
			feature.SetMaterial(handle, material);
			feature.SetSelected(handle, true);
			uploads.Flush();
			device->WaitIdle();
			feature.Release(handle);
			EXPECT_TRUE(feature.IsEmpty());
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
