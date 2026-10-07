#include "TestBenchDevice.h" // 計測用のデバイス(検証なし)
#include "Lighting/SubsurfaceScatteringPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

// SSS パス(Passes/SubsurfaceScattering.slang)の GPU 検証。肌画素のぼかしが **その画素のプロファイル**
// (G-Buffer2 の b = 枠番号 → 表の拡散距離、a = 1 − Subsurface Scale)で決まることを、明暗の境界のにじみ幅で確かめる
// (Docs/Design/SubsurfaceScattering.md §8.1 / §8.4)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 64 };
		constexpr float kNear{ 0.1f };
		constexpr float kViewZ{ 0.125f }; // 1 画素 ≒ 2.25mm(fov 60°)= 既定の肌(d = 3mm)で半径 4〜5 画素
		constexpr float kAlbedo{ 0.5f };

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
					// 非正規化数を正規化する。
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

		class SubsurfaceScatteringPassTest : public ::testing::Test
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
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_pass = std::make_unique<SubsurfaceScatteringPass>(*_device, *_shaders, *_psoCache);

				// 入力: 左半分だけ光が当たった肌(拡散放射照度 1 / 0 の段差)。
				std::vector<float> diffuse(static_cast<size_t>(kSize) * kSize * 4, 0.0f);
				std::vector<float> baseColor(static_cast<size_t>(kSize) * kSize * 4, kAlbedo);
				std::vector<float> depth(static_cast<size_t>(kSize) * kSize, kNear / kViewZ); // reverse-Z 無限遠
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
						const float lit{ x < kSize / 2 ? 1.0f : 0.0f };
						diffuse[i + 0] = diffuse[i + 1] = diffuse[i + 2] = lit;
						baseColor[i + 3] = 25.0f / 255.0f; // 肌の印(厚み 25/127)
					}
				}
				_diffuse = CreateTexture(u8"SssTestDiffuse", rhi::TextureFormat::R32G32B32A32_Float, diffuse.data(), 16);
				_baseColor = CreateTexture(u8"SssTestBaseColor", rhi::TextureFormat::R32G32B32A32_Float, baseColor.data(), 16);
				_depth = CreateTexture(u8"SssTestDepth", rhi::TextureFormat::R32_Float, depth.data(), 4);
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

			[[nodiscard]] rhi::TextureHandle CreateTexture(const char8_t* name, const rhi::TextureFormat format,
				const void* data, const uint32_t bytesPerPixel, const uint32_t width = kSize, const uint32_t height = kSize)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = width;
				desc.height = height;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"SssTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < height; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						static_cast<const uint8_t*>(data) + static_cast<size_t>(y) * width * bytesPerPixel,
						static_cast<size_t>(width) * bytesPerPixel);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return texture;
			}

			/** G-Buffer2(RGBA8)を全画素同じ b / a で作る(b = プロファイルの枠番号、a = 1 − Subsurface Scale)。 */
			[[nodiscard]] rhi::TextureHandle CreateGBuffer2(const uint8_t slot, const uint8_t oneMinusScale)
			{
				std::vector<uint8_t> data(static_cast<size_t>(kSize) * kSize * 4, 0);
				for (size_t i{ 0 }; i < data.size(); i += 4)
				{
					data[i + 0] = 128; // roughness
					data[i + 2] = slot;
					data[i + 3] = oneMinusScale;
				}
				return CreateTexture(u8"SssTestGBuffer2", rhi::TextureFormat::R8G8B8A8_Unorm, data.data(), 4);
			}

			/** G-Buffer2 を列ごとの枠番号で作る(columnSlot[x] = その列の枠番号。Scale は 1)。 */
			[[nodiscard]] rhi::TextureHandle CreateGBuffer2PerColumn(const std::vector<uint8_t>& columnSlot)
			{
				std::vector<uint8_t> data(static_cast<size_t>(kSize) * kSize * 4, 0);
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
						data[i + 0] = 128;
						data[i + 2] = columnSlot[x];
					}
				}
				return CreateTexture(u8"SssTestGBuffer2Columns", rhi::TextureFormat::R8G8B8A8_Unorm, data.data(), 4);
			}

			/** 列 [beginX, endX) の赤の平均(上下の端の行は外す)。 */
			[[nodiscard]] static float ColumnMean(const std::vector<float>& pixels, const uint32_t beginX, const uint32_t endX)
			{
				double sum{ 0.0 };
				uint32_t count{ 0 };
				for (uint32_t y{ 16 }; y < kSize - 16; ++y)
				{
					for (uint32_t x{ beginX }; x < endX; ++x)
					{
						sum += pixels[(static_cast<size_t>(y) * kSize + x) * 4];
						++count;
					}
				}
				return static_cast<float>(sum / count);
			}

			/** プロファイルの表(256 × 80B)を GPU へ上げて SRV を返す。分離型の核(表から CPU で作る)も一緒に上げる。 */
			[[nodiscard]] uint32_t CreateProfileTable(const std::vector<SubsurfaceProfileGpu>& table)
			{
				const uint32_t tableSrv{ CreateRawBuffer(table.data(), table.size() * sizeof(SubsurfaceProfileGpu)) };
				std::vector<SubsurfaceKernelTapGpu> kernels{};
				BuildSubsurfaceKernels(Span<const SubsurfaceProfileGpu>{ table.data(), table.size() },
					SubsurfaceScatteringPass::CurrentMaxRadiusU(), kernels);
				_kernelSrvByTable[tableSrv] = CreateRawBuffer(kernels.data(), kernels.size() * sizeof(SubsurfaceKernelTapGpu));
				return tableSrv;
			}

			[[nodiscard]] uint32_t CreateRawBuffer(const void* data, const size_t bytes)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"SssTestProfileTable" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"SssTestProfileStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvPixel);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return _device->GetSrvIndex(buffer);
			}

			/** 既定の設定: 円盤・上限 24・適応サンプルなし(品質段と適応サンプルは専用のテストで見る)。 */
			[[nodiscard]] static SubsurfaceBlurSettings DiskSettings()
			{
				return SubsurfaceScatteringPass::ResolveBlurSettings(/*quality*/ 2, /*method*/ 0, /*samples*/ 0,
					/*samplesPerPixel*/ 0.0f, /*followSurface*/ 1.0f, /*temporalAccumulation*/ true);
			}
			[[nodiscard]] static SubsurfaceBlurSettings SeparableSettings(const int32_t quality)
			{
				return SubsurfaceScatteringPass::ResolveBlurSettings(quality, /*method*/ 1, 0, 0.0f, 1.0f, true);
			}

			/**
			* パスを 1 回走らせ、合成後のシーンカラー(RGBA16F)を float で読み戻す。シーンカラーは 0 で始める
			* (パスは加算で描き込む = 読み戻した値が「足された量」)。
			*/
			[[nodiscard]] std::vector<float> Run(const rhi::TextureHandle gbuffer2, const uint32_t profileBufferSrv,
				const SubsurfaceBlurSettings& settings = DiskSettings())
			{
				constexpr uint32_t kRowPitch{ kSize * 8 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({
					.sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"SssTestReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const auto import = [&](const char8_t* name, const rhi::TextureHandle texture) -> RGTextureHandle
					{
						return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
							rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel);
					};
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, kNear));
					// b1(PerView)。このパスは射影を自前の定数で受けるので中身は使わないが、束縛は要る。
					const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(1024, 256) };
					std::memset(viewConstants.cpuAddress, 0, 1024);
					view.SetViewConstants(viewConstants.gpuAddress);

					// シーンカラー(RGBA16F の描画先)を 0 でクリアしてから渡す。
					rhi::TextureDesc sceneDesc{};
					sceneDesc.width = kSize;
					sceneDesc.height = kSize;
					sceneDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
					sceneDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
					const RGTextureHandle output{ graph.CreateTexture(u8"SssTestSceneColor", sceneDesc) };
					struct ClearData
					{
						RGTextureHandle target{};
					};
					graph.AddRasterPass<ClearData>(u8"SssTestClearSceneColor",
						[&](RasterPassBuilder& builder, ClearData& data)
						{
							data.target = builder.UseColorTarget(graph.CreateRTV(output), rhi::RenderTargetAction::Clear_Store);
						},
						[](const RenderGraphRegistry&, const ClearData&, rhi::CommandContext&) {});

					const auto kernel{ _kernelSrvByTable.find(profileBufferSrv) };
					_pass->AddPass(graph, view, output, import(u8"SssTestDiffuse", _diffuse),
						import(u8"SssTestBaseColor", _baseColor), import(u8"SssTestGBuffer2", gbuffer2),
						import(u8"SssTestDepth", _depth), /*temporalNoiseIndex*/ 0, profileBufferSrv,
						kernel != _kernelSrvByTable.end() ? kernel->second : rhi::InvalidBindlessIndex, settings);

					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SssTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
							.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"SssTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, output](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(output), 0, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				std::vector<float> pixels(static_cast<size_t>(kSize) * kSize * 4);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					const uint16_t* row{ reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * kRowPitch) };
					for (uint32_t x{ 0 }; x < kSize * 4; ++x)
					{
						pixels[static_cast<size_t>(y) * kSize * 4 + x] = HalfToFloat(row[x]);
					}
				}
				_device->DestroyBuffer(readback);
				return pixels;
			}

			/**
			* 計測用: 任意の大きさの入力でパスを走らせ、Passes.SubsurfaceScattering* の GPU 時間の和(MaxFramesInFlight 前の
			* フレームの回収値)を返す。読み戻しはしない。profiler はフレームをまたいで同じものを使う。
			*/
			double RunTimed(RenderGraphProfiler& profiler, const uint32_t width, const uint32_t height, const rhi::TextureHandle diffuse,
				const rhi::TextureHandle baseColor, const rhi::TextureHandle gbuffer2, const rhi::TextureHandle depth,
				const uint32_t profileBufferSrv, const SubsurfaceBlurSettings& settings)
			{
				_device->BeginFrame();
				profiler.BeginFrame();
				double passMs{ 0.0 };
				for (const RenderGraphProfiler::PassTiming& timing : profiler.GetLatestTimings())
				{
					if (std::strncmp(AsChar(timing.passName.c_str()), "Passes.SubsurfaceScattering", 27) == 0)
					{
						passMs += timing.milliseconds;
					}
				}
				{
					RenderGraph graph{ *_device, *_pool, &profiler };
					const auto import = [&](const char8_t* name, const rhi::TextureHandle texture) -> RGTextureHandle
					{
						return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
							rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel);
					};
					RenderView view{};
					view.SetDimensions(width, height);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f,
						static_cast<float>(width) / static_cast<float>(height), kNear));
					const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(1024, 256) };
					std::memset(viewConstants.cpuAddress, 0, 1024);
					view.SetViewConstants(viewConstants.gpuAddress);
					rhi::TextureDesc sceneDesc{};
					sceneDesc.width = width;
					sceneDesc.height = height;
					sceneDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
					sceneDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
					const RGTextureHandle output{ graph.CreateTexture(u8"SssTestSceneColor", sceneDesc) };
					struct ClearData
					{
						RGTextureHandle target{};
					};
					graph.AddRasterPass<ClearData>(u8"SssTestClearSceneColor",
						[&](RasterPassBuilder& builder, ClearData& data)
						{
							data.target = builder.UseColorTarget(graph.CreateRTV(output), rhi::RenderTargetAction::Clear_Store);
						},
						[](const RenderGraphRegistry&, const ClearData&, rhi::CommandContext&) {});
					const auto kernel{ _kernelSrvByTable.find(profileBufferSrv) };
					_pass->AddPass(graph, view, output, import(u8"SssTestDiffuse", diffuse), import(u8"SssTestBaseColor", baseColor),
						import(u8"SssTestGBuffer2", gbuffer2), import(u8"SssTestDepth", depth), /*temporalNoiseIndex*/ 0, profileBufferSrv,
						kernel != _kernelSrvByTable.end() ? kernel->second : rhi::InvalidBindlessIndex, settings);
					// 出力を読む側が無いと合成パスが落とされるので、読む(コピーはしない)パスを 1 つ置く。
					struct KeepData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<KeepData>(u8"SssTestKeep",
						[&](ComputePassBuilder& builder, KeepData& data)
						{
							data.color = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
							builder.SideEffect(); // 出力を持たないパスはカリングされる(= 上流の合成パスも落ちる)
						},
						[](const RenderGraphRegistry&, const KeepData&, rhi::CommandContext&) {});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();
				return passMs;
			}

			/**
			* 暗い側(境界から 2 画素以上離れた列)へにじんだ量の平均(チャネル c)。上下の端(カーネルが画面外へ出る行)は外す。
			* ぼかしが無ければ 0、拡散距離が長いほど大きい。
			*/
			[[nodiscard]] static float Bleed(const std::vector<float>& pixels, const uint32_t channel)
			{
				double sum{ 0.0 };
				uint32_t count{ 0 };
				for (uint32_t y{ 16 }; y < kSize - 16; ++y)
				{
					for (uint32_t x{ kSize / 2 + 2 }; x < kSize / 2 + 12; ++x)
					{
						sum += pixels[(static_cast<size_t>(y) * kSize + x) * 4 + channel];
						++count;
					}
				}
				return static_cast<float>(sum / count);
			}

			[[nodiscard]] static float MaxDifference(const std::vector<float>& a, const std::vector<float>& b)
			{
				float worst{ 0.0f };
				for (size_t i{ 0 }; i < a.size(); ++i)
				{
					worst = (std::max)(worst, std::abs(a[i] - b[i]));
				}
				return worst;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<SubsurfaceScatteringPass> _pass{};
			std::unordered_map<uint32_t, uint32_t> _kernelSrvByTable{}; // 表の SRV → その表から作った核の SRV
			rhi::TextureHandle _diffuse{};
			rhi::TextureHandle _baseColor{};
			rhi::TextureHandle _depth{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
		};

		/** 計測用の fixture: デバイスは CreateBenchDevice(検証なし。TestBenchDevice.h)。 */
		class SubsurfaceScatteringPassBench : public SubsurfaceScatteringPassTest
		{
		protected:
			[[nodiscard]] std::unique_ptr<rhi::Device> CreateDevice() const override { return CreateBenchDevice(); }
		};

		/** 表: 枠 0 = 既定(r.SSS.* の既定値と同じ)、枠 3 = 拡散距離 3 倍、枠 255 = 青が最大(赤が最大でないプロファイル)。 */
		[[nodiscard]] std::vector<SubsurfaceProfileGpu> MakeTable()
		{
			std::vector<SubsurfaceProfileGpu> table(SubsurfaceProfileTable::kCapacity);
			table[0] = SubsurfaceScatteringPass::CurrentProfileGpu();
			table[3] = table[0];
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				table[3].diffusionDistance[c] = table[0].diffusionDistance[c] * 3.0f;
			}
			table[255] = table[0];
			table[255].diffusionDistance[0] = table[0].diffusionDistance[2];
			table[255].diffusionDistance[2] = table[0].diffusionDistance[0];
			return table;
		}
	}

	/** 枠番号でぼかしの幅が変わる。枠 0 は「表なし」(既定のプロファイル)と同じ結果。 */
	TEST_F(SubsurfaceScatteringPassTest, BlurRadiusComesFromTheProfileSlot)
	{
		const std::vector<SubsurfaceProfileGpu> table{ MakeTable() };
		const uint32_t tableSrv{ CreateProfileTable(table) };

		const std::vector<float> noTable{ Run(CreateGBuffer2(0, 0), rhi::InvalidBindlessIndex) };
		const std::vector<float> slot0{ Run(CreateGBuffer2(0, 0), tableSrv) };
		const std::vector<float> slot3{ Run(CreateGBuffer2(3, 0), tableSrv) };
		const std::vector<float> slot255{ Run(CreateGBuffer2(255, 0), tableSrv) };

		EXPECT_GT(Bleed(noTable, 0), 0.005f) << "前提: 既定のプロファイルで暗い側へにじむ";
		EXPECT_EQ(MaxDifference(noTable, slot0), 0.0f) << "枠 0 = 既定のプロファイル(表なしと同じ)";
		// 拡散距離 3 倍 = にじみは明確に増える(測る帯は境界から 2〜12 画素。既定の半径は 4〜5 画素)。
		EXPECT_GT(Bleed(slot3, 0), Bleed(slot0, 0) * 1.5f) << "枠 3(拡散距離 3 倍)が使われていない";

		// 既定は赤が最も遠くまで届く。枠 255 は赤と青を入れ替えたプロファイル = 青が最も遠くまで届く
		// (半径サンプリングの基準を「赤」と決め打ちしていると、青の裾が切れて入れ替わらない)。
		EXPECT_GT(Bleed(slot0, 0), Bleed(slot0, 2) * 1.5f) << "前提: 既定は赤 > 青";
		EXPECT_NEAR(Bleed(slot255, 2), Bleed(slot0, 0), Bleed(slot0, 0) * 0.02f) << "枠 255 の青 = 既定の赤";
		EXPECT_NEAR(Bleed(slot255, 0), Bleed(slot0, 2), Bleed(slot0, 0) * 0.02f) << "枠 255 の赤 = 既定の青";

		// 表の枠を入れ替えても同じ: 「枠 3 に置いた 3 倍」と「枠 0 に置いた 3 倍」は同じ結果。
		std::vector<SubsurfaceProfileGpu> swapped(SubsurfaceProfileTable::kCapacity);
		swapped[0] = table[3];
		EXPECT_EQ(MaxDifference(Run(CreateGBuffer2(0, 0), CreateProfileTable(swapped)), slot3), 0.0f);
	}

	/** Subsurface Scale はぼかしの半径に掛かる。0(a = 255)はぼかさない = 拡散 × アルベドをそのまま足す。 */
	TEST_F(SubsurfaceScatteringPassTest, SubsurfaceScaleShrinksTheBlurAndZeroDisablesIt)
	{
		const uint32_t tableSrv{ CreateProfileTable(MakeTable()) };
		const std::vector<float> full{ Run(CreateGBuffer2(0, 0), tableSrv) };
		const std::vector<float> half{ Run(CreateGBuffer2(0, 128), tableSrv) };
		const std::vector<float> zero{ Run(CreateGBuffer2(0, 255), tableSrv) };

		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const float expected{ x < kSize / 2 ? kAlbedo : 0.0f };
				for (uint32_t c{ 0 }; c < 3; ++c)
				{
					ASSERT_EQ(zero[(static_cast<size_t>(y) * kSize + x) * 4 + c], expected) << "画素 (" << x << ", " << y << ")";
				}
			}
		}
		EXPECT_GT(Bleed(full, 0), 0.005f) << "前提: Scale 1 はにじむ";
		EXPECT_LT(Bleed(half, 0), Bleed(full, 0) * 0.8f) << "Scale 0.5 はにじみが減る";
		EXPECT_GT(Bleed(half, 0), 0.0f) << "Scale 0.5 はまだにじむ";
	}

	/** 別のプロファイルの画素は混ぜない(拡散距離もアルベドの掛け方も違う)。中身が同じでも枠が違えば棄却する。 */
	TEST_F(SubsurfaceScatteringPassTest, NeighborsWithADifferentProfileAreRejected)
	{
		std::vector<SubsurfaceProfileGpu> table{ MakeTable() };
		table[7] = table[0]; // 中身は同じ・枠だけ違う
		const uint32_t tableSrv{ CreateProfileTable(table) };

		// 光の当たる左半分 = 枠 7、暗い右半分 = 枠 0。
		std::vector<uint8_t> columns(kSize, 0);
		for (uint32_t x{ 0 }; x < kSize / 2; ++x) { columns[x] = 7; }
		const std::vector<float> split{ Run(CreateGBuffer2PerColumn(columns), tableSrv) };
		const std::vector<float> same{ Run(CreateGBuffer2(0, 0), tableSrv) };

		EXPECT_GT(Bleed(same, 0), 0.005f) << "前提: 同じプロファイルなら境界を越えてにじむ";
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const float value{ split[(static_cast<size_t>(y) * kSize + x) * 4] };
				if (x < kSize / 2)
				{
					// 明るい側: 有効なサンプルは全部 1 = 正規化して 1(重みの和の割り算の丸めぶんだけ許す)。
					ASSERT_NEAR(value, kAlbedo, 1.0e-3f) << "画素 (" << x << ", " << y << ")";
				}
				else
				{
					// 暗い側: 明るい側(別の枠)のサンプルが 1 つでも混ざれば 0 にならない。
					ASSERT_EQ(value, 0.0f) << "画素 (" << x << ", " << y << ")";
				}
			}
		}
	}

	/**
	* 境界の色 B(§8.6): 棄却した重みのうち B の割合だけを中心値へ戻す。B = 0 は有効な重みだけで正規化(従来どおり)。
	* 暗い肌の帯(列 32〜35)の右が別のプロファイル(棄却される)のとき、B を上げると帯は「周りの明るい肌」より「自分の値(暗い)」へ寄る。
	*/
	TEST_F(SubsurfaceScatteringPassTest, BoundaryBleedPullsBorderPixelsTowardTheirOwnValue)
	{
		std::vector<uint8_t> columns(kSize, 0);
		for (uint32_t x{ kSize / 2 + 4 }; x < kSize; ++x) { columns[x] = 7; }
		const rhi::TextureHandle gbuffer2{ CreateGBuffer2PerColumn(columns) };

		std::vector<SubsurfaceProfileGpu> table{ MakeTable() };
		const std::vector<float> noBleed{ Run(gbuffer2, CreateProfileTable(table)) };
		table[0].boundaryBleed[0] = table[0].boundaryBleed[1] = table[0].boundaryBleed[2] = 1.0f;
		const std::vector<float> fullBleed{ Run(gbuffer2, CreateProfileTable(table)) };
		table[0].boundaryBleed[0] = table[0].boundaryBleed[1] = table[0].boundaryBleed[2] = 0.5f;
		const std::vector<float> halfBleed{ Run(gbuffer2, CreateProfileTable(table)) };

		const float none{ ColumnMean(noBleed, kSize / 2, kSize / 2 + 4) };
		const float half{ ColumnMean(halfBleed, kSize / 2, kSize / 2 + 4) };
		const float full{ ColumnMean(fullBleed, kSize / 2, kSize / 2 + 4) };
		EXPECT_GT(none, 0.01f) << "前提: 帯へ明るい肌がにじんでいる";
		EXPECT_LT(full, none * 0.9f) << "B = 1 で帯が自分の値(暗い)へ寄っていない";
		EXPECT_LT(full, half);
		EXPECT_LT(half, none);
		EXPECT_GT(full, 0.0f) << "B = 1 でも有効なサンプルの分はにじむ";
		// 棄却が起きない画素(境界から遠い明るい側)は B に依らない。
		EXPECT_EQ(ColumnMean(noBleed, 4, 12), ColumnMean(fullBleed, 4, 12));
	}

	/** PrePost: ぼかしの後に掛けるのは √アルベド(分離バッファ側に残りの √アルベドが入っている前提)。 */
	TEST_F(SubsurfaceScatteringPassTest, PrePostAlbedoModeMultipliesBySqrtAlbedoAfterTheBlur)
	{
		std::vector<SubsurfaceProfileGpu> table{ MakeTable() };
		table[5] = table[0];
		table[5].albedoMode = 1;
		const uint32_t tableSrv{ CreateProfileTable(table) };
		const std::vector<float> post{ Run(CreateGBuffer2(0, 0), tableSrv) };
		const std::vector<float> prePost{ Run(CreateGBuffer2(5, 0), tableSrv) };
		const float ratio{ std::sqrt(kAlbedo) / kAlbedo };
		float worst{ 0.0f };
		for (size_t i{ 0 }; i < post.size(); ++i)
		{
			if (i % 4 != 3)
			{
				worst = (std::max)(worst, std::abs(prePost[i] - post[i] * ratio));
			}
		}
		EXPECT_LT(worst, 2.0e-3f) << "同じ入力なら PrePost の出力は Post の √アルベド / アルベド 倍";
		EXPECT_GT(Bleed(prePost, 0), 0.005f);
	}

	/**
	* 分離型(§8.9): 照度が 1 方向にだけ変わる場面(まっすぐな明暗の境界)では、円盤と同じにじみ方になる。
	* 乱数を使わないので、境界に平行な方向(行)には値が変わらない。片側 5 と片側 8 の核はどちらも使える。
	*/
	TEST_F(SubsurfaceScatteringPassTest, SeparableMatchesTheDiskAcrossAStraightEdgeWithoutNoise)
	{
		const uint32_t tableSrv{ CreateProfileTable(MakeTable()) };
		// 既定の肌(裾切りまでの半径 ≒ 13 画素)。核は離散のタップなので、半径が画素数に対して大きすぎると
		// (タップの間隔が数画素を超えると)段差の近くが階段状になる = 現実的な半径で比べる。
		const rhi::TextureHandle gbuffer2{ CreateGBuffer2(0, 0) };
		// 参照 = 円盤を多めのサンプルで。
		SubsurfaceBlurSettings reference{ DiskSettings() };
		reference.maxSamples = 128;
		const std::vector<float> disk{ Run(gbuffer2, tableSrv, reference) };
		const std::vector<float> high{ Run(gbuffer2, tableSrv, SeparableSettings(1)) };
		SubsurfaceBlurSettings lowFull{ SeparableSettings(0) };
		lowFull.halfResolution = false; // ここで比べるのは核(片側 5)。段 0 の半解像度は別のテスト
		const std::vector<float> low{ Run(gbuffer2, tableSrv, lowFull) };

		EXPECT_TRUE(SeparableSettings(1).separable);
		EXPECT_EQ(SeparableSettings(1).kernelTaps, kSubsurfaceKernelTapsHigh);
		EXPECT_EQ(SeparableSettings(0).kernelTaps, kSubsurfaceKernelTapsLow);

		// 行方向に一定(ノイズ無し): 中央の列帯で、行ごとの値が完全に同じ。
		for (const std::vector<float>* image : { &high, &low })
		{
			for (uint32_t x{ kSize / 2 - 8 }; x < kSize / 2 + 8; ++x)
			{
				const float first{ (*image)[(static_cast<size_t>(24) * kSize + x) * 4] };
				for (uint32_t y{ 24 }; y < 40; ++y)
				{
					ASSERT_EQ((*image)[(static_cast<size_t>(y) * kSize + x) * 4], first) << "列 " << x << " 行 " << y;
				}
			}
		}
		// 円盤(行で平均してノイズを落とす)と列ごとに比べる。核は区間の積分なので段差の近くで少しずれる。
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			float worstHigh{ 0.0f };
			float worstLow{ 0.0f };
			for (uint32_t x{ kSize / 2 - 10 }; x < kSize / 2 + 10; ++x)
			{
				double diskSum{ 0.0 };
				for (uint32_t y{ 24 }; y < 40; ++y)
				{
					diskSum += disk[(static_cast<size_t>(y) * kSize + x) * 4 + c];
				}
				const float diskMean{ static_cast<float>(diskSum / 16.0) };
				worstHigh = (std::max)(worstHigh, std::abs(high[(static_cast<size_t>(32) * kSize + x) * 4 + c] - diskMean));
				worstLow = (std::max)(worstLow, std::abs(low[(static_cast<size_t>(32) * kSize + x) * 4 + c] - diskMean));
			}
			// 値の幅は 0〜0.5(アルベド 0.5)。段差は離散核の最悪の入力なので、片側 8 は 6% 以内、片側 5 は 10% 以内。
			std::printf("separable vs disk: channel %u worst high=%.4f low=%.4f\n", c, worstHigh, worstLow);
			EXPECT_LT(worstHigh, 0.03f) << "チャネル " << c;
			EXPECT_LT(worstLow, 0.05f) << "チャネル " << c;
		}
		// 一様な照度は変わらない(重みの和 = 1): 境界から遠い明るい側はアルベドそのまま。
		EXPECT_NEAR(high[(static_cast<size_t>(32) * kSize + 2) * 4], kAlbedo, 1.0e-3f);
	}

	/** 分離型でも Scale 0 はぼかさない・別の枠は混ぜない(円盤と同じ規則)。核が無ければ円盤で描く。 */
	/**
	* 半解像度(段 0): ぼかしを半解像度で行い、全解像度でアルベドを掛けながらアップサンプルしても、段差の近くの値が
	* 全解像度の結果と近い(半解像度の代表 = 偶数画素なので、1 画素ぶんの位置ずれ = 段差の勾配 × 1 画素まで)。
	* 一様な側はアルベドそのまま。円盤と分離型の両方。段 0 は ResolveBlurSettings が半解像度にする。
	*/
	TEST_F(SubsurfaceScatteringPassTest, HalfResolutionStaysCloseToFullResolution)
	{
		const uint32_t tableSrv{ CreateProfileTable(MakeTable()) };
		const rhi::TextureHandle gbuffer2{ CreateGBuffer2(0, 0) };
		EXPECT_TRUE(SeparableSettings(0).halfResolution);
		EXPECT_FALSE(SeparableSettings(1).halfResolution);
		for (const bool separable : { false, true })
		{
			SubsurfaceBlurSettings full{ separable ? SeparableSettings(1) : DiskSettings() };
			full.maxSamples = separable ? full.maxSamples : 128u;
			SubsurfaceBlurSettings half{ full };
			half.halfResolution = true;
			const std::vector<float> fullImage{ Run(gbuffer2, tableSrv, full) };
			const std::vector<float> halfImage{ Run(gbuffer2, tableSrv, half) };
			float worst{ 0.0f };
			float steepest{ 0.0f };
			for (uint32_t x{ kSize / 2 - 10 }; x < kSize / 2 + 10; ++x)
			{
				double fullSum{ 0.0 };
				double halfSum{ 0.0 };
				double nextSum{ 0.0 };
				for (uint32_t y{ 24 }; y < 40; ++y)
				{
					fullSum += fullImage[(static_cast<size_t>(y) * kSize + x) * 4];
					halfSum += halfImage[(static_cast<size_t>(y) * kSize + x) * 4];
					nextSum += fullImage[(static_cast<size_t>(y) * kSize + x + 1) * 4];
				}
				worst = (std::max)(worst, static_cast<float>(std::abs(fullSum - halfSum) / 16.0));
				steepest = (std::max)(steepest, static_cast<float>(std::abs(fullSum - nextSum) / 16.0));
			}
			std::printf("half vs full (%s): worst %.4f, steepest gradient %.4f per pixel\n", separable ? "separable" : "disk", worst, steepest);
			EXPECT_LT(worst, steepest * 1.0f + 0.01f) << (separable ? "分離型" : "円盤");
			EXPECT_NEAR(halfImage[(static_cast<size_t>(32) * kSize + 2) * 4], kAlbedo, 2.0e-3f) << "一様な側";
			EXPECT_NEAR(halfImage[(static_cast<size_t>(32) * kSize + kSize - 3) * 4], 0.0f, 2.0e-3f) << "暗い側の遠く";
		}
	}

	TEST_F(SubsurfaceScatteringPassTest, SeparableKeepsTheSameRejectionRulesAndFallsBackWithoutKernels)
	{
		std::vector<SubsurfaceProfileGpu> table{ MakeTable() };
		table[7] = table[0];
		const uint32_t tableSrv{ CreateProfileTable(table) };

		const std::vector<float> zero{ Run(CreateGBuffer2(0, 255), tableSrv, SeparableSettings(1)) };
		std::vector<uint8_t> columns(kSize, 0);
		for (uint32_t x{ 0 }; x < kSize / 2; ++x) { columns[x] = 7; }
		const std::vector<float> split{ Run(CreateGBuffer2PerColumn(columns), tableSrv, SeparableSettings(1)) };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
				ASSERT_EQ(zero[i], x < kSize / 2 ? kAlbedo : 0.0f) << "Scale 0: 画素 (" << x << ", " << y << ")";
				if (x < kSize / 2)
				{
					ASSERT_NEAR(split[i], kAlbedo, 1.0e-3f) << "別の枠: 画素 (" << x << ", " << y << ")";
				}
				else
				{
					ASSERT_EQ(split[i], 0.0f) << "別の枠: 画素 (" << x << ", " << y << ")";
				}
			}
		}
		// 表なし(= 核なし)で分離型を頼んでも、円盤で描かれる(何も描かれない・壊れた核を読む、にならない)。
		const std::vector<float> withoutKernel{ Run(CreateGBuffer2(0, 0), rhi::InvalidBindlessIndex, SeparableSettings(1)) };
		EXPECT_EQ(MaxDifference(withoutKernel, Run(CreateGBuffer2(0, 0), rhi::InvalidBindlessIndex)), 0.0f);
	}

	/**
	* 適応サンプル(§8.2): サンプル数を半径に合わせて減らしても、にじみの量(行で平均)は上限のサンプル数で描いたときと近い。
	* 既定の肌は裾切りまでの半径 ≒ 13 画素。1 画素あたり 1 サンプルなら 13 個(上限 24 より少ない)。
	*/
	TEST_F(SubsurfaceScatteringPassTest, AdaptiveSampleCountKeepsTheBlurCloseToTheFullCount)
	{
		const uint32_t tableSrv{ CreateProfileTable(MakeTable()) };
		const rhi::TextureHandle gbuffer2{ CreateGBuffer2(0, 0) };
		const std::vector<float> full{ Run(gbuffer2, tableSrv) };
		SubsurfaceBlurSettings adaptive{ DiskSettings() };
		adaptive.samplesPerPixel = 1.0f;
		const std::vector<float> reduced{ Run(gbuffer2, tableSrv, adaptive) };

		EXPECT_GT(MaxDifference(full, reduced), 0.0f) << "サンプル数が変わっていない(適応が効いていない)";
		EXPECT_NEAR(Bleed(reduced, 0), Bleed(full, 0), Bleed(full, 0) * 0.15f);
		EXPECT_NEAR(ColumnMean(reduced, kSize / 2 - 4, kSize / 2), ColumnMean(full, kSize / 2 - 4, kSize / 2), 0.01f);
	}

	/** 品質段 → 方式と量(§8.8)。時間方向の蓄積が走らないビューは、段 2・3 でも分離型へ落とす。 */
	TEST(SubsurfaceBlurSettingsTest, QualityTiersSelectMethodAndCounts)
	{
		const auto resolve = [](const int32_t quality, const int32_t method, const bool temporal)
		{
			return SubsurfaceScatteringPass::ResolveBlurSettings(quality, method, 0, 2.0f, 1.0f, temporal);
		};
		EXPECT_TRUE(resolve(0, -1, true).separable);
		EXPECT_EQ(resolve(0, -1, true).kernelTaps, kSubsurfaceKernelTapsLow);
		EXPECT_EQ(resolve(0, -1, true).kernelBase, kSubsurfaceKernelBaseLow);
		EXPECT_EQ(resolve(0, -1, true).thicknessTaps, 1u);
		EXPECT_TRUE(resolve(1, -1, true).separable);
		EXPECT_EQ(resolve(1, -1, true).kernelTaps, kSubsurfaceKernelTapsHigh);
		EXPECT_EQ(resolve(1, -1, true).kernelBase, kSubsurfaceKernelBaseHigh);
		EXPECT_FALSE(resolve(2, -1, true).separable);
		EXPECT_EQ(resolve(2, -1, true).maxSamples, 24u);
		EXPECT_EQ(resolve(2, -1, true).thicknessTaps, 4u);
		EXPECT_FALSE(resolve(3, -1, true).separable);
		EXPECT_EQ(resolve(3, -1, true).maxSamples, 48u);
		EXPECT_EQ(resolve(3, -1, true).thicknessTaps, 9u);
		// 範囲外は丸める。
		EXPECT_EQ(resolve(99, -1, true).maxSamples, 48u);
		EXPECT_TRUE(resolve(-5, -1, true).separable);

		// 蓄積が走らない: 段に従う設定では分離型(片側 8)へ落ちる。方式を明示したらそれに従う。
		EXPECT_TRUE(resolve(2, -1, false).separable);
		EXPECT_EQ(resolve(2, -1, false).kernelTaps, kSubsurfaceKernelTapsHigh);
		EXPECT_TRUE(resolve(3, -1, false).separable);
		EXPECT_FALSE(resolve(2, 0, false).separable);
		EXPECT_FALSE(resolve(0, 0, true).separable);
		EXPECT_TRUE(resolve(3, 1, true).separable);

		// サンプル数の上書き。
		EXPECT_EQ(SubsurfaceScatteringPass::ResolveBlurSettings(2, -1, 64, 2.0f, 1.0f, true).maxSamples, 64u);
		EXPECT_EQ(SubsurfaceScatteringPass::ResolveBlurSettings(2, -1, 9999, 2.0f, 1.0f, true).maxSamples, 128u);
	}

	/**
	* 計測(SubsurfaceScattering.md §13): 2560×1440 で、画面の中央に顔ほどの楕円の肌(近接 = 画面の 21% / 中景 = 3.8%)を置き、
	* 円盤(適応サンプルあり・なし)と分離型(品質段 1〜3)の GPU 時間を出す。合否は付けない = opt-in。
	*   Zen-RendererTests.exe --gtest_also_run_disabled_tests --gtest_filter=SubsurfaceScatteringPassBench.DISABLED_Measurement
	*/
	TEST_F(SubsurfaceScatteringPassBench, DISABLED_Measurement)
	{
		constexpr uint32_t kWidth{ 2560 };
		constexpr uint32_t kHeight{ 1440 };
		const uint32_t tableSrv{ CreateProfileTable(MakeTable()) };
		RenderGraphProfiler profiler{ *_device };
		struct Scene final
		{
			const char* name;
			float radiusFraction; // 楕円の縦半径(画面の高さに対する割合)
			float viewZ;          // 顔の半径 0.12m がその大きさに見える視距離
		};
		// 1 画素の大きさ(m): 視距離 z・fov 60°・高さ 1440 で z × 2 tan 30° / 1440。
		for (const Scene scene : { Scene{ "close-up (face 80% of height, 0.5m)", 0.4f, 0.52f }, Scene{ "mid (face 34% of height, 1.2m)", 0.17f, 1.22f } })
		{
			// 肌の楕円の中で、左半分だけ光が当たる(拡散放射照度 1 / 0)。外は非肌(G-Buffer2 の a > 127)。
			// 形式は本番と同じ(拡散 RGBA16F・ベースカラー RGBA8・G-Buffer2 RGBA8・深度 R32F)。
			const auto toHalf = [](const float value) -> uint16_t
			{
				// 0 か 1 だけなので表引き(一般の変換は要らない)。
				return value >= 1.0f ? uint16_t{ 0x3C00 } : uint16_t{ 0 };
			};
			std::vector<uint16_t> diffuse(static_cast<size_t>(kWidth) * kHeight * 4, 0);
			std::vector<uint8_t> baseColor(static_cast<size_t>(kWidth) * kHeight * 4, static_cast<uint8_t>(kAlbedo * 255.0f));
			std::vector<float> depth(static_cast<size_t>(kWidth) * kHeight, kNear / scene.viewZ);
			std::vector<uint8_t> gbuffer2(static_cast<size_t>(kWidth) * kHeight * 4, 0);
			const float ry{ scene.radiusFraction * static_cast<float>(kHeight) };
			const float rx{ ry * 0.75f };
			uint32_t skinPixels{ 0 };
			for (uint32_t y{ 0 }; y < kHeight; ++y)
			{
				for (uint32_t x{ 0 }; x < kWidth; ++x)
				{
					const float dx{ (static_cast<float>(x) + 0.5f - static_cast<float>(kWidth) * 0.5f) / rx };
					const float dy{ (static_cast<float>(y) + 0.5f - static_cast<float>(kHeight) * 0.5f) / ry };
					const bool skin{ dx * dx + dy * dy <= 1.0f };
					const size_t i{ (static_cast<size_t>(y) * kWidth + x) * 4 };
					baseColor[i + 3] = skin ? 25 : 255;
					gbuffer2[i + 0] = 128;
					gbuffer2[i + 3] = skin ? 0 : 255;
					const float lit{ skin && dx < 0.0f ? 1.0f : 0.0f };
					diffuse[i + 0] = diffuse[i + 1] = diffuse[i + 2] = toHalf(lit);
					skinPixels += skin ? 1u : 0u;
				}
			}
			const rhi::TextureHandle diffuseTex{ CreateTexture(u8"SssBenchDiffuse", rhi::TextureFormat::R16G16B16A16_Float, diffuse.data(), 8, kWidth, kHeight) };
			const rhi::TextureHandle baseColorTex{ CreateTexture(u8"SssBenchBaseColor", rhi::TextureFormat::R8G8B8A8_Unorm, baseColor.data(), 4, kWidth, kHeight) };
			const rhi::TextureHandle depthTex{ CreateTexture(u8"SssBenchDepth", rhi::TextureFormat::R32_Float, depth.data(), 4, kWidth, kHeight) };
			const rhi::TextureHandle gbuffer2Tex{ CreateTexture(u8"SssBenchGBuffer2", rhi::TextureFormat::R8G8B8A8_Unorm, gbuffer2.data(), 4, kWidth, kHeight) };
			std::printf("[sss] %s: %ux%u, skin %.1f%% of the screen\n", scene.name, kWidth, kHeight,
				100.0 * static_cast<double>(skinPixels) / (static_cast<double>(kWidth) * kHeight));

			struct Variant final
			{
				const char* name;
				int32_t quality;
				int32_t method; // 0 = 円盤 / 1 = 分離型
				float samplesPerPixel;
			};
			constexpr Variant kVariants[]{
				{ "disk q0 half-res, 24 samples    ", 0, 0, 0.0f },
				{ "separable q0 half-res           ", 0, 1, 0.0f },
				{ "disk q2, 24 samples (no adaptive)", 2, 0, 0.0f },
				{ "disk q2, adaptive 2.0/px (default)", 2, 0, 2.0f },
				{ "disk q3                           ", 3, 0, 0.0f },
				{ "separable q1                      ", 1, 1, 0.0f },
				{ "separable q2                      ", 2, 1, 0.0f },
				{ "separable q3                      ", 3, 1, 0.0f },
			};
			for (const Variant& variant : kVariants)
			{
				const SubsurfaceBlurSettings settings{ SubsurfaceScatteringPass::ResolveBlurSettings(variant.quality, variant.method,
					/*samplesOverride*/ 0, variant.samplesPerPixel, /*followSurface*/ 1.0f, /*temporalAccumulation*/ true) };
				std::vector<double> samples{};
				for (uint32_t frame{ 0 }; frame < 20; ++frame)
				{
					const double ms{ RunTimed(profiler, kWidth, kHeight, diffuseTex, baseColorTex, gbuffer2Tex, depthTex, tableSrv, settings) };
					if (frame >= 8) // 回収は MaxFramesInFlight(3)遅れ: 前の変種のぶんを混ぜない
					{
						samples.push_back(ms);
					}
				}
				std::sort(samples.begin(), samples.end());
				std::printf("[sss]   %s: GPU %6.3f ms (min %.3f, max %.3f)  samples %u taps %u\n", variant.name,
					samples[samples.size() / 2], samples.front(), samples.back(), settings.maxSamples, settings.kernelTaps);
			}
		}
		std::printf("[sss] times are GPU timestamps of the Passes.SubsurfaceScattering* passes (D3D12 validation off)\n");
	}
}
