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
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <filesystem>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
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

	// 断面の表(River.md §13): 平らな川は落水も白波も 0、2 m の段差は段差の上が落水(勾配 > 0.6)、その下流に跳水の白波が立って
	// 消える、合流点から下流に混ざりの白波、端が他の川の中なら端に白波。
	TEST(RiverProfile, StepMakesFallThenHydraulicJumpAndJunctionAddsFoam)
	{
		std::vector<RiverRibbonSample> samples{ StraightRiver(41, 1.0f, 2.0f) };
		for (RiverRibbonSample& s : samples)
		{
			s.position.SetY(10.0f); // 平ら
		}
		RiverProfile flat{ RiverFeature::BuildProfile(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, {}, 0.0f, 0.0f) };
		ASSERT_FALSE(flat.Empty());
		EXPECT_FLOAT_EQ(flat.length, 40.0f);
		for (uint32_t g = 0; g < flat.count; ++g)
		{
			EXPECT_NEAR(flat.texels[g * 2 + 0], 0.0f, 1.0e-5f);
			EXPECT_FLOAT_EQ(flat.texels[g * 2 + 1], 0.0f);
		}

		// 距離 20 → 22 m で 2 m 落ちる。
		for (RiverRibbonSample& s : samples)
		{
			const float d{ s.distance };
			s.position.SetY(d <= 20.0f ? 10.0f : (d >= 22.0f ? 8.0f : 10.0f - (d - 20.0f)));
		}
		const RiverProfile step{ RiverFeature::BuildProfile(Span<const RiverRibbonSample>{ samples.data(), samples.size() }, {}, 0.0f, 0.0f) };
		const auto at{ [&](const RiverProfile& p, const float distance, const uint32_t channel)
		{
			const uint32_t g{ static_cast<uint32_t>(std::lround(distance / (p.length / static_cast<float>(p.count - 1)))) };
			return p.texels[g * 2 + channel];
		} };
		EXPECT_GT(at(step, 21.0f, 0), 0.6f);        // 段差の上 = 落水
		EXPECT_NEAR(at(step, 10.0f, 0), 0.0f, 1e-5f); // 上流は平ら
		EXPECT_GT(at(step, 24.0f, 1), 0.3f);        // 段差のすぐ下 = 跳水
		EXPECT_FLOAT_EQ(at(step, 35.0f, 1), 0.0f);  // 下流で消える(max(3, 3 × 半幅 2) = 6 m)
		EXPECT_FLOAT_EQ(at(step, 10.0f, 1), 0.0f);

		RiverJunctionFoam junction{};
		junction.distance = 10.0f;
		junction.width = 3.0f;
		const RiverProfile joined{ RiverFeature::BuildProfile(Span<const RiverRibbonSample>{ samples.data(), samples.size() },
			Span<const RiverJunctionFoam>{ &junction, 1 }, 0.0f, 0.6f) };
		EXPECT_NEAR(at(joined, 10.0f, 1), 0.7f, 1e-4f); // 合流点
		EXPECT_GT(at(joined, 13.0f, 1), 0.2f);          // 下流へ混ざる
		EXPECT_FLOAT_EQ(at(joined, 5.0f, 1), 0.0f);     // 上流には無い
		EXPECT_NEAR(at(joined, 40.0f, 1), 0.6f, 1e-4f); // 終点が他の川の中
	}

	// 合流の判定(§13): 帯の水面の中(半幅以内・高さの差 3 m 以内)なら中心線の距離と水面高さを返す。
	TEST(RiverProfile, FindRibbonPointReportsDistanceAndSurfaceInsideTheRibbonOnly)
	{
		const std::vector<RiverRibbonSample> samples{ StraightRiver(5, 2.0f, 3.0f) }; // x = 10..18, z = 20, y = 5 − 0.05 x'
		const Span<const RiverRibbonSample> span{ samples.data(), samples.size() };
		float distance{}, surface{};
		ASSERT_TRUE(RiverFeature::FindRibbonPoint(span, 13.0f, 4.8f, 21.5f, distance, surface));
		EXPECT_NEAR(distance, 3.0f, 1e-4f);
		EXPECT_NEAR(surface, 5.0f - 0.15f, 1e-4f);
		EXPECT_FALSE(RiverFeature::FindRibbonPoint(span, 13.0f, 4.8f, 23.5f, distance, surface)); // 半幅の外
		EXPECT_FALSE(RiverFeature::FindRibbonPoint(span, 13.0f, 9.0f, 20.0f, distance, surface)); // 高さが離れている(立体交差)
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
			// 法線 = 流れの向きの水面の勾配(0.1 m / 2 m = 0.05)で下流側へ傾く。
			EXPECT_NEAR(left.normal[0], 0.05f / std::sqrt(1.0025f), 1.0e-5f);
			EXPECT_NEAR(left.normal[1], 1.0f / std::sqrt(1.0025f), 1.0e-5f);
			EXPECT_NEAR(left.normal[2], 0.0f, 1.0e-6f);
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

	TEST(RiverRibbon, BankStripsFollowTheTerrainWithWetnessAndFaceUp)
	{
		// 岸の濡れ帯(River.md §10): 水の頂点の後ろに左右 kBankVertices ずつ。uv.x = ±(2 + t)、uv.y = 濡れ。
		std::vector<RiverRibbonSample> samples{ StraightRiver(3, 2.0f, 3.0f) };
		for (RiverRibbonSample& s : samples)
		{
			s.bankInset = 0.4f;
			s.bankWidth = 1.5f;
			for (uint32_t side = 0; side < 2; ++side)
			{
				// 内縁は水面下、外へ登って水面 + 0.2 m / + 0.5 m(濡れの高さ 0.35 m を越える)。
				const float y{ s.position.GetY() };
				const float heights[RiverRibbonSample::kBankVertices]{ y - 0.2f, y - 0.05f, y + 0.05f, y + 0.2f, y + 0.35f, y + 0.5f };
				for (uint32_t b = 0; b < RiverRibbonSample::kBankVertices; ++b) { s.bankHeights[side][b] = heights[b]; }
			}
		}
		const RenderMeshData data{ RiverFeature::BuildRibbon(Span<const RiverRibbonSample>{ samples.data(), samples.size() }) };
		constexpr uint32_t kAcross{ RiverFeature::kAcrossSegments + 1 };
		constexpr uint32_t kBank{ RiverRibbonSample::kBankVertices };
		ASSERT_EQ(data.vertices.size(), 3u * kAcross + 3u * 2u * kBank);
		ASSERT_EQ(data.indices.size(), 2u * (RiverFeature::kAcrossSegments + 2u * (kBank - 1u)) * 6u);
		const uint32_t bankBase{ 3u * kAcross };
		for (uint32_t side = 0; side < 2; ++side)
		{
			const StaticMeshVertex& innerV{ data.vertices[bankBase + side * kBank] };
			const StaticMeshVertex& outerV{ data.vertices[bankBase + side * kBank + kBank - 1] };
			EXPECT_FLOAT_EQ(std::fabs(innerV.uv[0]), 2.0f);
			EXPECT_FLOAT_EQ(std::fabs(outerV.uv[0]), 3.0f);
			EXPECT_FLOAT_EQ(innerV.uv[1], 1.0f);  // 水面下 = 濡れ 1
			EXPECT_FLOAT_EQ(outerV.uv[1], 0.0f);  // 外縁・水面 + 0.5 m = 乾き
			EXPECT_FLOAT_EQ(innerV.position[1], samples[0].position.GetY() - 0.2f);
			// 左(u < 0)は +Z 側、右は −Z 側(水の頂点と同じ right)。外縁は水面の半幅 + 1.5 m。
			EXPECT_NEAR(std::fabs(outerV.position[2] - 20.0f), 3.0f + 1.5f, 1.0e-4f);
			EXPECT_EQ(outerV.uv[0] < 0.0f, outerV.position[2] > 20.0f);
		}
		// 水も岸も全三角形の +Y が表。
		for (size_t i = 0; i < data.indices.size(); i += 3)
		{
			const float* a{ data.vertices[data.indices[i]].position };
			const float* b{ data.vertices[data.indices[i + 1]].position };
			const float* c{ data.vertices[data.indices[i + 2]].position };
			const float e1[3]{ b[0] - a[0], b[1] - a[1], b[2] - a[2] };
			const float e2[3]{ c[0] - a[0], c[1] - a[1], c[2] - a[2] };
			EXPECT_GT(e1[2] * e2[0] - e1[0] * e2[2], 0.0f) << i;
		}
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

	TEST(RiverFoamPattern, TilesSeamlesslyWithBubbleHolesAndPatches)
	{
		constexpr uint32_t kSize{ 128 };
		const std::vector<uint8_t> pixels{ RiverFeature::GenerateFoamPattern(kSize) };
		ASSERT_EQ(pixels.size(), static_cast<size_t>(kSize) * kSize);
		const auto at{ [&](const uint32_t x, const uint32_t y) { return static_cast<float>(pixels[static_cast<size_t>(y) * kSize + x]) / 255.0f; } };
		// 継ぎ目なし: 端をまたぐ隣同士の差の平均が、内側の隣同士の差の平均と同程度。
		double seam{ 0.0 }, inner{ 0.0 };
		for (uint32_t i = 0; i < kSize; ++i)
		{
			seam += std::fabs(at(kSize - 1, i) - at(0, i)) + std::fabs(at(i, kSize - 1) - at(i, 0));
			inner += std::fabs(at(kSize / 2, i) - at(kSize / 2 + 1, i)) + std::fabs(at(i, kSize / 2) - at(i, kSize / 2 + 1));
		}
		EXPECT_LT(seam, inner * 1.5 + 1.0);
		// 濃淡: 泡の穴(ほぼ 0)と濃い所(明るい)の両方があり、平均は中ほど。
		double sum{ 0.0 };
		uint32_t dark{ 0 }, bright{ 0 };
		for (const uint8_t p : pixels)
		{
			sum += p / 255.0;
			dark += p < 26 ? 1u : 0u;
			bright += p > 179 ? 1u : 0u;
		}
		const double mean{ sum / pixels.size() };
		EXPECT_GT(mean, 0.15);
		EXPECT_LT(mean, 0.7);
		EXPECT_GT(dark, pixels.size() / 20);
		EXPECT_GT(bright, pixels.size() / 20);
		// 決定的。
		EXPECT_EQ(RiverFeature::GenerateFoamPattern(kSize), pixels);
		// 目視用(テスト exe の引数 --river-foam-dump=<path.pgm> のときだけ 256² を書く)。
		if (const std::optional<zen::StringView> path{ zen::CommandLine::Get().GetOptionValue(u8"river-foam-dump") };
			path.has_value() && !path->IsEmpty())
		{
			const std::vector<uint8_t> big{ RiverFeature::GenerateFoamPattern(256) };
			const std::filesystem::path dumpPath{ std::u8string_view{ path->data(), path->size() } };
			FILE* file{ nullptr };
			if (_wfopen_s(&file, dumpPath.c_str(), L"wb") == 0 && file != nullptr)
			{
				std::fputs("P5\n256 256\n255\n", file);
				std::fwrite(big.data(), 1, big.size(), file);
				std::fclose(file);
			}
		}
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
			river.SetForwardInputs(WaterForwardInputs{});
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

			// r.River 0 = 帯メッシュを解放(水パスの描画リストから消える)→ 1 で作り直す。焼いた流れは保持。
			river.SetEnabled(false);
			EXPECT_FALSE(river.GetInstance(handle)->resourceValid);
			EXPECT_TRUE(river.HasFlowTexture(handle));
			river.SetEnabled(true);
			EXPECT_TRUE(river.GetInstance(handle)->resourceValid);
			uploads.Flush();
			device->WaitIdle();

			// 帯の差し替え(同じ内容 = 触らない / 違う内容 = 作り直す)。
			river.SetRibbon(handle, Span<const RiverRibbonSample>{ samples.data(), samples.size() });
			const std::vector<RiverRibbonSample> longer{ StraightRiver(24, 1.0f, 2.5f) };
			river.SetRibbon(handle, Span<const RiverRibbonSample>{ longer.data(), longer.size() });
			EXPECT_EQ(river.GetInstance(handle)->samples.size(), 24u);
			uploads.Flush(); // 作り直した帯の頂点 upload を流してから壊す(GpuUploadManager は未 flush を Expects で拒む)
			device->WaitIdle();
			// 合流(§13): 支流の終点が本流の中 = 支流の端を沈め、本流に混ざりの白波。支流の Acquire の中で本流と支流の帯を
			// 同じフレームに作り直す(作った直後の帯の転送が未実行 = 以前はここで破棄したバッファへの転送でアサートした)。
			std::vector<RiverRibbonSample> tributary{};
			for (uint32_t i = 0; i < 8; ++i)
			{
				RiverRibbonSample t{};
				t.position = Vector3f{ 20.0f, 4.5f, 30.0f - static_cast<float>(i) * 1.4f }; // z 30 → 20.2(本流 z = 20・半幅 2.5 の中で終わる)
				t.flowDir = Vector3f{ 0.0f, 0.0f, -1.0f };
				t.halfWidth = 1.0f;
				t.distance = static_cast<float>(i) * 1.4f;
				tributary.push_back(t);
			}
			const RiverHandle tributaryHandle{ river.Acquire(settings, Span<const RiverRibbonSample>{ tributary.data(), tributary.size() }, 8u) };
			ASSERT_NE(river.GetInstance(tributaryHandle), nullptr);
			EXPECT_FLOAT_EQ(river.GetInstance(tributaryHandle)->endWhite, 0.6f);
			ASSERT_EQ(river.GetInstance(handle)->junctionFoams.size(), 1u);
			EXPECT_NEAR(river.GetInstance(handle)->junctionFoams[0].distance, 10.0f, 0.5f); // 本流 x = 10 + d → x 20 = d 10
			ASSERT_EQ(river.GetInstance(tributaryHandle)->surfaceCap.size(), tributary.size());
			EXPECT_FALSE(std::isnan(river.GetInstance(tributaryHandle)->surfaceCap.back()));
			EXPECT_TRUE(std::isnan(river.GetInstance(tributaryHandle)->surfaceCap.front())); // 本流の外は沈めない
			river.UploadParams();
			{
				uploads.Flush();
				RenderGraph junctionGraph{ *device, pool };
				materials.Flush(junctionGraph);
				uploads.Flush();
				junctionGraph.Compile();
				junctionGraph.Execute();
				device->WaitIdle();
			}
			river.Release(tributaryHandle);
			EXPECT_TRUE(river.GetInstance(handle)->junctionFoams.empty()); // 支流が消えたら白波も外す
			uploads.Flush();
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
