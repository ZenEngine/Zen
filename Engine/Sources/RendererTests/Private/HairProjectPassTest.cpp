#include "Hair/HairProjectPass.h"
#include "Hair/HairRasterPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// 髪の投影(Passes/HairProject.slang)の GPU 検証: 量子化した点の復号・インスタンスの変換・透視投影・画素幅が、
// CPU で求めた値と一致すること。投影 → ラスタをつないだときに、画面上の被覆が幅 × 長さになること。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		constexpr float kNear{ 0.1f };
		constexpr float kFovY{ 1.0471976f }; // 60°
		constexpr float kBoundsMin{ -1.0f };
		constexpr float kBoundsMax{ 1.0f };
		constexpr float kMaxRadius{ 0.004f };

		[[nodiscard]] uint16_t Quantize(const float value)
		{
			return static_cast<uint16_t>(std::lround((value - kBoundsMin) / (kBoundsMax - kBoundsMin) * 65535.0f));
		}
		[[nodiscard]] float Dequantize(const uint16_t value)
		{
			return kBoundsMin + static_cast<float>(value) / 65535.0f * (kBoundsMax - kBoundsMin);
		}
		[[nodiscard]] HairPackedPoint MakePoint(const float x, const float y, const float z, const uint8_t radius)
		{
			HairPackedPoint p{};
			p.x = Quantize(x);
			p.y = Quantize(y);
			p.z = Quantize(z);
			p.radius = radius;
			return p;
		}

		[[nodiscard]] float HalfToFloat(const uint16_t half)
		{
			const uint32_t sign{ (static_cast<uint32_t>(half) & 0x8000u) << 16 };
			const uint32_t exponent{ (static_cast<uint32_t>(half) >> 10) & 0x1Fu };
			const uint32_t mantissa{ static_cast<uint32_t>(half) & 0x3FFu };
			uint32_t bits{};
			if (exponent == 0)
			{
				if (mantissa == 0)
				{
					bits = sign;
				}
				else
				{
					uint32_t m{ mantissa };
					int32_t e{ -1 };
					do { ++e; m <<= 1; } while ((m & 0x400u) == 0);
					bits = sign | (static_cast<uint32_t>(127 - 15 - e) << 23) | ((m & 0x3FFu) << 13);
				}
			}
			else if (exponent == 31)
			{
				bits = sign | 0x7F800000u | (mantissa << 13);
			}
			else
			{
				bits = sign | ((exponent + 127 - 15) << 23) | (mantissa << 13);
			}
			float value{};
			std::memcpy(&value, &bits, sizeof(value));
			return value;
		}

		/** CPU の参照: 量子化後の点をグルーム → ワールド(平行移動)→ 画面へ。 */
		struct Projected final
		{
			float x{ 0.0f };
			float y{ 0.0f };
			float distance{ 0.0f };
			float radius{ 0.0f };
		};
		[[nodiscard]] Projected ProjectCpu(const HairPackedPoint& point, const float translation[3])
		{
			const float wx{ Dequantize(point.x) + translation[0] };
			const float wy{ Dequantize(point.y) + translation[1] };
			const float wz{ Dequantize(point.z) + translation[2] };
			const float distance{ -wz }; // 視点は原点で −Z を向く
			const float scale{ 1.0f / std::tan(kFovY * 0.5f) }; // 縦横比 1
			Projected p{};
			p.x = (wx * scale / distance * 0.5f + 0.5f) * kSize;
			p.y = (0.5f - wy * scale / distance * 0.5f) * kSize;
			p.distance = distance;
			p.radius = static_cast<float>(point.radius) / 255.0f * kMaxRadius;
			return p;
		}

		class HairProjectPassTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_project = std::make_unique<HairProjectPass>(*_device, *_shaders, *_psoCache);
				_raster = std::make_unique<HairRasterPass>(*_device, *_shaders, *_psoCache);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_project.reset();
				_raster.reset();
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::BufferHandle Upload(const void* data, const size_t bytes)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairProjectTestBuffer" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairProjectTestStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			struct Result final
			{
				std::vector<HairScreenSegment> segments{};
				std::vector<float> coverage{}; // 投影 → ラスタの結果(画素ごとの 1 − 透過率)
			};

			/** ストランドの列(点の列の列)を投影し、線分と、ラスタした被覆を読み戻す。 */
			[[nodiscard]] Result Run(const std::vector<std::vector<HairPackedPoint>>& strandPoints, const float translation[3],
				const float widthScale = 1.0f, const float lodKeep = 1.0f)
			{
				std::vector<HairPackedPoint> points{};
				std::vector<HairStrandGpu> strands{};
				uint32_t segmentCount{ 0 };
				for (size_t i{ 0 }; i < strandPoints.size(); ++i)
				{
					HairStrandGpu strand{};
					strand.pointOffset = static_cast<uint32_t>(points.size());
					strand.segmentOffset = segmentCount;
					strand.packed = HairStrandGpu::Pack(static_cast<uint32_t>(strandPoints[i].size()), 0);
					strand.random = (static_cast<float>(i) + 0.5f) / static_cast<float>(strandPoints.size());
					strands.push_back(strand);
					points.insert(points.end(), strandPoints[i].begin(), strandPoints[i].end());
					segmentCount += static_cast<uint32_t>(strandPoints[i].size()) - 1;
				}
				const HairClusterBoundsGpu cluster{ { kBoundsMin, kBoundsMin, kBoundsMin }, { kBoundsMax, kBoundsMax, kBoundsMax } };
				const rhi::BufferHandle pointBuffer{ Upload(points.data(), points.size() * sizeof(HairPackedPoint)) };
				const rhi::BufferHandle strandBuffer{ Upload(strands.data(), strands.size() * sizeof(HairStrandGpu)) };
				const rhi::BufferHandle clusterBuffer{ Upload(&cluster, sizeof(cluster)) };

				const uint64_t segmentBytes{ static_cast<uint64_t>(segmentCount) * sizeof(HairScreenSegment) };
				const uint64_t rowPitch{ static_cast<uint64_t>(kSize) * 8 };
				const rhi::BufferHandle segmentReadback{ _device->CreateBuffer({ .sizeInBytes = segmentBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairProjectTestSegmentReadback" }) };
				const rhi::BufferHandle colorReadback{ _device->CreateBuffer({ .sizeInBytes = rowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairProjectTestColorReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetNearPlane(kNear);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(kFovY, 1.0f, kNear));

					const auto import = [&](const char8_t* name, const rhi::BufferHandle buffer)
					{
						return graph.ImportBuffer(name, buffer, _device->GetBufferDesc(buffer),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					HairProjectInputs inputs{};
					inputs.points = import(u8"HairProjectTestPoints", pointBuffer);
					inputs.strands = import(u8"HairProjectTestStrands", strandBuffer);
					inputs.clusters = import(u8"HairProjectTestClusters", clusterBuffer);
					inputs.strandCount = static_cast<uint32_t>(strands.size());
					inputs.pointCount = static_cast<uint32_t>(points.size());
					inputs.segmentCount = segmentCount;
					inputs.maxRadius = kMaxRadius;
					inputs.widthScale = widthScale;
					inputs.lodKeep = lodKeep;
					// グルーム → ワールド = 平行移動(列ベクトルの規約: 4 列目が移動)。
					inputs.localToWorld = Matrix44f::FromColumns(Vector4f{ 1.0f, 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, 1.0f, 0.0f, 0.0f },
						Vector4f{ 0.0f, 0.0f, 1.0f, 0.0f }, Vector4f{ translation[0], translation[1], translation[2], 1.0f });
					const RGBufferHandle segments{ _project->AddPass(graph, view, inputs) };
					const HairRasterOutput raster{ _raster->AddPass(graph, view, segments, segmentCount, RGBufferHandle{}, RGTextureHandle{}, {}) };

					const RGBufferHandle segmentReadbackHandle{ graph.ImportBuffer(u8"HairProjectTestSegmentReadback", segmentReadback,
						rhi::BufferDesc{ .sizeInBytes = segmentBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					const RGBufferHandle colorReadbackHandle{ graph.ImportBuffer(u8"HairProjectTestColorReadback", colorReadback,
						rhi::BufferDesc{ .sizeInBytes = rowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGBufferReadAccess segments{};
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"HairProjectTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.segments = builder.Read(segments, rhi::PipelineAccess::CopySrc);
							data.color = builder.Read(graph.CreateSRV(raster.color), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(segmentReadbackHandle, rhi::PipelineAccess::CopyDst);
							(void)builder.Write(colorReadbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[segmentReadback, colorReadback, segmentBytes, color = raster.color](
							const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(segmentReadback, 0, registry.GetBuffer(data.segments), 0, segmentBytes);
							ctx.CopyTextureToBuffer(colorReadback, 0, registry.GetTexture(color), 0, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				Result result{};
				result.segments.resize(segmentCount);
				std::memcpy(result.segments.data(), _device->GetMappedAddress(segmentReadback), segmentBytes);
				result.coverage.resize(static_cast<size_t>(kSize) * kSize);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(colorReadback)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					const uint16_t* row{ reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * rowPitch) };
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						result.coverage[static_cast<size_t>(y) * kSize + x] = 1.0f - HalfToFloat(row[x * 4 + 3]);
					}
				}
				_device->DestroyBuffer(segmentReadback);
				_device->DestroyBuffer(colorReadback);
				return result;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<HairProjectPass> _project{};
			std::unique_ptr<HairRasterPass> _raster{};
			std::vector<rhi::BufferHandle> _buffers{};
		};
	}

	/**
	* 線分の端点・奥行き・幅・点の番号が CPU の参照と一致する(量子化の復号・平行移動・透視投影・画素の向き)。
	* 線分はストランドごとの決まった位置(segmentOffset)へ、根 → 先の順に書かれる。
	*/
	TEST_F(HairProjectPassTest, SegmentsMatchTheCpuProjection)
	{
		const float translation[3]{ 0.25f, -0.1f, -5.0f };
		const std::vector<std::vector<HairPackedPoint>> strands{
			{ MakePoint(-0.6f, 0.3f, 0.2f, 255), MakePoint(-0.1f, 0.5f, 0.0f, 128), MakePoint(0.4f, 0.1f, -0.3f, 64) },
			{ MakePoint(0.7f, -0.8f, 0.9f, 200), MakePoint(0.2f, -0.2f, 0.5f, 200) },
		};
		const Result result{ Run(strands, translation, /*widthScale*/ 2.0f) };
		ASSERT_EQ(result.segments.size(), 3u);

		const float pixelsPerUnit{ 1.0f / std::tan(kFovY * 0.5f) * kSize * 0.5f };
		uint32_t segmentIndex{ 0 };
		for (size_t strand{ 0 }; strand < strands.size(); ++strand)
		{
			for (size_t i{ 1 }; i < strands[strand].size(); ++i, ++segmentIndex)
			{
				SCOPED_TRACE("strand " + std::to_string(strand) + " segment " + std::to_string(i - 1));
				const Projected a{ ProjectCpu(strands[strand][i - 1], translation) };
				const Projected b{ ProjectCpu(strands[strand][i], translation) };
				const HairScreenSegment& s{ result.segments[segmentIndex] };
				EXPECT_NEAR(s.p0[0], a.x, 0.01f);
				EXPECT_NEAR(s.p0[1], a.y, 0.01f);
				EXPECT_NEAR(s.p1[0], b.x, 0.01f);
				EXPECT_NEAR(s.p1[1], b.y, 0.01f);
				EXPECT_NEAR(s.z0, a.distance, 1.0e-4f);
				EXPECT_NEAR(s.z1, b.distance, 1.0e-4f);
				const float expectedWidth{ (a.radius + b.radius) * 2.0f * pixelsPerUnit / (0.5f * (a.distance + b.distance)) };
				EXPECT_NEAR(s.width, expectedWidth, expectedWidth * 1.0e-3f);
				// 点の番号 = 点バッファの中の根側の点(ストランド 0 は 0〜、ストランド 1 は 3〜)。根 / 先の印とストランド乱数(8bit)。
				EXPECT_EQ(s.packed & HairScreenSegment::kPointMask, static_cast<uint32_t>((strand == 0 ? 0 : 3) + i - 1));
				EXPECT_EQ((s.packed & HairScreenSegment::kRoot) != 0, i == 1);
				EXPECT_EQ((s.packed & HairScreenSegment::kTip) != 0, i + 1 == strands[strand].size());
				EXPECT_EQ(s.packed >> 24, strand == 0 ? 64u : 192u); // 乱数 0.25 / 0.75
			}
		}
		// 画素の向き(前提の確認): +X は右、+Y は上(画素の y は小さくなる)。
		EXPECT_GT(result.segments[0].p1[0], result.segments[0].p0[0]);
		EXPECT_LT(result.segments[0].p1[1], result.segments[0].p0[1]);
	}

	/** 本数 LOD: ストランド乱数 ≥ lodKeep のストランドは全線分が長さ 0 で書かれる(件数は変わらない)。乱数 < lodKeep はそのまま。 */
	TEST_F(HairProjectPassTest, StrandsAtOrAboveTheLodKeepFractionAreDropped)
	{
		const float translation[3]{ 0.0f, 0.0f, -5.0f };
		// 乱数は (i + 0.5) / 4 = 0.125, 0.375, 0.625, 0.875。
		const std::vector<std::vector<HairPackedPoint>> strands{
			{ MakePoint(-0.6f, 0.3f, 0.2f, 255), MakePoint(-0.1f, 0.5f, 0.0f, 128) },
			{ MakePoint(0.7f, -0.8f, 0.9f, 200), MakePoint(0.2f, -0.2f, 0.5f, 200) },
			{ MakePoint(-0.3f, -0.3f, 0.0f, 200), MakePoint(0.3f, 0.3f, 0.0f, 200) },
			{ MakePoint(0.5f, 0.5f, 0.1f, 200), MakePoint(0.6f, -0.5f, 0.1f, 200) },
		};
		const Result result{ Run(strands, translation, 1.0f, /*lodKeep*/ 0.5f) };
		ASSERT_EQ(result.segments.size(), 4u);
		for (size_t i{ 0 }; i < 4; ++i)
		{
			const HairScreenSegment& s{ result.segments[i] };
			const bool dropped{ i >= 2 };
			EXPECT_EQ(s.width == 0.0f && s.p0[0] == s.p1[0] && s.p0[1] == s.p1[1], dropped) << "strand " << i;
		}
	}

	/** 視点より手前(near より近い)に掛かる線分は長さ 0 で書かれ、何も描かれない。件数は変わらない。 */
	TEST_F(HairProjectPassTest, SegmentsCrossingTheNearPlaneAreDegenerate)
	{
		const float translation[3]{ 0.0f, 0.0f, -0.5f };
		// 2 点目が視点の後ろ(ワールド z = +0.4)。
		const std::vector<std::vector<HairPackedPoint>> strands{
			{ MakePoint(0.0f, 0.0f, -0.5f, 255), MakePoint(0.1f, 0.0f, 0.9f, 255), MakePoint(0.2f, 0.0f, -0.5f, 255) },
		};
		const Result result{ Run(strands, translation) };
		ASSERT_EQ(result.segments.size(), 2u);
		for (const HairScreenSegment& s : result.segments)
		{
			EXPECT_EQ(s.p0[0], s.p1[0]);
			EXPECT_EQ(s.p0[1], s.p1[1]);
		}
		double sum{ 0.0 };
		for (const float value : result.coverage) { sum += value; }
		EXPECT_EQ(sum, 0.0);
	}

	/** 投影 → ラスタ: 画面上の被覆の合計 = 画面上の幅 × 長さ(投影の出力がそのままラスタの入力になる)。 */
	TEST_F(HairProjectPassTest, ProjectedStrandRastersWithItsScreenWidthAndLength)
	{
		const float translation[3]{ 0.0f, 0.0f, -4.0f };
		const std::vector<std::vector<HairPackedPoint>> strands{
			{ MakePoint(-0.9f, -0.5f, 0.0f, 255), MakePoint(-0.3f, 0.1f, 0.0f, 255), MakePoint(0.3f, 0.2f, 0.0f, 255),
				MakePoint(0.9f, 0.7f, 0.0f, 255) },
		};
		const Result result{ Run(strands, translation, /*widthScale*/ 8.0f) };
		double expected{ 0.0 };
		for (const HairScreenSegment& s : result.segments)
		{
			expected += static_cast<double>(s.width) * std::hypot(s.p1[0] - s.p0[0], s.p1[1] - s.p0[1]);
		}
		double sum{ 0.0 };
		for (const float value : result.coverage) { sum += value; }
		ASSERT_GT(expected, 10.0);
		// 折れ曲がりの内側の重なり(既知の近似)ぶんだけ許す。端と折れ曲がりの外側は厳密 / 丸い継ぎ手。
		EXPECT_NEAR(sum, expected, expected * 0.02);
	}
}
