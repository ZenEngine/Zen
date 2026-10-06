#include "TestBenchDevice.h" // 計測用のデバイス(検証なし)
#include "Hair/HairRasterPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 髪のラスタ(タイル単位の書き込み型 + 画素ごとの層。Passes/HairRaster.slang / Docs/Design/StrandHair.md §4.3〜§4.5 / §13.1)の
// GPU 検証。見るのは被覆(= 1 − 透過率)と、点の色を線分に沿って補間して手前から合成した色。
namespace zen::test
{
	namespace
	{
		constexpr float kNear{ 0.1f };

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

		[[nodiscard]] HairScreenSegment MakeSegment(const float x0, const float y0, const float x1, const float y1,
			const float width, const float z = 1.0f, const uint32_t pointIndex = 0, const bool root = true, const bool tip = true,
			const uint32_t random8 = 255)
		{
			HairScreenSegment s{};
			s.p0[0] = x0; s.p0[1] = y0;
			s.p1[0] = x1; s.p1[1] = y1;
			s.z0 = z; s.z1 = z;
			s.width = width;
			// 既定 = 1 本だけのストランド(根でも先でもある)。乱数 255 = 間引きでは最初に落ちる階級。
			s.packed = HairScreenSegment::Pack(pointIndex, root, tip, random8);
			return s;
		}

		struct RasterResult final
		{
			std::vector<float> coverage{}; // 画素ごとの 1 − 透過率
			std::vector<float> rgb{};      // 画素ごとの色(α 乗算済みの合成。3 成分)
			std::vector<float> depth{};    // 画素ごとの HairDepth(視点距離。0 = 書かれていない)
			HairRasterStats stats{};
			uint32_t width{ 0 };
			uint32_t height{ 0 };

			[[nodiscard]] float At(const uint32_t x, const uint32_t y) const { return coverage[static_cast<size_t>(y) * width + x]; }
			[[nodiscard]] float Color(const uint32_t x, const uint32_t y, const uint32_t c) const
			{
				return rgb[(static_cast<size_t>(y) * width + x) * 3 + c];
			}
			[[nodiscard]] double Sum() const
			{
				double sum{ 0.0 };
				for (const float value : coverage) { sum += value; }
				return sum;
			}
		};

		class HairRasterPassTest : public ::testing::Test
		{
		protected:
			/** 合否のテストは検証つき。計測(Bench)は CreateBenchDevice(検証なし)で上書きする。 */
			[[nodiscard]] virtual std::unique_ptr<rhi::Device> CreateDevice() const
			{
				return rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
			}

			void SetUp() override
			{
				_device = CreateDevice();
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_profiler = std::make_unique<RenderGraphProfiler>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_pass = std::make_unique<HairRasterPass>(*_device, *_shaders, *_psoCache);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_pass.reset();
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** 点ごとの色(float4 × 点の数)を GPU バッファへ上げる。 */
			[[nodiscard]] rhi::BufferHandle UploadColors(const std::vector<float>& rgba)
			{
				const size_t bytes{ rgba.size() * sizeof(float) };
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairTestColors" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairTestColorStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), rgba.data(), bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			/** 線分の列を GPU バッファへ上げる(raw SRV で読める状態にする)。 */
			[[nodiscard]] rhi::BufferHandle UploadSegments(const std::vector<HairScreenSegment>& segments)
			{
				const size_t bytes{ (std::max)(segments.size(), size_t{ 1 }) * sizeof(HairScreenSegment) };
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairTestSegments" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"HairTestSegmentStaging" }) };
				if (!segments.empty())
				{
					std::memcpy(_device->GetMappedAddress(staging), segments.data(), segments.size() * sizeof(HairScreenSegment));
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			/** 不透明の深度(R32F・reverse-Z: depth = near / viewZ)。viewZ[x, y] を渡す。 */
			[[nodiscard]] rhi::TextureHandle CreateDepth(const uint32_t width, const uint32_t height, const std::vector<float>& viewZ)
			{
				std::vector<float> depth(viewZ.size());
				for (size_t i{ 0 }; i < viewZ.size(); ++i) { depth[i] = kNear / viewZ[i]; }
				rhi::TextureCreateDesc desc{};
				desc.width = width;
				desc.height = height;
				desc.format = rhi::TextureFormat::R32_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"HairTestDepth";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairTestDepthStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < height; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes, depth.data() + static_cast<size_t>(y) * width, static_cast<size_t>(width) * 4);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return texture;
			}

			/**
			* ラスタを 1 回走らせる。readback = false なら画像と統計を読み戻さない(計測用)。
			* 戻り値の elapsedMs = グラフの実行開始から GPU の完了待ちまでの壁時計。
			*/
			RasterResult Run(const rhi::BufferHandle segments, const uint32_t segmentCount, const uint32_t width, const uint32_t height,
				const HairRasterSettings& settings = {}, const rhi::TextureHandle depth = {}, double* elapsedMs = nullptr,
				const bool readback = true, const rhi::BufferHandle colors = {})
			{
				const uint64_t depthRowPitch{ static_cast<uint64_t>(width) * 4 };
				const rhi::BufferHandle depthReadback{ _device->CreateBuffer({ .sizeInBytes = depthRowPitch * height,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairTestDepthReadback" }) };
				const rhi::BufferHandle statsReadback{ _device->CreateBuffer({ .sizeInBytes = sizeof(HairRasterStats),
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairTestStatsReadback" }) };
				const uint64_t rowPitch{ static_cast<uint64_t>(width) * 8 };
				const rhi::BufferHandle colorReadback{ _device->CreateBuffer({ .sizeInBytes = rowPitch * height,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairTestColorReadback" }) };

				_device->BeginFrame();
				_profiler->BeginFrame();
				// パスごとの GPU 時間(MaxFramesInFlight フレーム前のぶんが回収される)。同じ設定で続けて回す計測のためのもの。
				_lastRasterGpuMs = 0.0;
				_lastTotalGpuMs = 0.0;
				for (const RenderGraphProfiler::PassTiming& timing : _profiler->GetLatestTimings())
				{
					const char* name{ AsChar(timing.passName.c_str()) };
					if (std::strncmp(name, "Hair.", 5) == 0)
					{
						_lastTotalGpuMs += timing.milliseconds;
						if (std::strcmp(name, "Hair.Raster") == 0)
						{
							_lastRasterGpuMs = timing.milliseconds;
						}
					}
				}
				PlatformInstant start{ PlatformInstant::Now() };
				{
					RenderGraph graph{ *_device, *_pool, _profiler.get() };
					RenderView view{};
					view.SetDimensions(width, height);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f,
						static_cast<float>(width) / static_cast<float>(height), kNear));

					const RGBufferHandle segmentHandle{ graph.ImportBuffer(u8"HairTestSegments", segments, _device->GetBufferDesc(segments),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					const RGTextureHandle depthHandle{ depth.IsValid()
						? graph.ImportTexture(u8"HairTestDepth", depth, _device->GetTextureDesc(depth),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute)
						: RGTextureHandle{} };
					const RGBufferHandle colorHandle{ colors.IsValid()
						? graph.ImportBuffer(u8"HairTestColors", colors, _device->GetBufferDesc(colors),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute)
						: RGBufferHandle{} };
					const HairRasterOutput output{ _pass->AddPass(graph, view, segmentHandle, segmentCount, colorHandle, depthHandle, settings) };
					const RGBufferHandle depthReadbackHandle{ graph.ImportBuffer(u8"HairTestDepthReadback", depthReadback,
						rhi::BufferDesc{ .sizeInBytes = depthRowPitch * height, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					const RGBufferHandle statsReadbackHandle{ graph.ImportBuffer(u8"HairTestStatsReadback", statsReadback,
						rhi::BufferDesc{ .sizeInBytes = sizeof(HairRasterStats), .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };

					const RGBufferHandle colorReadbackHandle{ graph.ImportBuffer(u8"HairTestColorReadback", colorReadback,
						rhi::BufferDesc{ .sizeInBytes = rowPitch * height, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
						RGTextureSRV depth{};
						RGBufferReadAccess stats{};
					};
					graph.AddComputePass<CopyData>(u8"HairTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(output.color), rhi::PipelineAccess::CopySrc);
							data.depth = builder.Read(graph.CreateSRV(output.depth), rhi::PipelineAccess::CopySrc);
							data.stats = builder.Read(output.stats, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(depthReadbackHandle, rhi::PipelineAccess::CopyDst);
							(void)builder.Write(colorReadbackHandle, rhi::PipelineAccess::CopyDst);
							(void)builder.Write(statsReadbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[colorReadback, statsReadback, depthReadback, color = output.color, hairDepth = output.depth, readback](
							const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							// 統計は常に写す(小さい)。画像は計測では写さない(コピーの時間を測定に入れない)。
							ctx.CopyBuffer(statsReadback, 0, registry.GetBuffer(data.stats), 0, sizeof(HairRasterStats));
							if (readback)
							{
								ctx.CopyTextureToBuffer(colorReadback, 0, registry.GetTexture(color), 0, 0);
								ctx.CopyTextureToBuffer(depthReadback, 0, registry.GetTexture(hairDepth), 0, 0);
							}
						});
					graph.Compile();
					start = PlatformInstant::Now();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();
				if (elapsedMs != nullptr)
				{
					*elapsedMs = static_cast<double>(PlatformInstant::Now().DurationSince(start).AsNanoSeconds()) * 1.0e-6;
				}

				RasterResult result{};
				result.width = width;
				result.height = height;
				std::memcpy(&result.stats, _device->GetMappedAddress(statsReadback), sizeof(HairRasterStats));
				_device->DestroyBuffer(statsReadback);
				if (readback)
				{
					result.coverage.resize(static_cast<size_t>(width) * height);
					result.rgb.resize(static_cast<size_t>(width) * height * 3);
					result.depth.resize(static_cast<size_t>(width) * height);
					const uint8_t* depthMapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(depthReadback)) };
					for (uint32_t y{ 0 }; y < height; ++y)
					{
						std::memcpy(result.depth.data() + static_cast<size_t>(y) * width, depthMapped + static_cast<size_t>(y) * depthRowPitch,
							static_cast<size_t>(width) * 4);
					}
					const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(colorReadback)) };
					for (uint32_t y{ 0 }; y < height; ++y)
					{
						const uint16_t* row{ reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * rowPitch) };
						for (uint32_t x{ 0 }; x < width; ++x)
						{
							result.coverage[static_cast<size_t>(y) * width + x] = 1.0f - HalfToFloat(row[x * 4 + 3]);
							for (uint32_t c{ 0 }; c < 3; ++c)
							{
								result.rgb[(static_cast<size_t>(y) * width + x) * 3 + c] = HalfToFloat(row[x * 4 + c]);
							}
						}
					}
				}
				_device->DestroyBuffer(colorReadback);
				_device->DestroyBuffer(depthReadback);
				return result;
			}

			[[nodiscard]] RasterResult RunSegments(const std::vector<HairScreenSegment>& segments, const uint32_t size = 128,
				const HairRasterSettings& settings = {}, const rhi::TextureHandle depth = {}, const std::vector<float>& pointColors = {})
			{
				return Run(UploadSegments(segments), static_cast<uint32_t>(segments.size()), size, size, settings, depth, nullptr, true,
					pointColors.empty() ? rhi::BufferHandle{} : UploadColors(pointColors));
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<RenderGraphProfiler> _profiler{};
			double _lastRasterGpuMs{ 0.0 }; // 直前の Run で回収できた(MaxFramesInFlight 前の)Hair.Raster の GPU 時間
			double _lastTotalGpuMs{ 0.0 };  // 同じく Hair.* の合計
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<HairRasterPass> _pass{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
		};

		/** 計測用の fixture: デバイスは CreateBenchDevice(検証なし。TestBenchDevice.h)。 */
		class HairRasterPassBench : public HairRasterPassTest
		{
		protected:
			[[nodiscard]] std::unique_ptr<rhi::Device> CreateDevice() const override { return CreateBenchDevice(); }
		};
	}

	/**
	* 被覆は帯と画素の重なり面積: どの向き・どの太さでも、画素格子上の被覆の合計 = 幅 × 長さ。
	* (1 画素幅の箱で近似すると 45° で約 12% 多く出る。画素への所属は中心の射影 t で切るので、端のぶんの誤差は幅 × 1 画素程度。)
	*/
	TEST_F(HairRasterPassTest, CoverageSumsToWidthTimesLengthAtAnyAngle)
	{
		constexpr float kLength{ 80.0f };
		for (const float width : { 0.25f, 1.0f, 2.5f })
		{
			for (const float angleDegrees : { 0.0f, 17.0f, 45.0f, 73.0f, 90.0f })
			{
				const float angle{ Math::DegreesToRadians(angleDegrees) };
				const float x0{ 20.37f };
				const float y0{ 18.61f };
				const RasterResult result{ RunSegments({ MakeSegment(x0, y0,
					x0 + std::cos(angle) * kLength, y0 + std::sin(angle) * kLength, width) }) };
				const double expected{ static_cast<double>(width) * kLength };
				EXPECT_NEAR(result.Sum(), expected, expected * 0.02) << "幅 " << width << " 角度 " << angleDegrees;
			}
		}
	}

	/** 線分が無ければ全画素 透過率 1。画面の外の線分は何も描かない(範囲外のタイルへ書かない)。 */
	TEST_F(HairRasterPassTest, NoSegmentsOrOffscreenSegmentsLeaveTheImageEmpty)
	{
		EXPECT_EQ(RunSegments({}).Sum(), 0.0);
		const RasterResult offscreen{ RunSegments({ MakeSegment(-500.0f, -40.0f, -300.0f, -20.0f, 2.0f),
			MakeSegment(400.0f, 30.0f, 900.0f, 60.0f, 2.0f) }) };
		EXPECT_EQ(offscreen.Sum(), 0.0);
	}

	/** 重なった線分は透過率の積で合成される(奥行きが違っても同じでも)。 */
	TEST_F(HairRasterPassTest, OverlappingSegmentsMultiplyTransmittance)
	{
		const HairScreenSegment a{ MakeSegment(20.3f, 60.4f, 100.3f, 60.4f, 0.8f, /*z*/ 1.0f) };
		const HairScreenSegment b{ MakeSegment(60.2f, 20.6f, 60.2f, 100.6f, 0.6f, /*z*/ 3.0f) };
		// 奥行きが線分の中で大きく変わる線分。
		HairScreenSegment c{ MakeSegment(25.7f, 30.1f, 95.7f, 96.1f, 0.7f) };
		c.z0 = 0.5f;
		c.z1 = 20.0f;
		const RasterResult onlyA{ RunSegments({ a }) };
		const RasterResult onlyB{ RunSegments({ b }) };
		const RasterResult onlyC{ RunSegments({ c }) };
		const RasterResult all{ RunSegments({ a, b, c }) };
		float worst{ 0.0f };
		for (size_t i{ 0 }; i < all.coverage.size(); ++i)
		{
			const float expected{ 1.0f - (1.0f - onlyA.coverage[i]) * (1.0f - onlyB.coverage[i]) * (1.0f - onlyC.coverage[i]) };
			worst = (std::max)(worst, std::abs(all.coverage[i] - expected));
		}
		EXPECT_LT(worst, 2.0e-3f);
		EXPECT_NEAR(onlyC.Sum(), 0.7 * std::hypot(70.0, 66.0), 0.7 * std::hypot(70.0, 66.0) * 0.02);
	}

	/** 折れ線の継ぎ目(一直線)で二重に数えない: 2 本に分けても 1 本と同じ画像。 */
	TEST_F(HairRasterPassTest, CollinearJointIsNotDoubleCounted)
	{
		const float x0{ 15.3f }, y0{ 22.7f }, x2{ 105.3f }, y2{ 71.7f };
		const float x1{ (x0 + x2) * 0.5f }, y1{ (y0 + y2) * 0.5f };
		const RasterResult whole{ RunSegments({ MakeSegment(x0, y0, x2, y2, 0.9f) }) };
		const RasterResult split{ RunSegments({ MakeSegment(x0, y0, x1, y1, 0.9f, 1.0f, 0, /*root*/ true, /*tip*/ false),
			MakeSegment(x1, y1, x2, y2, 0.9f, 1.0f, 0, /*root*/ false, /*tip*/ true) }) };
		float worst{ 0.0f };
		for (size_t i{ 0 }; i < whole.coverage.size(); ++i)
		{
			worst = (std::max)(worst, std::abs(whole.coverage[i] - split.coverage[i]));
		}
		EXPECT_LT(worst, 2.0e-3f);
	}

	/** 不透明より奥の髪は描かない(画素単位の深度判定)。 */
	TEST_F(HairRasterPassTest, HairBehindOpaqueDepthIsRejectedPerPixel)
	{
		constexpr uint32_t kSize{ 128 };
		// 右半分だけ、髪(z = 2)より手前(z = 1)に不透明がある。
		std::vector<float> viewZ(static_cast<size_t>(kSize) * kSize);
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				viewZ[static_cast<size_t>(y) * kSize + x] = x < kSize / 2 ? 50.0f : 1.0f;
			}
		}
		const rhi::TextureHandle depth{ CreateDepth(kSize, kSize, viewZ) };
		const std::vector<HairScreenSegment> segments{ MakeSegment(10.5f, 40.3f, 118.5f, 40.3f, 1.5f, /*z*/ 2.0f) };
		const RasterResult result{ RunSegments(segments, kSize, {}, depth) };
		const RasterResult unoccluded{ RunSegments(segments, kSize) };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				if (x < kSize / 2)
				{
					ASSERT_EQ(result.At(x, y), unoccluded.At(x, y)) << "画素 (" << x << ", " << y << ")";
				}
				else
				{
					ASSERT_EQ(result.At(x, y), 0.0f) << "画素 (" << x << ", " << y << ")";
				}
			}
		}
		EXPECT_GT(result.Sum(), 10.0);
	}

	/**
	* 薄い毛が大量に重なっても透過率の積が合う(層の数 8 を超えたぶんは最後の層へ混ざる。透過率は 16bit)。
	* 幅 0.002 画素の毛を 1 画素あたり約 1000 本: 透過率 = (1 − 0.002)^1000 ≒ 0.135。
	*/
	TEST_F(HairRasterPassTest, ManyThinOverlappingStrandsAccumulateAccurately)
	{
		constexpr uint32_t kCount{ 6000 };
		constexpr float kWidth{ 0.002f };
		std::vector<HairScreenSegment> segments(kCount);
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			// 画素の行 65〜70 の中に 1000 本ずつ(行の境界には置かない)。列は 65〜70 の 6 画素を覆う。
			const float y{ 65.0f + 6.0f * (static_cast<float>(i) + 0.5f) / kCount };
			segments[i] = MakeSegment(65.0f, y, 71.0f, y, kWidth);
		}
		// 1 タイルに 6000 本: 既定の上限(4096)だと間引かれるので、このテストでは上限を外す(間引きは別のテストで見る)。
		HairRasterSettings unlimited{};
		unlimited.maxTileEntries = 100000;
		const RasterResult result{ RunSegments(segments, 128, unlimited) };
		const float expected{ 1.0f - std::pow(1.0f - kWidth, 1000.0f) };
		for (uint32_t y{ 65 }; y <= 70; ++y)
		{
			for (uint32_t x{ 65 }; x <= 70; ++x)
			{
				EXPECT_NEAR(result.At(x, y), expected, expected * 0.03f) << "画素 (" << x << ", " << y << ")";
			}
		}
		EXPECT_EQ(result.At(64, 67), 0.0f);
		EXPECT_EQ(result.At(71, 67), 0.0f);
		// 1 画素より太い毛(被覆 1)が大量に重なっても不透明のまま。
		std::vector<HairScreenSegment> thick(400, MakeSegment(20.0f, 40.5f, 60.0f, 40.5f, 3.0f));
		EXPECT_GT(RunSegments(thick).At(40, 40), 0.999f);

		EXPECT_EQ(result.stats.reducedTiles, 0u);
		EXPECT_EQ(result.stats.emptyTiles, 0u);
	}

	/**
	* 色: 点の色を線分に沿って補間し、被覆を掛けて書く(α 乗算済み)。色バッファが無ければ白。
	* 線分の中央が画素の中央を通る幅 1 の水平線: 画素の被覆 = 1、色 = その位置で補間した点の色。
	*/
	TEST_F(HairRasterPassTest, VertexColorsAreInterpolatedAlongTheSegment)
	{
		// 点 0 = (1, 0, 0)、点 1 = (0, 0, 2)。x = 16 → 80 の水平線(y = 40.5 = 画素の行 40 の中央)。
		const std::vector<float> colors{ 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 2.0f, 1.0f };
		const std::vector<HairScreenSegment> segments{ MakeSegment(16.0f, 40.5f, 80.0f, 40.5f, 1.0f, 1.0f, /*pointIndex*/ 0) };
		const RasterResult result{ RunSegments(segments, 128, {}, {}, colors) };
		for (const uint32_t x : { 16u, 31u, 48u, 79u })
		{
			const float t{ (static_cast<float>(x) + 0.5f - 16.0f) / 64.0f };
			EXPECT_NEAR(result.At(x, 40), 1.0f, 1.0e-3f) << "x=" << x;
			// 色は R11G11B10F を経由する(仮数 6 / 5 bit = 相対 1.6% / 3.1%)。
			EXPECT_NEAR(result.Color(x, 40, 0), 1.0f - t, 0.02f) << "x=" << x;
			EXPECT_NEAR(result.Color(x, 40, 1), 0.0f, 1.0e-4f) << "x=" << x;
			EXPECT_NEAR(result.Color(x, 40, 2), 2.0f * t, 0.07f) << "x=" << x;
		}
		// 色バッファなし = 白 × 被覆。
		const RasterResult white{ RunSegments(segments) };
		EXPECT_NEAR(white.Color(48, 40, 0), 1.0f, 0.02f);
		EXPECT_NEAR(white.Color(48, 40, 1), 1.0f, 0.02f);
		EXPECT_NEAR(white.Color(48, 40, 2), 1.0f, 0.04f);
	}

	/**
	* 層の合成は奥行きの順(手前から): 色 = 手前の色 × 手前の被覆 + 奥の色 × 奥の被覆 ×(1 − 手前の被覆)。
	* 線分をバッファに並べる順を入れ替えても結果は同じ(書き込みの順に依らない)。
	*/
	TEST_F(HairRasterPassTest, LayersCompositeFrontToBackRegardlessOfSubmissionOrder)
	{
		// 赤(点 0・1)= 手前 z 1、緑(点 2・3)= 奥 z 3。どちらも幅 0.5 の水平線で、同じ画素の行(40)に重なる。
		const std::vector<float> colors{
			1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f,
			0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f };
		const HairScreenSegment nearRed{ MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.5f, 1.0f, 0) };
		const HairScreenSegment farGreen{ MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.5f, 3.0f, 2) };
		const RasterResult a{ RunSegments({ nearRed, farGreen }, 128, {}, {}, colors) };
		const RasterResult b{ RunSegments({ farGreen, nearRed }, 128, {}, {}, colors) };
		for (const uint32_t x : { 24u, 60u, 95u })
		{
			EXPECT_NEAR(a.Color(x, 40, 0), 0.5f, 0.01f) << "手前の赤: 被覆 0.5";
			EXPECT_NEAR(a.Color(x, 40, 1), 0.25f, 0.01f) << "奥の緑: 被覆 0.5 × 手前の透過率 0.5";
			EXPECT_NEAR(a.At(x, 40), 0.75f, 2.0e-3f);
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				EXPECT_EQ(a.Color(x, 40, c), b.Color(x, 40, c)) << "線分の並び順で結果が変わった(x=" << x << " c=" << c << ")";
			}
		}
	}

	/**
	* 層の数(8)を超えて重なっても、手前の層の色が支配する: 手前に不透明な赤 1 本、その奥に半透明の緑 20 本。
	* 赤が全部を隠す(緑は出ない)。逆に緑が手前なら、厳密には赤は (1 − 0.3)^20 ≒ 0.0008 しか見えない。
	* 8 層目より奥の 14 個は「互いの遮りを無視した平均」になるので赤が少し多く出る(約 0.017。既知の近似)が、
	* 手前 7 層の透過率(0.082)を超えては漏れない。線分の並び順には依らない。
	*/
	TEST_F(HairRasterPassTest, MoreFragmentsThanLayersStillRespectDepthOrder)
	{
		std::vector<float> colors{ 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f };
		const auto build = [](const float redZ)
		{
			std::vector<HairScreenSegment> segments{};
			for (uint32_t i{ 0 }; i < 20; ++i)
			{
				segments.push_back(MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.3f, 2.0f + 0.01f * static_cast<float>(i), 2));
			}
			segments.insert(segments.begin() + 7, MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 1.0f, redZ, 0));
			return segments;
		};
		const RasterResult redInFront{ RunSegments(build(1.0f), 128, {}, {}, colors) };
		EXPECT_NEAR(redInFront.Color(60, 40, 0), 1.0f, 0.02f);
		EXPECT_LT(redInFront.Color(60, 40, 1), 1.0e-3f) << "不透明な手前の層の奥が漏れている";
		const RasterResult redBehind{ RunSegments(build(5.0f), 128, {}, {}, colors) };
		EXPECT_NEAR(redBehind.Color(60, 40, 1), 1.0f - std::pow(0.7f, 20.0f), 0.03f) << "緑 20 層の合成";
		EXPECT_LT(redBehind.Color(60, 40, 0), 0.03f) << "奥の赤が、手前の層を通り抜けて漏れている";
		EXPECT_GT(redBehind.At(60, 40), 0.999f);
		// 並べる順を逆にしても同じ(あふれた層の合成が到着順に依らない)。
		std::vector<HairScreenSegment> reversed{ build(5.0f) };
		std::reverse(reversed.begin(), reversed.end());
		const RasterResult redBehindReversed{ RunSegments(reversed, 128, {}, {}, colors) };
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			EXPECT_NEAR(redBehindReversed.Color(60, 40, c), redBehind.Color(60, 40, c), 5.0e-3f) << "c=" << c;
		}
	}

	/**
	* ストランドの端(根・先)は厳密な重なり面積: 端が画素の途中にあっても、被覆の合計 = 幅 × 長さ(細い毛・斜めでも)。
	* 画素の中心で切る近似だと、端の位置によって過大にも過小にもなる。
	*/
	TEST_F(HairRasterPassTest, StrandEndsUseTheExactOverlapArea)
	{
		for (const float width : { 0.2f, 1.0f })
		{
			for (const float angleDegrees : { 0.0f, 31.0f, 45.0f })
			{
				for (const float offset : { 0.0f, 0.27f, 0.5f, 0.81f })
				{
					// 短い毛(長さ 6.3 画素)= 端の誤差が全体に効く。
					const float angle{ Math::DegreesToRadians(angleDegrees) };
					const float x0{ 40.0f + offset };
					const float y0{ 50.0f + offset * 0.6f };
					const RasterResult result{ RunSegments({ MakeSegment(x0, y0, x0 + std::cos(angle) * 6.3f, y0 + std::sin(angle) * 6.3f, width) }) };
					const double expected{ static_cast<double>(width) * 6.3 };
					EXPECT_NEAR(result.Sum(), expected, expected * 0.01) << "幅 " << width << " 角度 " << angleDegrees << " ずれ " << offset;
				}
			}
		}
	}

	/**
	* 折れ曲がり: 外側の扇形は丸い継ぎ手で埋まる(隙間が空かない)。内側は 2 本の帯が重なって少し濃く出る(既知の近似)。
	* 60° 折れた太さ 3 の折れ線: 継ぎ目の頂点の周り(外側)に被覆 0 の穴が無いこと、被覆の合計が幅 × 長さ + 継ぎ手ぶんに近いこと。
	*/
	TEST_F(HairRasterPassTest, BendsAreFilledWithARoundJoin)
	{
		const float jx{ 64.3f }, jy{ 64.6f };
		const float angle{ Math::DegreesToRadians(60.0f) };
		const float width{ 3.0f };
		const std::vector<HairScreenSegment> segments{
			MakeSegment(jx - 40.0f, jy, jx, jy, width, 1.0f, 0, /*root*/ true, /*tip*/ false),
			MakeSegment(jx, jy, jx + std::cos(angle) * 40.0f, jy + std::sin(angle) * 40.0f, width, 1.0f, 0, /*root*/ false, /*tip*/ true),
		};
		const RasterResult result{ RunSegments(segments) };
		// 外側(折れ曲がりの凸側 = 頂点から (+x, −y) 方向)の、頂点から半幅の内側にある画素は覆われている。
		const float outX{ std::cos(-angle * 0.5f) }, outY{ std::sin(-angle * 0.5f) };
		const uint32_t px{ static_cast<uint32_t>(jx + outX * 0.8f) };
		const uint32_t py{ static_cast<uint32_t>(jy + outY * 0.8f) };
		EXPECT_GT(result.At(px, py), 0.9f) << "折れ曲がりの外側に隙間がある";
		// 合計: 2 本の帯(幅 × 長さ)+ 外側の扇形(半径 w/2・中心角 60°)− 内側の重なり(同程度)= ほぼ幅 × 長さ。
		const double expected{ static_cast<double>(width) * 80.0 };
		EXPECT_NEAR(result.Sum(), expected, expected * 0.02);
	}

	/**
	* 予算(§4.3): 1 タイルの件数が上限を超えたら、ストランド乱数で本数を間引き(残す割合 g)、残した毛の被覆を 1/g 倍する。
	* 薄い毛が重なった状態では、間引く前と見かけの量がほぼ同じ。全体の上限でも収まらなければ、そのフレームは髪を描かない。
	*/
	TEST_F(HairRasterPassTest, OverBudgetTilesKeepAFractionAndScaleCoverage)
	{
		// 1 つのタイル(画素 64〜79)の中に、薄い毛 6000 本。乱数は位置と無相関(8bit を一巡する)。
		constexpr uint32_t kCount{ 6000 };
		std::vector<HairScreenSegment> segments(kCount);
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			const float y{ 66.0f + 6.0f * (static_cast<float>(i) + 0.5f) / kCount };
			segments[i] = MakeSegment(66.0f, y, 72.0f, y, 0.0005f, 1.0f, 0, true, true, (i * 97u) & 0xFFu);
		}
		HairRasterSettings unlimited{};
		unlimited.maxTileEntries = 100000;
		const RasterResult full{ RunSegments(segments, 128, unlimited) };
		const RasterResult reduced{ RunSegments(segments) }; // 既定の上限 4096
		EXPECT_EQ(full.stats.reducedTiles, 0u);
		EXPECT_EQ(full.stats.entryCount, kCount);
		EXPECT_GT(reduced.stats.reducedTiles, 0u) << "上限を超えたタイルが間引かれていない";
		EXPECT_EQ(reduced.stats.emptyTiles, 0u);
		EXPECT_LE(reduced.stats.entryCount, 4096u);
		EXPECT_GT(reduced.stats.entryCount, 2000u);
		// 幅 0.0005 × 行あたり 1000 本 = 画素の被覆は約 0.4(飽和していない = 間引きの補正が効いているかが見える)。
		ASSERT_GT(full.Sum(), 5.0);
		ASSERT_LT(full.Sum(), 30.0);
		EXPECT_NEAR(reduced.Sum(), full.Sum(), full.Sum() * 0.08) << "間引いた後の見かけの量が大きく変わった";

		// 全体の上限: どの段でも収まらない = 全タイル空(黙って進まない)。
		HairRasterSettings tiny{};
		tiny.maxEntries = 8;
		const RasterResult none{ RunSegments(segments, 128, tiny) };
		EXPECT_EQ(none.stats.globalLevel, HairRasterStats::kLevelEmpty);
		EXPECT_EQ(none.stats.entryCount, 0u);
		EXPECT_GT(none.stats.emptyTiles, 0u);
		EXPECT_EQ(none.Sum(), 0.0);

		// 1 タイルの上限: 最小の割合でも収まらないタイルだけ空にする。
		HairRasterSettings tinyTile{};
		tinyTile.maxTileEntries = 8;
		const RasterResult emptyTile{ RunSegments(segments, 128, tinyTile) };
		EXPECT_GT(emptyTile.stats.emptyTiles, 0u);
		EXPECT_EQ(emptyTile.At(68, 68), 0.0f);
	}

	/**
	* HairDepth: 手前から累積被覆が 0.5 を超えた層の視点距離を書く。超えない画素(細い毛 1 本)は 0。
	* 手前に細い毛(被覆 0.3)、奥に太い毛(被覆 1)があれば、0.5 を超えるのは奥の層 = 奥の距離。
	*/
	TEST_F(HairRasterPassTest, DepthIsWrittenWhereCoverageExceedsTheThreshold)
	{
		const std::vector<HairScreenSegment> segments{
			MakeSegment(20.0f, 30.5f, 100.0f, 30.5f, 1.0f, /*z*/ 2.0f),   // 行 30: 被覆 1
			MakeSegment(20.0f, 50.5f, 100.0f, 50.5f, 0.3f, /*z*/ 2.0f),   // 行 50: 被覆 0.3(書かない)
			MakeSegment(20.0f, 70.5f, 100.0f, 70.5f, 0.3f, /*z*/ 1.5f),   // 行 70: 手前に 0.3
			MakeSegment(20.0f, 70.5f, 100.0f, 70.5f, 1.0f, /*z*/ 4.0f),   //        奥に 1
		};
		const RasterResult result{ RunSegments(segments) };
		const auto depthAt = [&](const uint32_t x, const uint32_t y) { return result.depth[static_cast<size_t>(y) * result.width + x]; };
		// 深度の鍵は対数の 16bit(既定の範囲 0.05〜500m で相対 1.4e-4)。
		EXPECT_NEAR(depthAt(60, 30), 2.0f, 2.0f * 5.0e-4f);
		EXPECT_EQ(depthAt(60, 50), 0.0f);
		EXPECT_NEAR(depthAt(60, 70), 4.0f, 4.0f * 5.0e-4f);
		EXPECT_EQ(depthAt(60, 10), 0.0f) << "髪の無い画素";
	}

	/**
	* 32bit のアトミックだけの経路(64bit のアトミックが使えない機種向け。CsHairRaster32)は、64bit の経路と同じ絵を出す。
	* 層の持ち方だけが違う(鍵だけを持ち、色と被覆は合成で計算し直す)ので、差は 64bit 側の量子化
	* (透過率 16bit・色 R11G11B10F)のぶんだけ。被覆・手前からの合成・層を超えた重なり・間引き・深度を同じ場面で比べる。
	*/
	TEST_F(HairRasterPassTest, NarrowAtomicsPathMatchesTheWidePath)
	{
		if (!_pass->SupportsWideAtomics())
		{
			GTEST_SKIP() << "64bit のアトミックが使えない機種(比べる相手が無い。32bit の経路は他のテストが通る)。";
		}
		const auto compare = [&](const char* what, const std::vector<HairScreenSegment>& segments, const std::vector<float>& colors,
			const HairRasterSettings& base, const float colorTolerance)
		{
			HairRasterSettings narrowSettings{ base };
			narrowSettings.force32BitAtomics = true;
			const RasterResult wide{ RunSegments(segments, 128, base, {}, colors) };
			const RasterResult narrowResult{ RunSegments(segments, 128, narrowSettings, {}, colors) };
			EXPECT_GT(wide.Sum(), 1.0) << what << ": 場面が空";
			EXPECT_EQ(wide.stats.entryCount, narrowResult.stats.entryCount) << what;
			EXPECT_EQ(wide.stats.reducedTiles, narrowResult.stats.reducedTiles) << what;
			uint32_t reported{ 0 };
			for (uint32_t y{ 0 }; y < wide.height && reported < 5; ++y)
			{
				for (uint32_t x{ 0 }; x < wide.width && reported < 5; ++x)
				{
					bool differs{ std::abs(wide.At(x, y) - narrowResult.At(x, y)) > 2.0e-3f };
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						differs = differs || std::abs(wide.Color(x, y, c) - narrowResult.Color(x, y, c)) > colorTolerance;
					}
					const float wideDepth{ wide.depth[static_cast<size_t>(y) * wide.width + x] };
					const float narrowDepth{ narrowResult.depth[static_cast<size_t>(y) * wide.width + x] };
					differs = differs || std::abs(wideDepth - narrowDepth) > 1.0e-3f * (std::max)(wideDepth, 1.0f);
					if (differs)
					{
						++reported;
						ADD_FAILURE() << what << " (" << x << ", " << y << "): 被覆 " << wide.At(x, y) << " / " << narrowResult.At(x, y)
							<< " 色 " << wide.Color(x, y, 0) << "," << wide.Color(x, y, 1) << "," << wide.Color(x, y, 2)
							<< " / " << narrowResult.Color(x, y, 0) << "," << narrowResult.Color(x, y, 1) << "," << narrowResult.Color(x, y, 2)
							<< " 深度 " << wideDepth << " / " << narrowDepth;
					}
				}
			}
		};
		const std::vector<float> redGreen{
			1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f,
			0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f };

		// いろいろな向き・太さ・端・折れ曲がり(色は線分に沿って赤 → 緑)。
		// 折れ曲がりの 2 本は 1 本のストランド: 深度と色が継ぎ目で連続する(継ぎ目の内側で重なる 2 つの断片の深度が違う。
		// 同じ深度の鍵どうしの並びだけは経路で違う = 64bit は値の大小、32bit は線分一覧の順)。
		HairScreenSegment bendRoot{ MakeSegment(60.0f, 60.0f, 90.0f, 60.0f, 3.0f, 2.5f, 1, true, false) };
		bendRoot.z1 = 2.6f;
		HairScreenSegment bendTip{ MakeSegment(90.0f, 60.0f, 100.0f, 90.0f, 3.0f, 2.6f, 2, false, true) };
		bendTip.z1 = 2.7f;
		compare("向きと端", {
			MakeSegment(10.3f, 12.7f, 110.2f, 31.4f, 1.7f, 2.0f, 1),
			MakeSegment(20.6f, 110.1f, 44.9f, 40.3f, 0.6f, 1.5f, 1),
			bendRoot,
			bendTip,
		}, redGreen, {}, 0.02f);

		// 手前の赤と奥の緑(順序を保つ層)。
		compare("2 層", {
			MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.5f, 3.0f, 2),
			MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.5f, 1.0f, 0),
		}, redGreen, {}, 0.01f);

		// 層の数を超える重なり(あふれた断片の順序に依らない合成)と、累積被覆が途中でしきい値を超える深度。
		std::vector<HairScreenSegment> stacked{};
		for (uint32_t i{ 0 }; i < 20; ++i)
		{
			stacked.push_back(MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.3f, 2.0f + 0.01f * static_cast<float>(i), 2));
		}
		stacked.insert(stacked.begin() + 7, MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 1.0f, 5.0f, 0));
		compare("層を超えた重なり", stacked, redGreen, {}, 0.03f);

		// 件数超過の間引き(残した毛の被覆を 1 / g 倍する)。乱数はばらけさせる。
		std::vector<HairScreenSegment> crowded{};
		for (uint32_t i{ 0 }; i < 64; ++i)
		{
			crowded.push_back(MakeSegment(34.0f, 34.5f + 0.4f * static_cast<float>(i), 46.0f, 34.5f + 0.4f * static_cast<float>(i), 0.2f,
				2.0f + 0.001f * static_cast<float>(i), 0, true, true, (i * 37u + 11u) & 0xFFu));
		}
		HairRasterSettings budget{};
		budget.maxTileEntries = 20;
		compare("間引き", crowded, redGreen, budget, 0.02f);
	}

	/**
	* 32bit の経路だけでも期待値を満たす(64bit の経路との比較に頼らない): 手前の赤 0.5 と、その奥の緑 0.5 × 0.5。
	*/
	TEST_F(HairRasterPassTest, NarrowAtomicsPathCompositesFrontToBack)
	{
		const std::vector<float> colors{
			1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f,
			0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f };
		HairRasterSettings narrow{};
		narrow.force32BitAtomics = true;
		const RasterResult result{ RunSegments({
			MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.5f, 3.0f, 2),
			MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.5f, 1.0f, 0) }, 128, narrow, {}, colors) };
		for (const uint32_t x : { 24u, 60u, 95u })
		{
			EXPECT_NEAR(result.Color(x, 40, 0), 0.5f, 1.0e-3f);
			EXPECT_NEAR(result.Color(x, 40, 1), 0.25f, 1.0e-3f);
			EXPECT_NEAR(result.At(x, 40), 0.75f, 1.0e-3f);
		}
		EXPECT_EQ(result.At(60, 60), 0.0f);
	}

	/**
	* thickWidth 以上の幅の線分は捨てる(太い毛のハードウェア経路が描く)。それ未満は今までどおり。
	*/
	TEST_F(HairRasterPassTest, SegmentsAtOrAboveTheThickWidthAreLeftToTheHardwarePath)
	{
		const std::vector<HairScreenSegment> segments{
			MakeSegment(20.0f, 30.0f, 100.0f, 30.0f, 8.0f, 2.0f),
			MakeSegment(20.0f, 70.5f, 100.0f, 70.5f, 1.0f, 2.0f),
		};
		HairRasterSettings settings{};
		settings.thickWidth = 4.0f;
		const RasterResult result{ RunSegments(segments, 128, settings) };
		EXPECT_EQ(result.At(60, 30), 0.0f) << "太い毛を描いた";
		EXPECT_NEAR(result.At(60, 70), 1.0f, 1.0e-3f);
		EXPECT_NEAR(result.Sum(), 80.0, 0.5);
		const RasterResult all{ RunSegments(segments) };
		EXPECT_NEAR(all.Sum(), 80.0 + 8.0 * 80.0, 2.0) << "thickWidth = 0 なら捨てない";
	}

	/**
	* 本数 LOD(投影が乱数 ≥ lodKeep のストランドを落とす)で残した毛は、被覆を 1 / lodKeep 倍して見かけの量を保つ。
	* 予算の縮退(段)と同じ乱数で間引くので、両方掛かるときの倍率は 1 / min(lodKeep, 2^-段)。
	*/
	TEST_F(HairRasterPassTest, LodKeepScalesCoverageOfTheRemainingStrands)
	{
		HairRasterSettings lod{};
		lod.lodKeep = 0.5f;
		const RasterResult result{ RunSegments({ MakeSegment(20.0f, 40.5f, 100.0f, 40.5f, 0.3f) }, 128, lod) };
		EXPECT_NEAR(result.At(60, 40), 0.6f, 2.0e-3f);
		EXPECT_NEAR(result.Sum(), 0.6 * 80.0, 0.5);
	}

	/**
	* 手前からの打ち切り: タイルの全画素が不透明になったら、奥の升の線分は書かない。
	* 1 タイル(x 32〜47・y 32〜47)を幅 1 の水平線 16 本(距離 2)で埋め、その奥(距離 5)に赤を 400 本置く。
	* 奥の赤は手前で隠れるので、打ち切っても絵は変わらない(打ち切り無しと一致)。統計に打ち切ったタイルが出る。
	* 64bit / 32bit の両方の経路。
	*/
	TEST_F(HairRasterPassTest, EarlyOutSkipsSlabsBehindOpaqueTilesWithoutChangingTheImage)
	{
		std::vector<float> colors{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f };
		std::vector<HairScreenSegment> segments{};
		for (uint32_t row{ 0 }; row < 16; ++row)
		{
			segments.push_back(MakeSegment(20.0f, 32.5f + static_cast<float>(row), 60.0f, 32.5f + static_cast<float>(row), 1.0f,
				2.0f + 0.001f * static_cast<float>(row), 0));
		}
		for (uint32_t i{ 0 }; i < 400; ++i) // 1 タイル 256 本を超える(並べ替えと周回が働く条件)
		{
			segments.push_back(MakeSegment(20.0f, 32.5f + static_cast<float>(i % 16), 60.0f, 32.5f + static_cast<float>(i % 16), 1.0f,
				5.0f + 0.001f * static_cast<float>(i), 2));
		}
		for (const bool narrow : { false, true })
		{
			HairRasterSettings on{};
			on.force32BitAtomics = narrow;
			on.transmittanceCutoff = 0.01f;
			HairRasterSettings off{ on };
			off.transmittanceCutoff = 0.0f;
			const RasterResult withCutoff{ RunSegments(segments, 128, on, {}, colors) };
			const RasterResult without{ RunSegments(segments, 128, off, {}, colors) };
			EXPECT_GE(withCutoff.stats.earlyOutTiles, 1u) << (narrow ? "32bit" : "64bit") << ": 全画素が不透明なタイルで打ち切っていない";
			EXPECT_EQ(without.stats.earlyOutTiles, 0u);
			uint32_t mismatches{ 0 };
			for (uint32_t y{ 28 }; y < 52; ++y)
			{
				for (uint32_t x{ 16 }; x < 64; ++x)
				{
					bool differs{ std::abs(withCutoff.At(x, y) - without.At(x, y)) > 1.0e-3f };
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						differs = differs || std::abs(withCutoff.Color(x, y, c) - without.Color(x, y, c)) > 1.0e-3f;
					}
					mismatches += differs ? 1u : 0u;
				}
			}
			EXPECT_EQ(mismatches, 0u) << (narrow ? "32bit" : "64bit") << ": 打ち切りで絵が変わった";
			EXPECT_NEAR(withCutoff.Color(40, 40, 1), 1.0f, 1.0e-3f) << "手前の白";
			EXPECT_LT(withCutoff.Color(40, 40, 0) - withCutoff.Color(40, 40, 1), 1.0e-3f) << "奥の赤が漏れた";
		}
	}

	/**
	* 最初の計測(StrandHair.md §4.3 / §13): 300 万線分・2560×1440・画面の約 1/3 を髪が覆う条件の時間を出す。
	* 合否は付けない(数値を出すだけ)= opt-in。
	*   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=HairRasterPassBench.DISABLED_FirstMeasurement
	*/
	TEST_F(HairRasterPassBench, DISABLED_FirstMeasurement)
	{
		constexpr uint32_t kWidth{ 2560 };
		constexpr uint32_t kHeight{ 1440 };
		// 2 つの規模で測る: 設計の上限に近い 300 万線分と、公開されている実例の規模(約 2.3 万本・27 万頂点。CAPCOM RE:2023)。
		struct Scale final
		{
			uint32_t strands;
			uint32_t segmentsPerStrand;
			float segmentLength; // 画素
		};
		for (const Scale scale : { Scale{ 100000, 30, 4.0f }, Scale{ 23000, 11, 11.0f } })
		{
		const uint32_t kStrands{ scale.strands };
		const uint32_t kSegmentsPerStrand{ scale.segmentsPerStrand };
		// 画面中央の約 1/3 の面積(1480 × 830)に根を撒き、1 本 = 約 4 画素 × 30 線分の乱歩。
		uint32_t state{ 0x12345678u };
		const auto random = [&state]()
		{
			state = state * 747796405u + 2891336453u;
			const uint32_t word{ ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u };
			return static_cast<float>((word >> 22u) ^ word) / 4294967296.0f;
		};
		std::vector<HairScreenSegment> segments{};
		segments.reserve(static_cast<size_t>(kStrands) * kSegmentsPerStrand);
		for (uint32_t strand{ 0 }; strand < kStrands; ++strand)
		{
			float x{ 540.0f + random() * 1480.0f };
			float y{ 305.0f + random() * 830.0f };
			float angle{ random() * 6.2831853f };
			float z{ 0.6f + random() * 0.5f };
			const uint32_t strandRandom{ (std::min)(static_cast<uint32_t>(random() * 256.0f), 255u) };
			for (uint32_t i{ 0 }; i < kSegmentsPerStrand; ++i)
			{
				angle += (random() - 0.5f) * 0.5f;
				const float nx{ x + std::cos(angle) * scale.segmentLength };
				const float ny{ y + std::sin(angle) * scale.segmentLength };
				const float nz{ z + (random() - 0.5f) * 0.01f };
				HairScreenSegment s{ MakeSegment(x, y, nx, ny, 0.6f, z, 0, i == 0, i + 1 == kSegmentsPerStrand, strandRandom) };
				s.z1 = nz;
				segments.push_back(s);
				x = nx; y = ny; z = nz;
			}
		}
		const rhi::BufferHandle buffer{ UploadSegments(segments) };
		const uint32_t count{ static_cast<uint32_t>(segments.size()) };
		const HairRasterSettings settings{};

		// 画像つきで 1 回(覆った割合と統計)。
		const RasterResult image{ Run(buffer, count, kWidth, kHeight, settings) };
		uint64_t covered{ 0 };
		for (const float value : image.coverage) { covered += value > 0.01f ? 1u : 0u; }
		std::printf("[hairraster] %u segments, %ux%u: covered %.1f%% of the screen, mean coverage %.3f\n", count, kWidth, kHeight,
			100.0 * static_cast<double>(covered) / image.coverage.size(), image.Sum() / (std::max)(covered, uint64_t{ 1 }));
		std::printf("[hairraster] tile entries %u (x%.2f per segment), reduced tiles %u, empty tiles %u, global level %u\n",
			image.stats.entryCount, static_cast<double>(image.stats.entryCount) / count, image.stats.reducedTiles,
			image.stats.emptyTiles, image.stats.globalLevel);
		// 段ごとの内訳: 何段目まで積むかを変えて測る(差が各段の時間)。
		const char* const stageNames[]{ "", "tile clear", "tile count", "budget tile", "budget global", "tile allocate", "tile write", "raster" };
		double previous{ 0.0 };
		for (const uint32_t stageLimit : { 1u, 2u, 5u, 6u, 7u })
		{
			HairRasterSettings limited{ settings };
			limited.stageLimit = stageLimit;
			std::vector<double> samples{};
			for (uint32_t frame{ 0 }; frame < 16; ++frame)
			{
				double ms{ 0.0 };
				(void)Run(buffer, count, kWidth, kHeight, limited, {}, &ms, /*readback*/ false);
				if (frame >= 4) // 最初の数フレームは資源の確保と PSO の初回
				{
					samples.push_back(ms);
				}
			}
			std::sort(samples.begin(), samples.end());
			const double median{ samples[samples.size() / 2] };
			std::printf("[hairraster] through stage %u (%-13s): median %7.3f ms  (+%.3f)  min %.3f  max %.3f\n",
				stageLimit, stageNames[stageLimit], median, median - previous, samples.front(), samples.back());
			previous = median;
		}
		// 切り分け(GPU タイムスタンプ。Hair.Raster の段と Hair.* の合計。送信の固定費を含まない):
		// 既定 / 端と継ぎ手なし / 走査範囲を締める / タイル判定を厳密に / Wu 型の 2 画素 / 全部 / 32bit の経路。
		struct Variant final
		{
			const char* name;
			uint32_t flags;
			bool narrow;
			float cutoff{ 0.0f };
		};
		constexpr Variant kVariants[]{
			{ "baseline        ", 0u, false },
			{ "early-out 0.01  ", 0u, false, 0.01f },
			{ "no end caps     ", 1u << 0, false },
			{ "no joints       ", 1u << 4, false },
			{ "tight reach     ", 1u << 1, false },
			{ "exact tile test ", 1u << 2, false },
			{ "wu line (approx)", 1u << 3, false },
			{ "all of the above", (1u << 0) | (1u << 1) | (1u << 2) | (1u << 3), false },
			{ "32-bit atomics  ", 0u, true },
		};
		for (const Variant& variant : kVariants)
		{
			HairRasterSettings variantSettings{ settings };
			variantSettings.experimentFlags = variant.flags;
			variantSettings.force32BitAtomics = variant.narrow;
			variantSettings.transmittanceCutoff = variant.cutoff;
			std::vector<double> raster{};
			std::vector<double> total{};
			std::vector<double> wall{};
			uint32_t entries{ 0 };
			uint32_t earlyOut{ 0 };
			for (uint32_t frame{ 0 }; frame < 20; ++frame)
			{
				double ms{ 0.0 };
				const RasterResult frameResult{ Run(buffer, count, kWidth, kHeight, variantSettings, {}, &ms, /*readback*/ false) };
				entries = frameResult.stats.entryCount;
				earlyOut = frameResult.stats.earlyOutTiles;
				if (frame >= 8) // 回収は MaxFramesInFlight(3)遅れ: 前の変種のぶんを混ぜない
				{
					raster.push_back(_lastRasterGpuMs);
					total.push_back(_lastTotalGpuMs);
					wall.push_back(ms);
				}
			}
			std::sort(raster.begin(), raster.end());
			std::sort(total.begin(), total.end());
			std::sort(wall.begin(), wall.end());
			std::printf("[hairraster] %s: raster GPU %7.3f ms (min %.3f)  all stages GPU %7.3f ms  wall %7.3f ms  entries %u  early-out tiles %u\n",
				variant.name, raster[raster.size() / 2], raster.front(), total[total.size() / 2], wall[wall.size() / 2], entries, earlyOut);
		}
		std::printf("[hairraster] times are submit -> GPU idle wall clock (D3D12 validation off; includes fixed submit overhead)\n");
		}
	}
}