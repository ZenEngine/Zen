#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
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
#include <string>
#include <vector>

// ZenShaderCompiler 生成のパス定数ミラー。
#include <Passes/SkinTransmissionTest.CsSkinTerminatorQuery.g.h>

// 肌の透過が、明暗境界に溝(暗い線 + 影側の明るい帯)を作らないこと(Docs/Design/SubsurfaceScattering.md §8.12)。
// 半径 8cm の球(頭の大きさ)を横から照らし、球の表面の深度を入れたシャドウマップで、本番の厚み(太陽のカスケード
// SampleCascade = CPU の行列 / GPU フィットのバッファ、スポット ComputeSpotShadow)・表の拡散(AccumulateDirectLight)・
// 透過(SkinTransmission)を境界をまたいで評価する(Passes/SkinTransmissionTest.slang)。
namespace zen::test
{
	namespace
	{
		constexpr float kRadius{ 0.08f };        // 球の半径(m。中心は原点)
		constexpr float kHalfExtent{ 0.1f };     // シャドウマップが覆う y / z の半幅(m。スポットは球の中心の距離で)
		constexpr float kNormalBiasScale{ 1.5f }; // CSM の既定(CascadedShadowRenderer.h)
		// 平行光は +X へ進む(光源は −X 側)。clip = (y / 0.1, z / 0.1, (x + 0.2) / 0.4, 1): 光源に近いほど clip.z が小さい。
		// clip.z の勾配の長さ = 2.5 なので、厚み = clip.z の差 / 2.5 = x の差(m)。
		constexpr float kDepthOffset{ 0.2f };
		constexpr float kDepthRange{ 0.4f };
		// スポット: (−3, 0, 0) から +X を向く透視(標準 Z)。球の中心の距離で ±0.1m を覆う(cot = 30)。
		constexpr float kSpotDistance{ 3.0f };
		constexpr float kSpotCot{ kSpotDistance / kHalfExtent };
		constexpr float kSpotNear{ 0.1f };
		constexpr float kSpotFar{ 6.0f };

		enum class ShadowPath : uint32_t
		{
			CascadeMatrix = 0, // 太陽: CPU の行列
			CascadeFit = 1,    // 太陽: GPU フィットのバッファ(ShadowCascadeFit.slang のレイアウト)
			Spot = 2,          // スポット
		};

		struct SweepConfig final
		{
			ShadowPath path{ ShadowPath::CascadeMatrix };
			uint32_t taps{ 1 };
			uint32_t mapSize{ 256 };
			float redDiffusionDistance{ 0.003f };

			[[nodiscard]] std::string Name() const
			{
				const char* path_{ path == ShadowPath::Spot ? "spot" : (path == ShadowPath::CascadeFit ? "cascade-fit" : "cascade") };
				return std::string{ path_ } + " taps=" + std::to_string(taps) + " map=" + std::to_string(mapSize)
					+ " d=" + std::to_string(redDiffusionDistance);
			}
		};

		struct QueryResult final
		{
			float psiDegrees{ 0.0f };
			float thickness{ 0.0f };
			float transmission{ 0.0f }; // 透過(赤)
			float total{ 0.0f };        // 表の拡散 + 透過(赤)= SSS パスへ渡す拡散放射照度
		};

		[[nodiscard]] Matrix44f CascadeMatrix()
		{
			return Matrix44f::FromRows(
				Vector4f{ 0.0f, 1.0f / kHalfExtent, 0.0f, 0.0f },
				Vector4f{ 0.0f, 0.0f, 1.0f / kHalfExtent, 0.0f },
				Vector4f{ 1.0f / kDepthRange, 0.0f, 0.0f, kDepthOffset / kDepthRange },
				Vector4f{ 0.0f, 0.0f, 0.0f, 1.0f });
		}

		/** 標準 Z の透視: w = x + 3(光源からの視線距離)、z = f(w − n) / (w(f − n))。 */
		[[nodiscard]] Matrix44f SpotMatrix()
		{
			constexpr float a{ kSpotFar / (kSpotFar - kSpotNear) };
			return Matrix44f::FromRows(
				Vector4f{ 0.0f, kSpotCot, 0.0f, 0.0f },
				Vector4f{ 0.0f, 0.0f, kSpotCot, 0.0f },
				Vector4f{ a, 0.0f, 0.0f, a * (kSpotDistance - kSpotNear) },
				Vector4f{ 1.0f, 0.0f, 0.0f, kSpotDistance });
		}

		/** 受光点 p(球面上)から光源の向き u へ進んで球を出るまでの長さ(= 光が通る肉の厚み)。u が外向きなら 0。 */
		[[nodiscard]] float ChordLength(const float px, const float pz, const float ux, const float uz)
		{
			return (std::max)(-2.0f * (px * ux + pz * uz), 0.0f);
		}

		/** Burley の厚み方向の透過率 T(s) = ¼(e^{−s} + 3e^{−s/3})、s = 厚み / d。 */
		[[nodiscard]] float BurleyTransmittance(const float thickness, const float d)
		{
			const float s{ thickness / d };
			return 0.25f * (std::exp(-s) + 3.0f * std::exp(-s / 3.0f));
		}

		class SkinTransmissionTerminatorTest : public ::testing::Test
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
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.SkinTransmissionTest", "CsSkinTerminatorQuery");
				desc.debugName = u8"SkinTerminatorQueryPipeline";
				_pipeline = _psoCache->GetOrCreate(desc);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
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

			/** テクセル中心から光源側へ進む光線が最初に当たる球の表面の格納深度。当たらなければ 1(遮るもの無し)。 */
			[[nodiscard]] rhi::TextureHandle CreateSphereShadowMap(const ShadowPath path, const uint32_t size)
			{
				std::vector<float> depth(static_cast<size_t>(size) * size);
				for (uint32_t ty{ 0 }; ty < size; ++ty)
				{
					for (uint32_t tx{ 0 }; tx < size; ++tx)
					{
						// uv = ndc × (0.5, −0.5) + 0.5 の逆(テクセル中心)。
						const float ndcX{ ((static_cast<float>(tx) + 0.5f) / size - 0.5f) * 2.0f };
						const float ndcY{ -((static_cast<float>(ty) + 0.5f) / size - 0.5f) * 2.0f };
						float stored{ 1.0f };
						if (path == ShadowPath::Spot)
						{
							// 光線 = (−3, 0, 0) + t (1, ndcX / cot, ndcY / cot)。t = w(視線距離)。
							const float dy{ ndcX / kSpotCot };
							const float dz{ ndcY / kSpotCot };
							const float a{ 1.0f + dy * dy + dz * dz };
							const float b{ -2.0f * kSpotDistance };
							const float c{ kSpotDistance * kSpotDistance - kRadius * kRadius };
							const float discriminant{ b * b - 4.0f * a * c };
							if (discriminant > 0.0f)
							{
								const float w{ (-b - std::sqrt(discriminant)) / (2.0f * a) };
								stored = kSpotFar * (w - kSpotNear) / (w * (kSpotFar - kSpotNear));
							}
						}
						else
						{
							const float y{ ndcX * kHalfExtent };
							const float z{ ndcY * kHalfExtent };
							const float r2{ kRadius * kRadius - y * y - z * z };
							if (r2 > 0.0f)
							{
								stored = (-std::sqrt(r2) + kDepthOffset) / kDepthRange;
							}
						}
						depth[static_cast<size_t>(ty) * size + tx] = stored;
					}
				}
				rhi::TextureCreateDesc desc{};
				desc.width = size;
				desc.height = size;
				desc.format = rhi::TextureFormat::R32_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"SkinTerminatorShadowMap";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SkinTerminatorStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < size; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes, depth.data() + static_cast<size_t>(y) * size, size * sizeof(float));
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

			[[nodiscard]] rhi::BufferHandle Upload(const void* data, const size_t bytes)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"SkinTerminatorUpload" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"SkinTerminatorUploadStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			/** GPU フィットのバッファ(カスケード 0 だけ。+0..+48 = 行列の列 0..3、+64 = テクセルのワールド幅)。 */
			[[nodiscard]] rhi::BufferHandle CreateFitBuffer(const float texelWorld)
			{
				const Matrix44f m{ CascadeMatrix() };
				float fit[64]{};
				for (uint32_t column{ 0 }; column < 4; ++column)
				{
					const Vector4f c{ m.GetColumn(static_cast<int32_t>(column)) };
					fit[column * 4 + 0] = c.GetX();
					fit[column * 4 + 1] = c.GetY();
					fit[column * 4 + 2] = c.GetZ();
					fit[column * 4 + 3] = c.GetW();
				}
				fit[16] = texelWorld;
				return Upload(fit, sizeof(fit));
			}

			/**
			* 球の x-z 断面の大円上を ψ = 60°〜130°(0.25° 刻み)で評価する。受光点 = R(−cos ψ, 0, sin ψ)、法線 = その方向。
			* 光源への向きはほぼ (−1, 0, 0) なので N·L ≈ cos ψ(ψ < 90° が照らされる側、90° が明暗境界)。
			* カメラは +Z から境界を正面に見る(前方散乱のローブは 0 = 横からの光で頭を正面から見たのと同じ)。
			*/
			[[nodiscard]] std::vector<QueryResult> Sweep(const SweepConfig& config)
			{
				const float texelWorld{ 2.0f * kHalfExtent / static_cast<float>(config.mapSize) };
				const rhi::TextureHandle shadowMap{ CreateSphereShadowMap(config.path, config.mapSize) };
				const rhi::BufferHandle fitBuffer{ config.path == ShadowPath::CascadeFit ? CreateFitBuffer(texelWorld) : rhi::BufferHandle{} };

				std::vector<float> queries{};
				std::vector<float> psis{};
				for (uint32_t step{ 0 }; step <= 280; ++step)
				{
					const float psi{ 60.0f + 0.25f * static_cast<float>(step) };
					const float radians{ Math::DegreesToRadians(psi) };
					const float nx{ -std::cos(radians) };
					const float nz{ std::sin(radians) };
					queries.insert(queries.end(), { kRadius * nx, 0.0f, kRadius * nz, 0.0f, nx, 0.0f, nz, 0.0f });
					psis.push_back(psi);
				}
				const uint32_t queryCount{ static_cast<uint32_t>(psis.size()) };
				const rhi::BufferHandle queryBuffer{ Upload(queries.data(), queries.size() * sizeof(float)) };
				const uint64_t resultBytes{ static_cast<uint64_t>(queryCount) * 16 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = resultBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"SkinTerminatorReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle shadowHandle{ graph.ImportTexture(u8"SkinTerminatorShadowMap", shadowMap,
						_device->GetTextureDesc(shadowMap), rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					const auto importBuffer = [&](const char8_t* name, const rhi::BufferHandle buffer)
					{
						return graph.ImportBuffer(name, buffer, _device->GetBufferDesc(buffer),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					const RGBufferHandle queryHandle{ importBuffer(u8"SkinTerminatorQueries", queryBuffer) };
					const RGBufferHandle fitHandle{ fitBuffer.IsValid() ? importBuffer(u8"SkinTerminatorFit", fitBuffer) : RGBufferHandle{} };
					rhi::BufferDesc resultDesc{};
					resultDesc.sizeInBytes = resultBytes;
					resultDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
					resultDesc.memory = rhi::MemoryAccess::GpuOnly;
					const RGBufferHandle resultHandle{ graph.CreateBuffer(u8"SkinTerminatorResults", resultDesc) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SkinTerminatorReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = resultBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct QueryData
					{
						RGTextureSRV shadowMap{};
						RGBufferReadAccess queries{};
						RGBufferReadAccess fit{};
						RGBufferWriteAccess results{};
					};
					graph.AddComputePass<QueryData>(u8"SkinTerminatorQuery",
						[&](ComputePassBuilder& builder, QueryData& data)
						{
							data.shadowMap = builder.Read(graph.CreateSRV(shadowHandle), rhi::PipelineAccess::SrvCompute);
							data.queries = builder.Read(queryHandle, rhi::PipelineAccess::SrvCompute);
							if (fitHandle.IsValid())
							{
								data.fit = builder.Read(fitHandle, rhi::PipelineAccess::SrvCompute);
							}
							data.results = builder.Write(resultHandle, rhi::PipelineAccess::UavCompute);
						},
						[device = _device.get(), pipeline = _pipeline, queryCount, config, texelWorld, hasFit = fitHandle.IsValid()](
							const RenderGraphRegistry& registry, const QueryData& data, rhi::CommandContext& ctx)
						{
							generated::targets::windows_dx12::gSkinTransmissionTestCB constants{};
							const bool spot{ config.path == ShadowPath::Spot };
							constants.shadowMatrix = spot ? SpotMatrix() : CascadeMatrix();
							// 肌の色比(r.SSS.GreenRatio / BlueRatio の既定 0.35 / 0.2)。
							const float d{ config.redDiffusionDistance };
							constants.diffusionDistanceWs = Vector3f{ d, d * 0.35f, d * 0.2f };
							constants.shadowMapSrv = registry.GetSrvIndex(data.shadowMap);
							constants.lightDir = Vector3f{ -1.0f, 0.0f, 0.0f };
							constants.texelWorld = texelWorld;
							constants.viewDir = Vector3f{ 0.0f, 0.0f, 1.0f };
							constants.normalBiasScale = kNormalBiasScale;
							constants.lightPosition = Vector3f{ -kSpotDistance, 0.0f, 0.0f };
							constants.shadowInvResolution = 1.0f / static_cast<float>(config.mapSize);
							constants.queriesSrv = registry.GetSrvIndex(data.queries);
							constants.resultsUav = registry.GetUavIndex(data.results);
							constants.queryCount = queryCount;
							constants.mode = static_cast<uint32_t>(config.path);
							constants.thicknessTaps = config.taps;
							constants.fitSrv = hasFit ? registry.GetSrvIndex(data.fit) : rhi::InvalidBindlessIndex;
							constants.spotNormalOffset = texelWorld * kNormalBiasScale; // 球の中心の距離でのテクセル幅 × 1.5
							constants.spotNearZ = kSpotNear;
							constants.spotRadius = kSpotFar;
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((queryCount + 63) / 64, 1, 1);
						});
					struct CopyData
					{
						RGBufferReadAccess results{};
					};
					graph.AddComputePass<CopyData>(u8"SkinTerminatorReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.results = builder.Read(resultHandle, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, resultBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.results), 0, resultBytes);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();
				std::vector<float> raw(static_cast<size_t>(queryCount) * 4);
				std::memcpy(raw.data(), _device->GetMappedAddress(readback), resultBytes);
				_device->DestroyBuffer(readback);

				std::vector<QueryResult> results(queryCount);
				for (uint32_t i{ 0 }; i < queryCount; ++i)
				{
					results[i] = QueryResult{ psis[i], raw[i * 4 + 0], raw[i * 4 + 1], raw[i * 4 + 2] };
				}
				return results;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			rhi::PipelineHandle _pipeline{};
			std::vector<rhi::BufferHandle> _buffers{};
			std::vector<rhi::TextureHandle> _textures{};
		};

		/** タップが中心から届く最大距離(テクセル。SceneLighting.slang の ShadowThicknessTapReach と同じ)。 */
		[[nodiscard]] float TapReach(const uint32_t taps)
		{
			return taps >= 9 ? 1.5f * std::sqrt(2.0f) : (taps >= 4 ? 0.75f * std::sqrt(2.0f) : 0.0f);
		}
	}

	/**
	* 厚みは、影の比較用に外へ押した点ではなく、内側へ縮めた点の光線で読む(§8.12)。境界のすぐ影側でも、
	* 外へ押した点の光線は球の輪郭を外れて背景の深度を読み、厚み 0(= 透過率最大)と誤判定していた。
	* 影側の厚みは弦(光の向きに測った肉の長さ)より**薄くならない**(薄く測ると透過が光る帯になる)。厚い側の誤差は、
	* 読む位置の横ずれ(縮めた量 1.5 テクセル + タップの届く範囲 + 点読みの 0.5 テクセル)の間に光源側の表面の深度が変わる量まで。
	* 太陽のカスケード(CPU の行列 / GPU フィット)・スポット、タップ数 1 / 4 / 9、シャドウマップの解像度 256 / 128 で見る。
	*/
	TEST_F(SkinTransmissionTerminatorTest, ShadowSideThicknessIsNeverThinnerThanTheChord)
	{
		const SweepConfig configs[]{
			{ ShadowPath::CascadeMatrix, 1, 256 },
			{ ShadowPath::CascadeMatrix, 4, 256 },
			{ ShadowPath::CascadeMatrix, 9, 256 },
			{ ShadowPath::CascadeMatrix, 1, 128 },
			{ ShadowPath::CascadeFit, 1, 256 },
			{ ShadowPath::CascadeFit, 9, 128 },
			{ ShadowPath::Spot, 1, 256 },
			{ ShadowPath::Spot, 9, 128 },
		};
		for (const SweepConfig& config : configs)
		{
			SCOPED_TRACE(config.Name());
			const float texelWorld{ 2.0f * kHalfExtent / static_cast<float>(config.mapSize) };
			const std::vector<QueryResult> results{ Sweep(config) };
			uint32_t checked{ 0 };
			for (const QueryResult& r : results)
			{
				if (r.psiDegrees < 90.5f)
				{
					continue;
				}
				const float radians{ Math::DegreesToRadians(r.psiDegrees) };
				const float px{ -kRadius * std::cos(radians) };
				const float pz{ kRadius * std::sin(radians) };
				float ux{ -1.0f };
				float uz{ 0.0f };
				if (config.path == ShadowPath::Spot)
				{
					const float lx{ -kSpotDistance - px };
					const float lz{ -pz };
					const float length{ std::sqrt(lx * lx + lz * lz) };
					ux = lx / length;
					uz = lz / length;
				}
				const float chord{ ChordLength(px, pz, ux, uz) };
				if (chord <= 0.0f)
				{
					continue; // スポットの光線の広がりで、境界がわずかにずれる
				}
				const float shift{ (kNormalBiasScale + TapReach(config.taps) + 0.5f) * texelWorld };
				const float shiftedZ{ (std::max)(pz - shift, 0.0f) };
				// 光源側の表面 x = −√(R² − z²) が、z を shift だけ内側へ読むと深くなる量。
				const float slopeError{ std::sqrt(kRadius * kRadius - shiftedZ * shiftedZ) - std::sqrt((std::max)(kRadius * kRadius - pz * pz, 0.0f)) };
				EXPECT_GE(r.thickness, chord * 0.98f - 1.0e-4f) << "ψ = " << r.psiDegrees << "°: 弦より薄い(背景や輪郭の外の深度を読んでいる)";
				EXPECT_LE(r.thickness, chord + slopeError + 2.0e-3f) << "ψ = " << r.psiDegrees << "°";
				++checked;
			}
			EXPECT_GT(checked, 100u);
		}
	}

	/**
	* 明暗境界をまたいで、拡散放射照度(表の拡散 + 透過)に谷が無い(§8.12)。谷 = ある点が、それより照らされる側の点と
	* 影側の点の両方より 10% 以上暗い。以前は境界で表の N·L も透過の −N·L も 0 になり、影側に厚み 0 の帯で透過が
	* π 倍の強さで出て、境界が溝に見えていた。拡散距離は既定の 0.3cm と、広い 1.2cm の両方、タップ数は 1 と既定の 4 で見る。
	*/
	TEST_F(SkinTransmissionTerminatorTest, DiffuseIrradianceHasNoValleyAcrossTheTerminator)
	{
		const SweepConfig configs[]{
			{ ShadowPath::CascadeMatrix, 1, 256, 0.003f },
			{ ShadowPath::CascadeMatrix, 1, 256, 0.012f },
			{ ShadowPath::CascadeMatrix, 4, 256, 0.003f },
		};
		for (const SweepConfig& config : configs)
		{
			SCOPED_TRACE(config.Name());
			const std::vector<QueryResult> results{ Sweep(config) };
			ASSERT_GT(results.size(), 10u);
			for (size_t i{ 0 }; i < results.size(); i += 8)
			{
				std::printf("%s psi=%6.2f thickness=%.5f transmission=%.5f total=%.5f\n", config.Name().c_str(),
					results[i].psiDegrees, results[i].thickness, results[i].transmission, results[i].total);
			}
			// 前提: 照らされる側(ψ = 60°)は明るく、深い影側(ψ = 130°)は暗い。
			EXPECT_GT(results.front().total, 0.1f);
			EXPECT_LT(results.back().total, results.front().total * 0.1f);

			// 各点について、それより照らされる側の最大と影側の最大の小さい方より 10% 以上暗ければ谷。
			std::vector<float> maxBefore(results.size());
			std::vector<float> maxAfter(results.size());
			float running{ 0.0f };
			for (size_t i{ 0 }; i < results.size(); ++i)
			{
				maxBefore[i] = running;
				running = (std::max)(running, results[i].total);
			}
			running = 0.0f;
			for (size_t i{ results.size() }; i-- > 0;)
			{
				maxAfter[i] = running;
				running = (std::max)(running, results[i].total);
			}
			float worstPsi{ 0.0f };
			float worstRatio{ 1.0f };
			for (size_t i{ 1 }; i + 1 < results.size(); ++i)
			{
				const float rim{ (std::min)(maxBefore[i], maxAfter[i]) };
				if (rim > 1.0e-4f)
				{
					const float ratio{ results[i].total / rim };
					if (ratio < worstRatio)
					{
						worstRatio = ratio;
						worstPsi = results[i].psiDegrees;
					}
				}
			}
			EXPECT_GT(worstRatio, 0.9f) << "ψ = " << worstPsi << "° に谷(両側より暗い。境界が溝に見える)";
		}
	}

	/**
	* 透過の正規化と境界の照度(§8.12): 透過して出る光は拡散(1/π)。境界(N·L = 0)では照度項が 0 にならず、
	* Jimenez et al. 2010 の式 (10)(0.3 + dot(−N, L))の 0.3 から始まる。前方散乱のローブはこの視線では 0。
	* 透過 = T(厚み) × ½(0.3 + dot(−N, L)) / π を、測った厚みで閉じた式と比べる。
	*/
	TEST_F(SkinTransmissionTerminatorTest, TransmissionIsLambertNormalizedAndStartsBeforeTheTerminator)
	{
		constexpr float kD{ 0.012f };
		const std::vector<QueryResult> results{ Sweep(SweepConfig{ ShadowPath::CascadeMatrix, 1, 256, kD }) };
		uint32_t checked{ 0 };
		for (const QueryResult& r : results)
		{
			const float backIrradiance{ (std::max)(0.3f - std::cos(Math::DegreesToRadians(r.psiDegrees)), 0.0f) };
			const float expected{ BurleyTransmittance(r.thickness, kD) * 0.5f * backIrradiance / Math::Pi };
			EXPECT_NEAR(r.transmission, expected, 1.0e-3f * (1.0f + expected) + expected * 0.01f) << "ψ = " << r.psiDegrees << "°";
			++checked;
		}
		EXPECT_GT(checked, 200u);
		// 境界の手前(N·L = 0.2 = ψ ≈ 78.5°)でもう透過が始まっている。
		for (const QueryResult& r : results)
		{
			if (std::abs(r.psiDegrees - 78.5f) < 0.2f)
			{
				EXPECT_GT(r.transmission, 0.0f) << "境界の手前で透過が始まっていない";
			}
		}
	}
}
