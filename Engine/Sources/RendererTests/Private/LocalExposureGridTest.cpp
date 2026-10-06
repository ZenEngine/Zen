#include "Post/LocalExposurePass.h"
#include "Post/TonemapPass.h"
#include "TestCVars.h"
#include <ZnRenderer/PostProcess/LocalExposureMath.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnRenderCore/PassConstants.h>
#include <Passes/LocalExposureTest.CsLocalExposureTestEvaluate.g.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/LightUnits.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

// ローカル露出のグリッド生成(集計 + 平滑化)の**数値**検証。GPU の結果を読み戻し、同じ形式の CPU 実装と比べる。
// 集計は整数なので完全一致、平滑化は float なので許容差で見る。設計: Docs/Design/LocalExposureImplementationPlan.md D3。
//
// 入力の輝度は「相対 log 輝度 = k/8 + 1/1024 EV」の形にする: 固定小数点(1/256 EV)への丸めの境界から 1/4 目盛り離れるので、
// GPU と CPU の log2 の末尾の差で値が 1 つずれない(= 集計を完全一致で比べられる)。
namespace zen::test
{
	namespace
	{
		constexpr float kPivotOffsetEv{ 1.0f / 1024.0f };

		/** 相対 log 輝度(EV。1/8 刻み)→ 輝度。ピボットは 0(manualExposure = middleGray・補正 0)にして使う。 */
		[[nodiscard]] float LuminanceAt(const float eighths)
		{
			return std::exp2(eighths / 8.0f + kPivotOffsetEv);
		}

		struct GridReadback final
		{
			uint32_t gridWidth{ 0 };
			uint32_t gridHeight{ 0 };
			std::vector<uint32_t> accum{};
			std::vector<float> grid{};
		};

		/** 画像(1 画素 1 輝度。R = G = B)から CPU で集計バッファを作る。シェーダと同じ整数演算。 */
		[[nodiscard]] std::vector<uint32_t> ReferenceAccum(const std::vector<float>& luminance, const uint32_t width, const uint32_t height,
			const float pivot)
		{
			const uint32_t gridWidth{ localexposure::GridDimension(width) };
			const uint32_t gridHeight{ localexposure::GridDimension(height) };
			std::vector<uint32_t> accum(localexposure::GridBufferBytes(gridWidth, gridHeight) / 4, 0u);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					const float value{ luminance[static_cast<size_t>(y) * width + x] };
					if (!(value > 0.0f) || !std::isfinite(value))
					{
						continue;
					}
					const uint32_t encoded{ localexposure::EncodeValue(localexposure::RelativeLogLuminance(value, pivot)) };
					const localexposure::BinSplit split{ localexposure::SplitIntoBins(encoded) };
					const uint32_t tileX{ x / localexposure::kTilePixels };
					const uint32_t tileY{ y / localexposure::kTilePixels };
					const uint32_t lower{ localexposure::CellOffsetBytes(tileX, tileY, split.lowerBin, gridWidth) / 4 };
					accum[lower + 0] += split.lowerWeight * encoded;
					accum[lower + 1] += split.lowerWeight;
					if (split.upperWeight != 0)
					{
						const uint32_t upper{ localexposure::CellOffsetBytes(tileX, tileY, split.lowerBin + 1, gridWidth) / 4 };
						accum[upper + 0] += split.upperWeight * encoded;
						accum[upper + 1] += split.upperWeight;
					}
					const uint32_t tile{ localexposure::TileOffsetBytes(tileX, tileY, gridWidth, gridHeight) / 4 };
					accum[tile + 0] += encoded;
					accum[tile + 1] += 1;
				}
			}
			return accum;
		}

		/** 集計バッファ → 平滑化後(X → Y → 輝度。端は端の値を繰り返す)。シェーダと同じカーネル。倍精度で計算する。 */
		[[nodiscard]] std::vector<double> ReferenceGrid(const std::vector<uint32_t>& accum, const uint32_t gridWidth, const uint32_t gridHeight)
		{
			constexpr double kCellKernel[5]{ 1.0 / 16.0, 4.0 / 16.0, 6.0 / 16.0, 4.0 / 16.0, 1.0 / 16.0 };
			constexpr double kTileKernel[9]{ 1.0 / 256.0, 8.0 / 256.0, 28.0 / 256.0, 56.0 / 256.0, 70.0 / 256.0,
				56.0 / 256.0, 28.0 / 256.0, 8.0 / 256.0, 1.0 / 256.0 };
			const int32_t lastX{ static_cast<int32_t>(gridWidth) - 1 };
			const int32_t lastY{ static_cast<int32_t>(gridHeight) - 1 };
			const int32_t lastBin{ static_cast<int32_t>(localexposure::kLuminanceBins) - 1 };
			std::vector<double> current(accum.begin(), accum.end());
			for (uint32_t axis{ 0 }; axis < 3; ++axis)
			{
				std::vector<double> next(current.size(), 0.0);
				for (int32_t y{ 0 }; y <= lastY; ++y)
				{
					for (int32_t x{ 0 }; x <= lastX; ++x)
					{
						for (int32_t bin{ 0 }; bin <= lastBin; ++bin)
						{
							for (int32_t tap{ -2 }; tap <= 2; ++tap)
							{
								const int32_t sx{ axis == 0 ? std::clamp(x + tap, 0, lastX) : x };
								const int32_t sy{ axis == 1 ? std::clamp(y + tap, 0, lastY) : y };
								const int32_t sb{ axis == 2 ? std::clamp(bin + tap, 0, lastBin) : bin };
								const size_t source{ localexposure::CellOffsetBytes(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy),
									static_cast<uint32_t>(sb), gridWidth) / 4 };
								const size_t dest{ localexposure::CellOffsetBytes(static_cast<uint32_t>(x), static_cast<uint32_t>(y),
									static_cast<uint32_t>(bin), gridWidth) / 4 };
								next[dest + 0] += current[source + 0] * kCellKernel[tap + 2];
								next[dest + 1] += current[source + 1] * kCellKernel[tap + 2];
							}
						}
						const size_t dest{ localexposure::TileOffsetBytes(static_cast<uint32_t>(x), static_cast<uint32_t>(y), gridWidth, gridHeight) / 4 };
						if (axis == 2)
						{
							next[dest + 0] = current[dest + 0];
							next[dest + 1] = current[dest + 1];
							continue;
						}
						for (int32_t tap{ -4 }; tap <= 4; ++tap)
						{
							const int32_t sx{ axis == 0 ? std::clamp(x + tap, 0, lastX) : x };
							const int32_t sy{ axis == 1 ? std::clamp(y + tap, 0, lastY) : y };
							const size_t source{ localexposure::TileOffsetBytes(static_cast<uint32_t>(sx), static_cast<uint32_t>(sy), gridWidth, gridHeight) / 4 };
							next[dest + 0] += current[source + 0] * kTileKernel[tap + 4];
							next[dest + 1] += current[source + 1] * kTileKernel[tap + 4];
						}
					}
				}
				current = std::move(next);
			}
			return current;
		}

		class LocalExposureGridTest : public ::testing::Test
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
				_pass = std::make_unique<LocalExposurePass>(*_device, *_shaders, *_psoCache);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_pass.reset();
				_tonemap.reset();
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_pool.reset();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** 1 画素 1 輝度(R = G = B)の RGBA32F テクスチャ。 */
			[[nodiscard]] rhi::TextureHandle CreateHdr(const std::vector<float>& luminance, const uint32_t width, const uint32_t height)
			{
				std::vector<float> data(static_cast<size_t>(width) * height * 4);
				for (size_t i{ 0 }; i < luminance.size(); ++i)
				{
					data[i * 4 + 0] = data[i * 4 + 1] = data[i * 4 + 2] = luminance[i];
					data[i * 4 + 3] = 1.0f;
				}
				rhi::TextureCreateDesc desc{};
				desc.width = width;
				desc.height = height;
				desc.format = rhi::TextureFormat::R32G32B32A32_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"LocalExposureGridTestColor";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"LocalExposureGridTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < height; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes, data.data() + static_cast<size_t>(y) * width * 4,
						static_cast<size_t>(width) * 16);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return texture;
			}

			/**
			* 1 フレームぶんグリッドを作り、集計と平滑化後の両方を読み戻す。
			* 既定はピボット 0(manualExposure = middleGray・補正 0)。ピボット = log2(middleGray / manualExposure) + compensationEV。
			*/
			[[nodiscard]] GridReadback Run(const std::vector<float>& luminance, const uint32_t width, const uint32_t height,
				const float manualExposure = kMiddleGray, const float compensationEV = 0.0f)
			{
				const rhi::TextureHandle sceneColor{ CreateHdr(luminance, width, height) };
				const uint32_t gridWidth{ localexposure::GridDimension(width) };
				const uint32_t gridHeight{ localexposure::GridDimension(height) };
				const uint32_t bytes{ localexposure::GridBufferBytes(gridWidth, gridHeight) };
				const rhi::BufferDesc readbackDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback };
				const rhi::BufferHandle accumReadback{ _device->CreateBuffer(readbackDesc) };
				const rhi::BufferHandle gridReadback{ _device->CreateBuffer(readbackDesc) };
				_buffers.push_back(accumReadback);
				_buffers.push_back(gridReadback);

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					LocalExposureGridInputs inputs{};
					inputs.sceneColor = graph.ImportTexture(u8"LocalExposureGridTestColor", sceneColor, _device->GetTextureDesc(sceneColor),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					inputs.manualExposure = manualExposure;
					inputs.middleGray = kMiddleGray;
					inputs.compensationEV = compensationEV;
					const LocalExposureGrid result{ _pass->AddPasses(graph, inputs) };
					EXPECT_EQ(result.gridWidth, gridWidth);
					EXPECT_EQ(result.gridHeight, gridHeight);

					const RGBufferHandle accumTarget{ graph.ImportBuffer(u8"LocalExposureAccumReadback", accumReadback, readbackDesc,
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					const RGBufferHandle gridTarget{ graph.ImportBuffer(u8"LocalExposureGridReadback", gridReadback, readbackDesc,
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGBufferReadAccess accum{};
						RGBufferReadAccess grid{};
					};
					graph.AddComputePass<CopyData>(u8"LocalExposureGridTestCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.accum = builder.Read(result.accum, rhi::PipelineAccess::CopySrc);
							data.grid = builder.Read(result.grid, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(accumTarget, rhi::PipelineAccess::CopyDst);
							(void)builder.Write(gridTarget, rhi::PipelineAccess::CopyDst);
						},
						[accumReadback, gridReadback, bytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(accumReadback, 0, registry.GetBuffer(data.accum), 0, bytes);
							ctx.CopyBuffer(gridReadback, 0, registry.GetBuffer(data.grid), 0, bytes);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();

				GridReadback readback{};
				readback.gridWidth = gridWidth;
				readback.gridHeight = gridHeight;
				readback.accum.resize(bytes / 4);
				readback.grid.resize(bytes / 4);
				std::memcpy(readback.accum.data(), _device->GetMappedAddress(accumReadback), bytes);
				std::memcpy(readback.grid.data(), _device->GetMappedAddress(gridReadback), bytes);
				return readback;
			}

			/** 適用の検証 1 回ぶんの結果。 */
			struct ApplyReadback final
			{
				GridReadback grid{};
				std::vector<float> evaluation{};      // 評価画像の 1 画素 4 float: deltaEV, base, relative, flags(1 = valid, 2 = clamped)
				std::vector<uint8_t> tonemapOff{};    // Tonemap(ローカル露出なし)の BGRA8(行詰め)
				std::vector<uint8_t> tonemapOn{};     // Tonemap(ローカル露出あり)
			};

			/**
			* source(グリッドを作る画像 = 内部解像度)からグリッドを作り、target(評価する画像 = 出力解像度。寸法が違ってよい)の
			* 各画素で適用の式を評価する。withTonemap なら同じ target を Tonemap(SDR)へ、ローカル露出なし / ありで通す。
			* 全体露出 = middleGray(= ピボット 0)。
			*/
			[[nodiscard]] ApplyReadback RunApply(const std::vector<float>& source, const uint32_t sourceWidth, const uint32_t sourceHeight,
				const std::vector<float>& target, const uint32_t targetWidth, const uint32_t targetHeight, const LocalExposureParams& params,
				const bool withTonemap)
			{
				namespace gen = generated::targets::windows_dx12;
				const rhi::TextureHandle sourceTexture{ CreateHdr(source, sourceWidth, sourceHeight) };
				const rhi::TextureHandle targetTexture{ CreateHdr(target, targetWidth, targetHeight) };
				const uint32_t gridWidth{ localexposure::GridDimension(sourceWidth) };
				const uint32_t gridHeight{ localexposure::GridDimension(sourceHeight) };
				const uint32_t gridBytes{ localexposure::GridBufferBytes(gridWidth, gridHeight) };
				const uint32_t evaluationBytes{ targetWidth * targetHeight * 16 };
				const uint32_t rowPitch{ (targetWidth * 4 + 255) & ~255u };
				const uint32_t imageBytes{ rowPitch * targetHeight };
				const auto makeReadback = [this](const uint32_t bytes)
				{
					const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback }) };
					_buffers.push_back(buffer);
					return buffer;
				};
				const rhi::BufferHandle gridReadback{ makeReadback(gridBytes) };
				const rhi::BufferHandle evaluationReadback{ makeReadback(evaluationBytes) };
				const rhi::BufferHandle offReadback{ makeReadback(imageBytes) };
				const rhi::BufferHandle onReadback{ makeReadback(imageBytes) };
				if (!_evaluatePipeline.IsValid())
				{
					rhi::ComputePipelineDesc desc{};
					desc.computeShader = _shaders->GetBytecode("Passes.LocalExposureTest", "CsLocalExposureTestEvaluate");
					desc.debugName = u8"LocalExposureTestEvaluate";
					_evaluatePipeline = _psoCache->GetOrCreate(desc);
				}
				if (withTonemap && !_tonemap)
				{
					_tonemap = std::make_unique<TonemapPass>(*_device, *_shaders, *_psoCache);
				}

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					LocalExposureGridInputs inputs{};
					inputs.sceneColor = graph.ImportTexture(u8"LocalExposureApplySource", sourceTexture, _device->GetTextureDesc(sourceTexture),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					inputs.manualExposure = kMiddleGray;
					inputs.middleGray = kMiddleGray;
					const LocalExposureGrid grid{ _pass->AddPasses(graph, inputs) };
					const RGTextureHandle targetColor{ graph.ImportTexture(u8"LocalExposureApplyTarget", targetTexture,
						_device->GetTextureDesc(targetTexture), rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };

					LocalExposureProduct::Type product{};
					product.grid = grid.grid;
					product.gridWidth = grid.gridWidth;
					product.gridHeight = grid.gridHeight;
					product.sourceWidth = sourceWidth;
					product.sourceHeight = sourceHeight;
					product.middleGray = kMiddleGray;
					product.strength = params.strength;
					product.shadowContrast = params.shadowContrast;
					product.highlightContrast = params.highlightContrast;
					product.maxBrightenEV = params.maxBrightenEV;
					product.maxDarkenEV = params.maxDarkenEV;
					product.softMix = params.softMix;

					// ---- 適用の式の評価(テスト専用 CS。Tonemap と同じ共有関数を呼ぶ)。 ----
					const RGBufferHandle evaluation{ graph.CreateBuffer(u8"LocalExposureApplyEvaluation",
						rhi::BufferDesc{ .sizeInBytes = evaluationBytes,
							.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopySrc,
							.memory = rhi::MemoryAccess::GpuOnly }) };
					struct EvaluateData
					{
						RGTextureSRV color{};
						RGBufferReadAccess grid{};
						RGBufferWriteAccess result{};
					};
					gen::gLocalExposureTestCB base{};
					base.width = targetWidth;
					base.height = targetHeight;
					base.exposure = kMiddleGray;
					base.apply.gridWidth = product.gridWidth;
					base.apply.gridHeight = product.gridHeight;
					base.apply.strength = product.strength;
					base.apply.shadowContrast = product.shadowContrast;
					base.apply.highlightContrast = product.highlightContrast;
					base.apply.maxBrightenEV = product.maxBrightenEV;
					base.apply.maxDarkenEV = product.maxDarkenEV;
					base.apply.softMix = product.softMix;
					base.apply.tilesPerUvX = static_cast<float>(sourceWidth) / static_cast<float>(localexposure::kTilePixels);
					base.apply.tilesPerUvY = static_cast<float>(sourceHeight) / static_cast<float>(localexposure::kTilePixels);
					base.apply.middleGray = kMiddleGray;
					graph.AddComputePass<EvaluateData>(u8"LocalExposureApplyEvaluate",
						[&](ComputePassBuilder& builder, EvaluateData& data)
						{
							data.color = builder.Read(graph.CreateSRV(targetColor), rhi::PipelineAccess::SrvCompute);
							data.grid = builder.Read(grid.grid, rhi::PipelineAccess::SrvCompute);
							data.result = builder.Write(evaluation, rhi::PipelineAccess::UavCompute);
						},
						[device = _device.get(), pipeline = _evaluatePipeline, base, targetWidth, targetHeight](
							const RenderGraphRegistry& registry, const EvaluateData& data, rhi::CommandContext& ctx)
						{
							gen::gLocalExposureTestCB constants{ base };
							constants.colorSrv = registry.GetSrvIndex(data.color);
							constants.resultUav = registry.GetUavIndex(data.result);
							constants.apply.gridSrv = registry.GetSrvIndex(data.grid);
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((targetWidth + 7) / 8, (targetHeight + 7) / 8, 1);
						});

					// ---- Tonemap(SDR)。ローカル露出なし / あり。 ----
					RGTextureHandle tonemapOff{};
					RGTextureHandle tonemapOn{};
					if (withTonemap)
					{
						tonemapOff = _tonemap->AddPass(graph, targetColor, targetWidth, targetHeight, RGBufferHandle{}, kMiddleGray);
						tonemapOn = _tonemap->AddPass(graph, targetColor, targetWidth, targetHeight, RGBufferHandle{}, kMiddleGray, 0.0f, &product);
					}

					const auto importReadback = [&graph](const char8_t* name, const rhi::BufferHandle buffer, const uint32_t bytes)
					{
						return graph.ImportBuffer(name, buffer, rhi::BufferDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst,
							.memory = rhi::MemoryAccess::Readback }, rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst);
					};
					const RGBufferHandle gridTarget{ importReadback(u8"LocalExposureApplyGridReadback", gridReadback, gridBytes) };
					const RGBufferHandle evaluationTarget{ importReadback(u8"LocalExposureApplyEvaluationReadback", evaluationReadback, evaluationBytes) };
					const RGBufferHandle offTarget{ importReadback(u8"LocalExposureApplyOffReadback", offReadback, imageBytes) };
					const RGBufferHandle onTarget{ importReadback(u8"LocalExposureApplyOnReadback", onReadback, imageBytes) };
					struct CopyData
					{
						RGBufferReadAccess grid{};
						RGBufferReadAccess evaluation{};
						RGTextureSRV off{};
						RGTextureSRV on{};
					};
					graph.AddComputePass<CopyData>(u8"LocalExposureApplyCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.grid = builder.Read(grid.grid, rhi::PipelineAccess::CopySrc);
							data.evaluation = builder.Read(evaluation, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(gridTarget, rhi::PipelineAccess::CopyDst);
							(void)builder.Write(evaluationTarget, rhi::PipelineAccess::CopyDst);
							if (withTonemap)
							{
								data.off = builder.Read(graph.CreateSRV(tonemapOff), rhi::PipelineAccess::CopySrc);
								data.on = builder.Read(graph.CreateSRV(tonemapOn), rhi::PipelineAccess::CopySrc);
								(void)builder.Write(offTarget, rhi::PipelineAccess::CopyDst);
								(void)builder.Write(onTarget, rhi::PipelineAccess::CopyDst);
							}
						},
						[=](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(gridReadback, 0, registry.GetBuffer(data.grid), 0, gridBytes);
							ctx.CopyBuffer(evaluationReadback, 0, registry.GetBuffer(data.evaluation), 0, evaluationBytes);
							if (withTonemap)
							{
								ctx.CopyTextureToBuffer(offReadback, 0, registry.GetTexture(tonemapOff), 0, 0);
								ctx.CopyTextureToBuffer(onReadback, 0, registry.GetTexture(tonemapOn), 0, 0);
							}
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();

				ApplyReadback readback{};
				readback.grid.gridWidth = gridWidth;
				readback.grid.gridHeight = gridHeight;
				readback.grid.grid.resize(gridBytes / 4);
				std::memcpy(readback.grid.grid.data(), _device->GetMappedAddress(gridReadback), gridBytes);
				readback.evaluation.resize(evaluationBytes / 4);
				std::memcpy(readback.evaluation.data(), _device->GetMappedAddress(evaluationReadback), evaluationBytes);
				if (withTonemap)
				{
					const auto unpack = [&](const rhi::BufferHandle buffer)
					{
						std::vector<uint8_t> image(static_cast<size_t>(targetWidth) * targetHeight * 4);
						const auto* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(buffer)) };
						for (uint32_t y{ 0 }; y < targetHeight; ++y)
						{
							std::memcpy(image.data() + static_cast<size_t>(y) * targetWidth * 4, mapped + y * rowPitch, static_cast<size_t>(targetWidth) * 4);
						}
						return image;
					};
					readback.tonemapOff = unpack(offReadback);
					readback.tonemapOn = unpack(onReadback);
				}
				return readback;
			}

			/** half → float(RGBA16F の読み戻し用)。 */
			[[nodiscard]] static float HalfToFloat(const uint16_t half)
			{
				const uint32_t sign{ (static_cast<uint32_t>(half) & 0x8000u) << 16 };
				const uint32_t exponent{ (static_cast<uint32_t>(half) >> 10) & 0x1Fu };
				const uint32_t mantissa{ static_cast<uint32_t>(half) & 0x3FFu };
				uint32_t bits{ sign };
				if (exponent == 0)
				{
					if (mantissa != 0)
					{
						const float value{ static_cast<float>(mantissa) * (1.0f / 16777216.0f) }; // 非正規化数: m × 2^-24
						std::memcpy(&bits, &value, sizeof(bits));
						bits |= sign;
					}
				}
				else if (exponent == 31)
				{
					bits |= 0x7F800000u | (mantissa << 13);
				}
				else
				{
					bits |= ((exponent + 112u) << 23) | (mantissa << 13);
				}
				float result{};
				std::memcpy(&result, &bits, sizeof(result));
				return result;
			}

			/**
			* 画像を Tonemap へ通して RGB を float で返す(1 画素 3 値)。SDR = コード値 / 255(sRGB 符号化のまま)、HDR = 表示リニア。
			* gridSource を渡すと、その画像からグリッドを作ってローカル露出を適用する(渡さなければ全体露出だけ)。全体露出 = middleGray。
			*/
			[[nodiscard]] std::vector<float> RunTonemap(const std::vector<float>& image, const uint32_t width, const uint32_t height, const bool hdr,
				const std::vector<float>* const gridSource = nullptr, const LocalExposureParams& params = LocalExposureParams{})
			{
				if (!_tonemap)
				{
					_tonemap = std::make_unique<TonemapPass>(*_device, *_shaders, *_psoCache);
				}
				const rhi::TextureHandle imageTexture{ CreateHdr(image, width, height) };
				const rhi::TextureHandle gridTexture{ gridSource != nullptr ? CreateHdr(*gridSource, width, height) : rhi::TextureHandle{} };
				const uint32_t bytesPerPixel{ hdr ? 8u : 4u };
				const uint32_t rowPitch{ (width * bytesPerPixel + 255) & ~255u };
				const uint32_t imageBytes{ rowPitch * height };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = imageBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback }) };
				_buffers.push_back(readback);

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle color{ graph.ImportTexture(u8"LocalExposureTonemapColor", imageTexture, _device->GetTextureDesc(imageTexture),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					LocalExposureProduct::Type product{};
					if (gridSource != nullptr)
					{
						LocalExposureGridInputs inputs{};
						inputs.sceneColor = graph.ImportTexture(u8"LocalExposureTonemapGridSource", gridTexture, _device->GetTextureDesc(gridTexture),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
						inputs.manualExposure = kMiddleGray;
						inputs.middleGray = kMiddleGray;
						const LocalExposureGrid grid{ _pass->AddPasses(graph, inputs) };
						product.grid = grid.grid;
						product.gridWidth = grid.gridWidth;
						product.gridHeight = grid.gridHeight;
						product.sourceWidth = width;
						product.sourceHeight = height;
						product.middleGray = kMiddleGray;
						product.strength = params.strength;
						product.shadowContrast = params.shadowContrast;
						product.highlightContrast = params.highlightContrast;
						product.maxBrightenEV = params.maxBrightenEV;
						product.maxDarkenEV = params.maxDarkenEV;
						product.softMix = params.softMix;
					}
					const LocalExposureProduct::Type* const productOrNull{ gridSource != nullptr ? &product : nullptr };
					const RGTextureHandle output{ hdr
						? _tonemap->AddPassHdr(graph, color, width, height, RGBufferHandle{}, kMiddleGray, 0.0f, 1000.0f, productOrNull)
						: _tonemap->AddPass(graph, color, width, height, RGBufferHandle{}, kMiddleGray, 0.0f, productOrNull) };
					const RGBufferHandle target{ graph.ImportBuffer(u8"LocalExposureTonemapReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = imageBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV output{};
					};
					graph.AddComputePass<CopyData>(u8"LocalExposureTonemapCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.output = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(target, rhi::PipelineAccess::CopyDst);
						},
						[readback, output](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(output), 0, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();

				std::vector<float> rgb(static_cast<size_t>(width) * height * 3);
				const auto* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y{ 0 }; y < height; ++y)
				{
					for (uint32_t x{ 0 }; x < width; ++x)
					{
						float* const out{ &rgb[(static_cast<size_t>(y) * width + x) * 3] };
						const uint8_t* const texel{ mapped + static_cast<size_t>(y) * rowPitch + static_cast<size_t>(x) * bytesPerPixel };
						if (hdr)
						{
							uint16_t halves[3]{};
							std::memcpy(halves, texel, sizeof(halves)); // R, G, B
							out[0] = HalfToFloat(halves[0]);
							out[1] = HalfToFloat(halves[1]);
							out[2] = HalfToFloat(halves[2]);
						}
						else
						{
							out[0] = static_cast<float>(texel[2]) / 255.0f; // BGRA
							out[1] = static_cast<float>(texel[1]) / 255.0f;
							out[2] = static_cast<float>(texel[0]) / 255.0f;
						}
					}
				}
				return rgb;
			}

			/** 集計は完全一致、平滑化後は相対 1e-5(float の加算順の差)で CPU 実装と比べる。 */
			void ExpectMatchesReference(const GridReadback& readback, const std::vector<float>& luminance, const uint32_t width, const uint32_t height)
			{
				const std::vector<uint32_t> expectedAccum{ ReferenceAccum(luminance, width, height, 0.0f) };
				ASSERT_EQ(readback.accum.size(), expectedAccum.size());
				uint32_t accumMismatches{ 0 };
				for (size_t i{ 0 }; i < expectedAccum.size(); ++i)
				{
					if (readback.accum[i] != expectedAccum[i] && accumMismatches++ < 5)
					{
						ADD_FAILURE() << "集計の不一致 word " << i << ": GPU " << readback.accum[i] << " / CPU " << expectedAccum[i];
					}
				}
				EXPECT_EQ(accumMismatches, 0u);

				const std::vector<double> expectedGrid{ ReferenceGrid(expectedAccum, readback.gridWidth, readback.gridHeight) };
				uint32_t gridMismatches{ 0 };
				for (size_t i{ 0 }; i < expectedGrid.size(); ++i)
				{
					const double tolerance{ 1.0e-5 * std::fabs(expectedGrid[i]) + 1.0e-4 };
					if (!(std::fabs(static_cast<double>(readback.grid[i]) - expectedGrid[i]) <= tolerance) && gridMismatches++ < 5)
					{
						ADD_FAILURE() << "平滑化後の不一致 word " << i << ": GPU " << readback.grid[i] << " / CPU " << expectedGrid[i];
					}
				}
				EXPECT_EQ(gridMismatches, 0u);
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<LocalExposurePass> _pass{};
			std::unique_ptr<TonemapPass> _tonemap{};
			rhi::PipelineHandle _evaluatePipeline{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
		};

		/** 位置で輝度が変わる模様(32 の倍数でない寸法でも全タイル・複数ビンに入る)。 */
		[[nodiscard]] std::vector<float> PatternImage(const uint32_t width, const uint32_t height)
		{
			std::vector<float> luminance(static_cast<size_t>(width) * height);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					// -6 〜 +6 EV を 1/8 EV 刻みで巡回(左右で明暗、縦に細かい変化)。
					const int32_t eighths{ static_cast<int32_t>((x * 7 + y * 13) % 97) - 48 + (x < width / 2 ? -16 : 16) };
					luminance[static_cast<size_t>(y) * width + x] = LuminanceAt(static_cast<float>(eighths));
				}
			}
			return luminance;
		}
	}

	// 32 の倍数でない寸法(端のタイルが画面からはみ出す)で、集計が CPU と完全一致し、平滑化後も一致する。
	TEST_F(LocalExposureGridTest, MatchesCpuReferenceOnNonMultipleOfTileSize)
	{
		constexpr uint32_t kWidth{ 150 };
		constexpr uint32_t kHeight{ 77 };
		const std::vector<float> image{ PatternImage(kWidth, kHeight) };
		const GridReadback readback{ Run(image, kWidth, kHeight) };
		EXPECT_EQ(readback.gridWidth, 5u);
		EXPECT_EQ(readback.gridHeight, 3u);
		ExpectMatchesReference(readback, image, kWidth, kHeight);

		// 画素数の保存: タイルの画素数の合計 = 画像の画素数(全画素が測れる輝度)。
		uint64_t pixelCount{ 0 };
		for (uint32_t y{ 0 }; y < readback.gridHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < readback.gridWidth; ++x)
			{
				pixelCount += readback.accum[localexposure::TileOffsetBytes(x, y, readback.gridWidth, readback.gridHeight) / 4 + 1];
			}
		}
		EXPECT_EQ(pixelCount, static_cast<uint64_t>(kWidth) * kHeight);
	}

	TEST_F(LocalExposureGridTest, OnePixelImage)
	{
		const std::vector<float> image{ LuminanceAt(12.0f) }; // +1.5 EV
		const GridReadback readback{ Run(image, 1, 1) };
		ExpectMatchesReference(readback, image, 1, 1);
		// 1 画素: 重みの合計は 64、復号すると元の相対 log 輝度(1/256 EV の丸めの範囲)。
		const size_t tile{ localexposure::TileOffsetBytes(0, 0, 1, 1) / 4 };
		EXPECT_EQ(readback.accum[tile + 1], 1u);
		EXPECT_NEAR(localexposure::DecodeEntry(static_cast<float>(readback.accum[tile + 0]), 1.0f), 1.5f + kPivotOffsetEv, 1.0f / 256.0f);
	}

	// 黒・負・非有限の画素は統計に入れない(全部そうなら集計も平滑化後も 0)。
	TEST_F(LocalExposureGridTest, UnmeasurablePixelsAreExcluded)
	{
		constexpr uint32_t kSize{ 40 };
		std::vector<float> image(static_cast<size_t>(kSize) * kSize, 0.0f);
		image[3] = -1.0f;
		image[5] = std::numeric_limits<float>::infinity();
		image[7] = std::numeric_limits<float>::quiet_NaN();
		const GridReadback black{ Run(image, kSize, kSize) };
		for (const uint32_t word : black.accum) { ASSERT_EQ(word, 0u); }
		for (const float value : black.grid) { ASSERT_EQ(value, 0.0f); }

		// 測れる画素を 2 つだけ足す → 画素数 2。
		image[100] = LuminanceAt(0.0f);
		image[kSize * 35 + 35] = LuminanceAt(8.0f); // 別のタイル
		const GridReadback sparse{ Run(image, kSize, kSize) };
		ExpectMatchesReference(sparse, image, kSize, kSize);
		uint32_t pixelCount{ 0 };
		for (uint32_t y{ 0 }; y < sparse.gridHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < sparse.gridWidth; ++x)
			{
				pixelCount += sparse.accum[localexposure::TileOffsetBytes(x, y, sparse.gridWidth, sparse.gridHeight) / 4 + 1];
			}
		}
		EXPECT_EQ(pixelCount, 2u);
	}

	// 1 タイルの全画素が上端の値(+16 EV 以上)で同じビンへ入る = 整数の最大。桁あふれしない(Σ 重み × 値 = 64 × 8192 × 1024 = 2^29)。
	TEST_F(LocalExposureGridTest, FullTileAtMaximumDoesNotOverflow)
	{
		constexpr uint32_t kSize{ localexposure::kTilePixels };
		const std::vector<float> image(static_cast<size_t>(kSize) * kSize, std::exp2(20.0f)); // 範囲の上へ寄せられる
		const GridReadback readback{ Run(image, kSize, kSize) };
		ExpectMatchesReference(readback, image, kSize, kSize);
		const size_t top{ localexposure::CellOffsetBytes(0, 0, localexposure::kLuminanceBins - 1, 1) / 4 };
		EXPECT_EQ(readback.accum[top + 0], 1u << 29);
		EXPECT_EQ(readback.accum[top + 1], localexposure::kWeightScale * kSize * kSize);
		const size_t tile{ localexposure::TileOffsetBytes(0, 0, 1, 1) / 4 };
		EXPECT_EQ(readback.accum[tile + 0], localexposure::kMaxEncodedValue * kSize * kSize);
	}

	// シェーダ側のピボット: シーンを 2^3 倍にし、露出を 1/4(= ピボット +2 EV)・補正 +1 EV(= さらに +1 EV)にすると、
	// 集計はピボット 0 の元画像と完全に同じになる(CPU のピボット計算を通さない独立した期待値)。
	// ピボットを 0 に固定する / 補正 EV を足し忘れる / 露出を見ない、のどれでも 1 EV 以上ずれて落ちる。
	TEST_F(LocalExposureGridTest, PivotFollowsExposureAndCompensationOnGpu)
	{
		constexpr uint32_t kWidth{ 70 };
		constexpr uint32_t kHeight{ 40 };
		const std::vector<float> image{ PatternImage(kWidth, kHeight) };
		const GridReadback reference{ Run(image, kWidth, kHeight) };
		ExpectMatchesReference(reference, image, kWidth, kHeight);

		std::vector<float> scaled{ image };
		for (float& value : scaled) { value *= 8.0f; }
		const GridReadback shifted{ Run(scaled, kWidth, kHeight, kMiddleGray / 4.0f, 1.0f) };
		EXPECT_EQ(shifted.accum, reference.accum);

		// 露出だけ / 補正だけでは一致しない(それぞれが効いていること)。
		EXPECT_NE(Run(scaled, kWidth, kHeight, kMiddleGray / 4.0f, 0.0f).accum, reference.accum);
		EXPECT_NE(Run(scaled, kWidth, kHeight, kMiddleGray, 1.0f).accum, reference.accum);
	}

	// 端の平滑化の値を、CPU 実装を通さない定数で固定する。左端のタイルだけに画素がある 5×1 タイルの画像:
	//   セル([1,4,6,4,1]/16・端へ寄せる): 左から 11/16、5/16、1/16、0、0
	//   広域 base 用のタイル(9 タップの二項・端へ寄せる): 左から 163/256、93/256、37/256、9/256、1/256
	// (「5 タップを端で寄せながら 2 回」だと左端は 142/256 になる。仕様は 9 タップを 1 回。)
	TEST_F(LocalExposureGridTest, EdgeSmoothingMatchesIndependentConstants)
	{
		constexpr uint32_t kTile{ localexposure::kTilePixels };
		constexpr uint32_t kWidth{ kTile * 5 };
		constexpr uint32_t kHeight{ kTile };
		std::vector<float> image(static_cast<size_t>(kWidth) * kHeight, 0.0f);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kTile; ++x)
			{
				image[static_cast<size_t>(y) * kWidth + x] = LuminanceAt(0.0f); // ビン 16 の少し上(重みはビン 16 と 17 に分かれる)
			}
		}
		const GridReadback readback{ Run(image, kWidth, kHeight) };
		ASSERT_EQ(readback.gridWidth, 5u);
		ASSERT_EQ(readback.gridHeight, 1u);

		// 画素数(タイルの +1 語): 1024 × 係数。Y は 1 タイルなので係数 1。
		constexpr float kPixels{ static_cast<float>(kTile * kTile) };
		constexpr float kTileFactors[5]{ 163.0f / 256.0f, 93.0f / 256.0f, 37.0f / 256.0f, 9.0f / 256.0f, 1.0f / 256.0f };
		// セルの重みの合計(全ビン): 輝度軸の平滑化は合計を保たない(端のビンへ寄せる)が、中央付近のビンだけなので保たれる。64 × 1024 × 係数。
		constexpr float kCellFactors[5]{ 11.0f / 16.0f, 5.0f / 16.0f, 1.0f / 16.0f, 0.0f, 0.0f };
		for (uint32_t tile{ 0 }; tile < 5; ++tile)
		{
			const size_t tileWord{ localexposure::TileOffsetBytes(tile, 0, 5, 1) / 4 };
			EXPECT_NEAR(readback.grid[tileWord + 1], kPixels * kTileFactors[tile], 1.0e-2f) << "tile " << tile;
			float weightSum{ 0.0f };
			for (uint32_t bin{ 0 }; bin < localexposure::kLuminanceBins; ++bin)
			{
				weightSum += readback.grid[localexposure::CellOffsetBytes(tile, 0, bin, 5) / 4 + 1];
			}
			EXPECT_NEAR(weightSum, static_cast<float>(localexposure::kWeightScale) * kPixels * kCellFactors[tile], 1.0e-1f) << "tile " << tile;
		}
	}

	// 同じ入力を 2 回 → 平滑化後までビット一致(整数集計は順序に依らない)。
	TEST_F(LocalExposureGridTest, IsDeterministic)
	{
		constexpr uint32_t kWidth{ 96 };
		constexpr uint32_t kHeight{ 64 };
		const std::vector<float> image{ PatternImage(kWidth, kHeight) };
		const GridReadback first{ Run(image, kWidth, kHeight) };
		const GridReadback second{ Run(image, kWidth, kHeight) };
		EXPECT_EQ(first.accum, second.accum);
		ASSERT_EQ(first.grid.size(), second.grid.size());
		EXPECT_EQ(std::memcmp(first.grid.data(), second.grid.data(), first.grid.size() * sizeof(float)), 0);
	}

	// ===== 適用(グリッドを画素の位置と log 輝度で読む → 補正量)。Tonemap が呼ぶ共有関数を、テスト専用 CS で画素ごとに評価する。 =====

	namespace
	{
		[[nodiscard]] LocalExposureParams ApplyParams(const float softMix = 0.0f)
		{
			LocalExposureParams params{};
			params.strength = 1.0f; // contrast 0.5 / 上限 ±2 EV は既定のまま
			params.softMix = softMix;
			return params;
		}

		/** GT トーンマップ(Tonemap.slang の TonemapGT と同じ係数)→ sRGB → 8 bit。r.Tonemap 1 の SDR 出力の予測値。 */
		[[nodiscard]] double ExpectedGtSrgb8(const double x)
		{
			constexpr double P{ 1.0 }, a{ 1.0 }, m{ 0.22 }, l{ 0.4 }, c{ 1.33 }, b{ 0.0 };
			const double l0{ ((P - m) * l) / a };
			const double S0{ m + l0 };
			const double S1{ m + a * l0 };
			const double C2{ (a * P) / (P - S1) };
			const double CP{ -C2 / P };
			const double t{ std::clamp(x / m, 0.0, 1.0) };
			const double w0{ 1.0 - t * t * (3.0 - 2.0 * t) };
			const double w2{ x >= S0 ? 1.0 : 0.0 };
			const double w1{ 1.0 - w0 - w2 };
			const double toe{ m * std::pow((std::max)(x / m, 0.0), c) + b };
			const double linear{ m + a * (x - m) };
			const double shoulder{ P - (P - S1) * std::exp(CP * (x - S0)) };
			const double display{ std::clamp(toe * w0 + linear * w1 + shoulder * w2, 0.0, 1.0) };
			const double srgb{ display <= 0.0031308 ? display * 12.92 : 1.055 * std::pow(display, 1.0 / 2.4) - 0.055 };
			return srgb * 255.0;
		}
	}

	// 一様な画像: base は画素そのもの(どこで読んでも同じ)なので、補正量は式から直接決まる(CPU の読み出し実装を通さない期待値)。
	// 既定(contrast 0.5)では遷移の外で F(b) - b = -b / 2。評価する画像は別の解像度(端の画素・端のタイルを含む)。
	TEST_F(LocalExposureGridTest, UniformImageGivesAnalyticCorrection)
	{
		constexpr uint32_t kSourceWidth{ 150 };
		constexpr uint32_t kSourceHeight{ 77 };
		constexpr uint32_t kTargetWidth{ 61 };
		constexpr uint32_t kTargetHeight{ 37 };
		for (const float eighths : { -24.0f, 24.0f, 0.0f }) // -3 EV / +3 EV / ピボット
		{
			const std::vector<float> source(static_cast<size_t>(kSourceWidth) * kSourceHeight, LuminanceAt(eighths));
			const std::vector<float> target(static_cast<size_t>(kTargetWidth) * kTargetHeight, LuminanceAt(eighths));
			const ApplyReadback readback{ RunApply(source, kSourceWidth, kSourceHeight, target, kTargetWidth, kTargetHeight, ApplyParams(), false) };
			const float relative{ eighths / 8.0f + kPivotOffsetEv };
			const float expected{ localexposure::BaseCurve(relative, 0.5f, 0.5f) - relative };
			if (eighths != 0.0f)
			{
				EXPECT_NEAR(expected, -relative * 0.5f, 1.0e-5f); // 式の確認: 遷移の外では -b / 2
			}
			for (size_t pixel{ 0 }; pixel < readback.evaluation.size() / 4; ++pixel)
			{
				ASSERT_EQ(readback.evaluation[pixel * 4 + 3], 1.0f) << "pixel " << pixel << "(valid・頭打ちなし)";
				ASSERT_NEAR(readback.evaluation[pixel * 4 + 1], relative, 1.0f / 128.0f) << "base, pixel " << pixel;
				ASSERT_NEAR(readback.evaluation[pixel * 4 + 0], expected, 1.0f / 128.0f) << "deltaEV, pixel " << pixel;
			}
		}
	}

	// 模様のある画像を別の解像度で評価し、全画素を CPU の読み出し実装(同じ式)と比べる。黒い画素は補正しない。
	TEST_F(LocalExposureGridTest, ApplyMatchesCpuSliceAtDifferentResolution)
	{
		constexpr uint32_t kSourceWidth{ 150 };
		constexpr uint32_t kSourceHeight{ 77 };
		constexpr uint32_t kTargetWidth{ 211 };
		constexpr uint32_t kTargetHeight{ 97 };
		const std::vector<float> source{ PatternImage(kSourceWidth, kSourceHeight) };
		std::vector<float> target{ PatternImage(kTargetWidth, kTargetHeight) };
		target[5] = 0.0f; // 黒: 統計の対象外 = 補正 0
		for (const float softMix : { 0.0f, 0.35f, 1.0f })
		{
			const LocalExposureParams params{ ApplyParams(softMix) };
			const ApplyReadback readback{ RunApply(source, kSourceWidth, kSourceHeight, target, kTargetWidth, kTargetHeight, params, false) };
			uint32_t mismatches{ 0 };
			uint32_t corrected{ 0 };
			for (uint32_t y{ 0 }; y < kTargetHeight; ++y)
			{
				for (uint32_t x{ 0 }; x < kTargetWidth; ++x)
				{
					const size_t pixel{ static_cast<size_t>(y) * kTargetWidth + x };
					const float luminance{ target[pixel] };
					float expectedDelta{ 0.0f };
					float expectedValid{ 0.0f };
					if (luminance > 0.0f)
					{
						const float relative{ localexposure::RelativeLogLuminance(luminance, 0.0f) };
						const localexposure::BaseSample base{ localexposure::SampleBase(readback.grid.grid.data(), readback.grid.gridWidth,
							readback.grid.gridHeight, static_cast<float>(kSourceWidth) / 32.0f, static_cast<float>(kSourceHeight) / 32.0f,
							(static_cast<float>(x) + 0.5f) / kTargetWidth, (static_cast<float>(y) + 0.5f) / kTargetHeight, relative, softMix) };
						if (base.hasBase)
						{
							expectedDelta = localexposure::DeltaEv(base.base, params);
							expectedValid = 1.0f;
						}
					}
					const float delta{ readback.evaluation[pixel * 4 + 0] };
					const bool valid{ (static_cast<uint32_t>(readback.evaluation[pixel * 4 + 3]) & 1u) != 0 };
					corrected += std::fabs(delta) > 0.1f ? 1u : 0u;
					if ((std::fabs(delta - expectedDelta) > 2.0e-3f || valid != (expectedValid != 0.0f)) && mismatches++ < 5)
					{
						ADD_FAILURE() << "softMix " << softMix << " 画素 (" << x << ", " << y << "): GPU " << delta << " / CPU " << expectedDelta;
					}
				}
			}
			EXPECT_EQ(mismatches, 0u) << "softMix " << softMix;
			EXPECT_GT(corrected, kTargetWidth * kTargetHeight / 4) << "補正がほとんど掛かっていない(全部 0 でも一致してしまう)";
			EXPECT_EQ(readback.evaluation[5 * 4 + 0], 0.0f); // 黒い画素
			EXPECT_EQ(readback.evaluation[5 * 4 + 3], 0.0f);
		}
	}

	// 明暗の境界: 輪郭を保つ base(softMix 0)は境界の手前の暗い画素を「暗い側」として扱い、持ち上げが上限(+2 EV)まで掛かる。
	// 広域 base(softMix 1)は明暗を平均するので、同じ画素の補正は小さい。向きも確認(暗い側は持ち上げ、明るい側は抑える)。
	TEST_F(LocalExposureGridTest, EdgeAwareBaseKeepsFullCorrectionNextToAStep)
	{
		constexpr uint32_t kWidth{ 256 };
		constexpr uint32_t kHeight{ 64 };
		std::vector<float> image(static_cast<size_t>(kWidth) * kHeight);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				image[static_cast<size_t>(y) * kWidth + x] = LuminanceAt(x < kWidth / 2 ? -32.0f : 32.0f); // -4 EV | +4 EV
			}
		}
		const auto deltaAt = [&](const ApplyReadback& readback, const uint32_t x) { return readback.evaluation[(static_cast<size_t>(32) * kWidth + x) * 4]; };
		const ApplyReadback edgeAware{ RunApply(image, kWidth, kHeight, image, kWidth, kHeight, ApplyParams(0.0f), false) };
		const ApplyReadback soft{ RunApply(image, kWidth, kHeight, image, kWidth, kHeight, ApplyParams(1.0f), false) };

		// 奥(境界から遠い): どちらも ±2 EV(F(∓4) - (∓4) = ±2 = 上限ちょうど)。
		EXPECT_NEAR(deltaAt(edgeAware, 8), 2.0f, 0.05f);
		EXPECT_NEAR(deltaAt(edgeAware, kWidth - 8), -2.0f, 0.05f);
		// 境界の直前 / 直後: 輪郭を保つ base は奥と同じ補正。
		EXPECT_NEAR(deltaAt(edgeAware, kWidth / 2 - 1), 2.0f, 0.05f);
		EXPECT_NEAR(deltaAt(edgeAware, kWidth / 2), -2.0f, 0.05f);
		// 広域 base は境界で明暗が混ざり、補正が大きく減る(符号は保つ)。
		EXPECT_LT(std::fabs(deltaAt(soft, kWidth / 2 - 1)), 0.7f);
		EXPECT_LT(std::fabs(deltaAt(soft, kWidth / 2)), 0.7f);
		EXPECT_GT(deltaAt(soft, 8), 1.0f);
		EXPECT_LT(deltaAt(soft, kWidth - 8), -1.0f);
	}

	// Tonemap への統合(SDR・GT): ローカル露出なしは「全体露出だけ」の予測値、ありは「× 2^補正量」の予測値に一致する。
	// 補正を 2 回掛ける / 掛けない、のどちらでも予測から外れる(暗い側 +2 EV・明るい側 -2 EV なので差は大きい)。
	TEST_F(LocalExposureGridTest, TonemapAppliesTheCorrectionExactlyOnce)
	{
		ScopedCVars cvars{};
		(void)cvars.Set(u8"r.Tonemap", u8"1"); // GT(CPU で予測できる単純な式)
		constexpr uint32_t kWidth{ 128 };
		constexpr uint32_t kHeight{ 64 };
		std::vector<float> image(static_cast<size_t>(kWidth) * kHeight);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				image[static_cast<size_t>(y) * kWidth + x] = LuminanceAt(x < kWidth / 2 ? -32.0f : 24.0f); // -4 EV | +3 EV
			}
		}
		const ApplyReadback readback{ RunApply(image, kWidth, kHeight, image, kWidth, kHeight, ApplyParams(), true) };
		ASSERT_EQ(readback.tonemapOff.size(), image.size() * 4);
		uint32_t mismatches{ 0 };
		double darkOff{ 0.0 }, darkOn{ 0.0 }, brightOff{ 0.0 }, brightOn{ 0.0 };
		for (size_t pixel{ 0 }; pixel < image.size(); ++pixel)
		{
			const double exposed{ static_cast<double>(image[pixel]) * kMiddleGray };
			const double delta{ readback.evaluation[pixel * 4 + 0] };
			const double expectedOff{ ExpectedGtSrgb8(exposed) };
			const double expectedOn{ ExpectedGtSrgb8(exposed * std::exp2(delta)) };
			const double off{ static_cast<double>(readback.tonemapOff[pixel * 4 + 1]) }; // G(R = G = B)
			const double on{ static_cast<double>(readback.tonemapOn[pixel * 4 + 1]) };
			if ((std::fabs(off - expectedOff) > 1.5 || std::fabs(on - expectedOn) > 1.5) && mismatches++ < 5)
			{
				ADD_FAILURE() << "画素 " << pixel << ": なし " << off << "(予測 " << expectedOff << ")/ あり " << on << "(予測 " << expectedOn << ")";
			}
			const bool dark{ (pixel % kWidth) < kWidth / 2 };
			(dark ? darkOff : brightOff) += off;
			(dark ? darkOn : brightOn) += on;
		}
		EXPECT_EQ(mismatches, 0u);
		// 向き: 暗い側は明るく、明るい側は暗くなる(コード値で十分な差)。
		const double halfPixels{ static_cast<double>(image.size()) / 2.0 };
		EXPECT_GT(darkOn / halfPixels, darkOff / halfPixels + 20.0);
		EXPECT_LT(brightOn / halfPixels, brightOff / halfPixels - 20.0);
	}

	// SDR / HDR × 3 演算子: 「ローカル露出つきの Tonemap」は「画素ごとに 2^補正量 を先に掛けた画像の、ローカル露出なしの Tonemap」と一致する
	// (演算子の式を CPU に持たない比較 = どの演算子・どの出力でも、補正が全体露出へちょうど 1 回掛かっていること)。
	TEST_F(LocalExposureGridTest, EveryOperatorAndOutputAppliesTheSameCorrection)
	{
		constexpr uint32_t kWidth{ 128 };
		constexpr uint32_t kHeight{ 64 };
		std::vector<float> image(static_cast<size_t>(kWidth) * kHeight);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				image[static_cast<size_t>(y) * kWidth + x] = LuminanceAt(x < kWidth / 2 ? -32.0f : 24.0f); // -4 EV | +3 EV
			}
		}
		const LocalExposureParams params{ ApplyParams() };
		// 補正量(GPU の評価)を先に掛けた画像。
		const ApplyReadback evaluation{ RunApply(image, kWidth, kHeight, image, kWidth, kHeight, params, false) };
		std::vector<float> prescaled(image.size());
		for (size_t pixel{ 0 }; pixel < image.size(); ++pixel)
		{
			prescaled[pixel] = image[pixel] * std::exp2(evaluation.evaluation[pixel * 4 + 0]);
		}

		for (const char8_t* tonemapOperator : { u8"1", u8"2", u8"3" })
		{
			ScopedCVars cvars{};
			(void)cvars.Set(u8"r.Tonemap", tonemapOperator);
			for (const bool hdr : { false, true })
			{
				const std::vector<float> plain{ RunTonemap(image, kWidth, kHeight, hdr) };
				const std::vector<float> applied{ RunTonemap(image, kWidth, kHeight, hdr, &image, params) };
				const std::vector<float> expected{ RunTonemap(prescaled, kWidth, kHeight, hdr) };
				ASSERT_EQ(applied.size(), expected.size());
				uint32_t mismatches{ 0 };
				double changed{ 0.0 };
				for (size_t i{ 0 }; i < applied.size(); ++i)
				{
					// SDR は 8 bit の 1 階調、HDR は half の丸め + 演算子の傾きぶん。
					const float tolerance{ hdr ? 2.0e-3f * (1.0f + std::fabs(expected[i])) : 1.5f / 255.0f };
					if (!(std::fabs(applied[i] - expected[i]) <= tolerance) && mismatches++ < 3)
					{
						ADD_FAILURE() << "r.Tonemap " << reinterpret_cast<const char*>(tonemapOperator) << (hdr ? " HDR" : " SDR") << " 値 " << i
							<< ": 適用 " << applied[i] << " / 期待 " << expected[i];
					}
					changed += std::fabs(applied[i] - plain[i]);
				}
				EXPECT_EQ(mismatches, 0u) << "r.Tonemap " << reinterpret_cast<const char*>(tonemapOperator) << (hdr ? " HDR" : " SDR");
				// 補正が実際に効いている(適用なしと十分に違う。全部 0 でも上の一致は通ってしまうため)。
				EXPECT_GT(changed / static_cast<double>(applied.size()), hdr ? 0.02 : 0.05)
					<< "r.Tonemap " << reinterpret_cast<const char*>(tonemapOperator) << (hdr ? " HDR" : " SDR");
			}
		}
	}

	// タイル中心の位置(uv → タイル座標の -0.5)を、CPU の読み出し実装を通さない値で固定する。
	// 左端のタイルだけ -4 EV、残り 4 タイルは +4 EV。広域 base(softMix 1)はタイル中心で
	//   タイル 0: 4 - 8 × 163/256、タイル 1: 4 - 8 × 93/256(9 タップの二項・端へ寄せる。画素数は全タイル同じ)
	// になり、その間は線形に補間される。半タイルずれて読むと 1 EV 以上違う。
	TEST_F(LocalExposureGridTest, TileCentreLandsOnIndependentConstants)
	{
		constexpr uint32_t kTile{ localexposure::kTilePixels };
		constexpr uint32_t kWidth{ kTile * 5 };
		constexpr uint32_t kHeight{ kTile };
		std::vector<float> image(static_cast<size_t>(kWidth) * kHeight);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				image[static_cast<size_t>(y) * kWidth + x] = LuminanceAt(x < kTile ? -32.0f : 32.0f);
			}
		}
		const ApplyReadback readback{ RunApply(image, kWidth, kHeight, image, kWidth, kHeight, ApplyParams(1.0f), false) };
		const float base0{ 4.0f - 8.0f * 163.0f / 256.0f + kPivotOffsetEv };
		const float base1{ 4.0f - 8.0f * 93.0f / 256.0f + kPivotOffsetEv };
		const auto baseAt = [&](const uint32_t x) { return readback.evaluation[(static_cast<size_t>(kHeight / 2) * kWidth + x) * 4 + 1]; };
		const auto expectedAt = [&](const uint32_t x)
		{
			const float tileCoordinate{ (static_cast<float>(x) + 0.5f) / static_cast<float>(kTile) - 0.5f }; // タイル 0 の中心 = 0
			return base0 + (base1 - base0) * tileCoordinate;
		};
		for (const uint32_t x : { 16u, 24u, 32u, 40u, 47u }) // タイル 0 の中心(x = 15.5)〜 タイル 1 の中心(x = 47.5)のあいだ
		{
			EXPECT_NEAR(baseAt(x), expectedAt(x), 0.02f) << "x = " << x;
		}
		EXPECT_LT(baseAt(16), -1.0f); // 左のタイルの中心付近はまだ暗い側(半タイル右へずれて読むと 0 付近になる)
	}

	// 統計の無い場所: 輪郭を保つ base(セル)が空なら広域 base(タイル)、それも空なら補正しない。正の輝度の画素で確かめる
	// (黒い画素は測定対象外として先に抜けるので、この分岐を通らない)。
	TEST_F(LocalExposureGridTest, EmptyStatisticsFallBackToSoftBaseThenToNoCorrection)
	{
		constexpr uint32_t kTile{ localexposure::kTilePixels };
		constexpr uint32_t kWidth{ kTile * 11 };
		constexpr uint32_t kHeight{ kTile };
		// グリッドを作る画像: 左端のタイルだけ -6 EV、残りは黒(統計なし)。
		std::vector<float> source(static_cast<size_t>(kWidth) * kHeight, 0.0f);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kTile; ++x)
			{
				source[static_cast<size_t>(y) * kWidth + x] = LuminanceAt(-48.0f);
			}
		}
		// 評価する画像: 全面 +6 EV(グリッドのどのセルにも無い輝度 = セルは空)。
		const std::vector<float> target(static_cast<size_t>(kWidth) * kHeight, LuminanceAt(48.0f));
		for (const float softMix : { 0.0f, 0.5f, 1.0f })
		{
			const ApplyReadback readback{ RunApply(source, kWidth, kHeight, target, kWidth, kHeight, ApplyParams(softMix), false) };
			const auto at = [&](const uint32_t x, const uint32_t component)
			{
				return readback.evaluation[(static_cast<size_t>(kHeight / 2) * kWidth + x) * 4 + component];
			};
			// 左端のタイル: セルは空(+6 EV の統計は無い)が、タイルには -6 EV の画素がある → 広域 base = -6 EV。softMix に依らない。
			// 補正 = F(-6) - (-6) = +3 → 上限 +2 EV で頭打ち(flags = 1 + 2)。
			EXPECT_NEAR(at(8, 1), -6.0f + kPivotOffsetEv, 0.02f) << "base, softMix " << softMix;
			EXPECT_FLOAT_EQ(at(8, 0), 2.0f) << "deltaEV, softMix " << softMix;
			EXPECT_FLOAT_EQ(at(8, 3), 3.0f) << "flags, softMix " << softMix;
			// 右端のタイル: 9 タップの広域 base も届かない(4 タイルまで)= どちらも空 → 補正しない(valid = 0)。
			EXPECT_FLOAT_EQ(at(kWidth - 8, 0), 0.0f) << "deltaEV(統計なし), softMix " << softMix;
			EXPECT_FLOAT_EQ(at(kWidth - 8, 3), 0.0f) << "flags(統計なし), softMix " << softMix;
		}
	}

	// 前のフレームの集計が残らない: 明るい画像の次に黒い画像を同じプールで回す(一時バッファは再利用され、初期値は保証されない)。
	TEST_F(LocalExposureGridTest, PreviousFrameDoesNotLeakThroughPooledBuffers)
	{
		constexpr uint32_t kSize{ 64 };
		const std::vector<float> bright(static_cast<size_t>(kSize) * kSize, LuminanceAt(40.0f));
		const GridReadback first{ Run(bright, kSize, kSize) };
		ExpectMatchesReference(first, bright, kSize, kSize);

		for (uint32_t frame{ 0 }; frame < 3; ++frame) // プールの世代が回っても残らないこと
		{
			const std::vector<float> black(static_cast<size_t>(kSize) * kSize, 0.0f);
			const GridReadback second{ Run(black, kSize, kSize) };
			for (const uint32_t word : second.accum) { ASSERT_EQ(word, 0u) << "frame " << frame; }
			for (const float value : second.grid) { ASSERT_EQ(value, 0.0f) << "frame " << frame; }
		}
	}
}
