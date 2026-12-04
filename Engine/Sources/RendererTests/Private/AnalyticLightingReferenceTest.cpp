#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector4.h>
#include <ZnCore/Strings/String.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h>
#include <Passes/EnvBrdfLut.CsEnvBrdfLut.g.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// ライティングの**解析リファレンス**検証。
//
// BRDF 単体の数値テスト(ShadingTests)が見るのは Brdf.slang の中だけで、G-Buffer の符号化・
// SH の格納規約・LUT・ライトの単位といった「結線」はそこを素通りする。ここはその外側を、
// 答えが閉じた形で分かる入力だけを使って押さえる。外部レンダラーとの比較と違い、一致すべき値が
// 理論から出るので「別実装と揃っているか」ではなく「正しいか」を言える。
//
// 1) ホワイトファーネス: 全方向から一様放射輝度 L、アルベド 1、遮蔽も光源もなし。出力は L ちょうど。
//    通る経路 = G-Buffer 復号 → oct 法線 → SH 放射照度 → プリフィルタ鏡面 → EnvBRDF LUT →
//    エネルギー分割。どこか 1 つでも係数がずれれば L から外れる。粗さと法線を画面全体に振ってあるので、
//    特定の粗さ・向きでだけ崩れる不具合も拾う。
// 2) ランバートの余弦則: 環境光なし・平行光源 1 灯。アルベド A と 0 の差分は
//    A × NoL / π × (色 × 強度) ちょうど(metallic 0 なら f0 = 0.04 固定で、鏡面はアルベドに依存しない)。
//    ライトの単位・法線の復号・余弦の取り方を、鏡面から切り離して見る。
//
// どちらも「絵が同じか」ではなく「数値が理論値か」を見るので、露出やトーンマップの影響を受けない。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 64 };
		constexpr float kNear{ 0.1f };
		constexpr float kPi{ 3.14159265358979f };
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
		using LightingConstants = generated::targets::windows_dx12::gLightingConstantsCB;

		[[nodiscard]] uint16_t FloatToHalf(float value)
		{
			union { float f; uint32_t u; } bits{ value };
			const uint32_t sign{ (bits.u >> 16) & 0x8000 };
			const int32_t exponent{ static_cast<int32_t>((bits.u >> 23) & 0xFF) - 127 + 15 };
			const uint32_t mantissa{ (bits.u >> 13) & 0x3FF };
			if (exponent <= 0) { return static_cast<uint16_t>(sign); }
			if (exponent >= 31) { return static_cast<uint16_t>(sign | 0x7BFF); }
			return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | mantissa);
		}

		[[nodiscard]] float HalfToFloat(uint16_t h)
		{
			const uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1F) };
			const uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FF) };
			const float sign{ (h & 0x8000) != 0 ? -1.0f : 1.0f };
			if (exponent == 0)
			{
				return sign * std::ldexp(static_cast<float>(mantissa) / 1024.0f, -14);
			}
			return sign * std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, static_cast<int>(exponent) - 15);
		}

		/** oct 符号化(ZnShaders.Core.Normal の OctEncode と同一。[0,1] 域へ remap する規約)。 */
		void OctEncode(float x, float y, float z, float& outU, float& outV)
		{
			const float sum{ std::abs(x) + std::abs(y) + std::abs(z) };
			float ex{ x / sum };
			float ey{ y / sum };
			if (z < 0.0f)
			{
				const float sx{ ex >= 0.0f ? 1.0f : -1.0f };
				const float sy{ ey >= 0.0f ? 1.0f : -1.0f };
				const float ax{ std::abs(ex) };
				ex = (1.0f - std::abs(ey)) * sx;
				ey = (1.0f - ax) * sy;
			}
			outU = ex * 0.5f + 0.5f;
			outV = ey * 0.5f + 0.5f;
		}

		/** テスト画素の法線。画面 y で天頂角、x で方位角を振る(向き依存の崩れを拾うため)。 */
		void PixelNormal(uint32_t px, uint32_t py, float& nx, float& ny, float& nz)
		{
			const float theta{ (static_cast<float>(py) + 0.5f) / kSize * 1.2f + 0.1f };
			const float phi{ (static_cast<float>(px) + 0.5f) / kSize * 6.0f };
			nx = std::sin(theta) * std::cos(phi);
			ny = std::cos(theta);
			nz = std::sin(theta) * std::sin(phi);
			const float length{ std::sqrt(nx * nx + ny * ny + nz * nz) };
			nx /= length; ny /= length; nz /= length;
		}

		/** oct 復号(ZnShaders.Core.Normal の OctDecode と同一)。 */
		void OctDecode(float u, float v, float& nx, float& ny, float& nz)
		{
			float fx{ u * 2.0f - 1.0f };
			float fy{ v * 2.0f - 1.0f };
			float z{ 1.0f - std::abs(fx) - std::abs(fy) };
			const float t{ z < 0.0f ? -z : 0.0f };
			fx += fx >= 0.0f ? -t : t;
			fy += fy >= 0.0f ? -t : t;
			const float length{ std::sqrt(fx * fx + fy * fy + z * z) };
			nx = fx / length; ny = fy / length; nz = z / length;
		}

		/**
		* G-Buffer を往復した後の法線(oct 符号化 → RG16F → oct 復号)。
		* シェーダが実際に見るのはこれなので、解析解もこの法線で立てる。理想法線で立てると、
		* 格納精度の誤差がシェーディングの誤差として現れてしまい、何を測っているのか分からなくなる。
		* 符号化そのものの精度は別に(理想法線との差として)確かめる。
		*/
		void QuantizedPixelNormal(uint32_t px, uint32_t py, float& nx, float& ny, float& nz)
		{
			float ix, iy, iz;
			PixelNormal(px, py, ix, iy, iz);
			float ou, ov;
			OctEncode(ix, iy, iz, ou, ov);
			OctDecode(HalfToFloat(FloatToHalf(ou)), HalfToFloat(FloatToHalf(ov)), nx, ny, nz);
		}

		/** 画面 x に沿った知覚粗さ。粗さ依存の崩れを 1 枚で走査する。 */
		[[nodiscard]] float PixelRoughness(uint32_t px)
		{
			return 0.05f + 0.94f * (static_cast<float>(px) + 0.5f) / kSize;
		}

		/**
		* 全リソース添字を「無効」で埋めたライティング定数。
		* 生成ミラーは既定初期化子を持たず、ゼロ初期化は**有効な bindless 添字 0** になってしまう。
		* 使う添字だけを呼び出し側が上書きする。
		*/
		[[nodiscard]] LightingConstants MakeUnboundLightingConstants()
		{
			LightingConstants constants{};
			constexpr uint32_t kInvalid{ rhi::InvalidBindlessIndex };
			constants.baseColorIndex = kInvalid;
			constants.normalIndex = kInvalid;
			constants.rmIndex = kInvalid;
			constants.depthIndex = kInvalid;
			constants.ssaoIndex = kInvalid;
			constants.gbufferEmissiveIndex = kInvalid;
			constants.directionalLightBufferIndex = kInvalid;
			constants.pointLightBufferIndex = kInvalid;
			constants.spotLightBufferIndex = kInvalid;
			constants.skyIrradianceShIndex = kInvalid;
			constants.prefilteredEnvIndex = kInvalid;
			constants.envBrdfLutIndex = kInvalid;
			constants.reflectionProbeBufferIndex = kInvalid;
			constants.clusterProbeCountIndex = kInvalid;
			constants.clusterProbeIndicesIndex = kInvalid;
			constants.ssrReflectionIndex = kInvalid;
			constants.clusterLightCountIndex = kInvalid;
			constants.clusterLightIndicesIndex = kInvalid;
			constants.shadowFitSrv = kInvalid;
			constants.cloudShadowMapIndex = kInvalid;
			constants.probeIndexGridIndex = kInvalid;
			constants.probeBrickMetaIndex = kInvalid;
			constants.probePoolIndex = kInvalid;
			constants.sssDiffuseUavIndex = kInvalid;
			constants.sssProfileBufferIndex = kInvalid; // プロファイルの表なし = パス定数の既定
			constants.waterApLutIndex = kInvalid;
			constants.waterHzbIndex = kInvalid;
			for (uint32_t i{ 0 }; i < 4; ++i)
			{
				constants.shadowMapIndices[i] = kInvalid;
				constants.spotShadowMapIndices[i] = kInvalid;
				constants.pointShadowMapIndices[0][i] = kInvalid;
				constants.pointShadowMapIndices[1][i] = kInvalid;
			}
			// 影は無し(shadowCascadeCount = 0 で ComputeSunShadow は 1 を返す)。距離計算のゼロ割回避に
			// near だけ実値を入れる。
			constants.shadowCascadeCount = 0;
			constants.shadowNearPlane = kNear;
			constants.sunTransmittance = Vector3f{ 1.0f, 1.0f, 1.0f };
			return constants;
		}

		class AnalyticLightingTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{
					.validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);

				// LightingNode と同一構成の PSO(深度テスト無し・単一 RGBA16F ターゲット)。
				rhi::GraphicsPipelineDesc desc{};
				desc.vertexShader = _shaders->GetBytecode("Passes.DeferredLighting", "VsDeferredLighting");
				desc.pixelShader = _shaders->GetBytecode("Passes.DeferredLighting", "PsDeferredLighting");
				desc.topology = rhi::PrimitiveTopology::TriangleList;
				desc.raster.cullMode = rhi::CullMode::None;
				desc.depthStencil.depthTestEnable = false;
				desc.depthStencil.depthWriteEnable = false;
				desc.numColorTargets = 1;
				desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
				desc.depthFormat = rhi::TextureFormat::Undefined;
				desc.debugName = u8"AnalyticLightingPipeline";
				_lightingPipeline = _psoCache->GetOrCreate(desc);
				// 同じ G-Buffer を半透明の forward(ForwardSurfaceRadiance)で照らすテスト用 PS(LitTranslucency.md §3)。
				desc.pixelShader = _shaders->GetBytecode("Passes.DeferredLighting", "PsForwardSurfaceFromGBufferTest");
				desc.debugName = u8"AnalyticForwardSurfacePipeline";
				_forwardSurfacePipeline = _psoCache->GetOrCreate(desc);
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

			/** kSize² のテクスチャを CPU データからアップロードして SrvPixel 状態にする。 */
			[[nodiscard]] rhi::TextureHandle CreateFilled2D(rhi::TextureFormat format, const char8_t* name,
				const void* texels, uint32_t bytesPerPixel)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"AnalyticStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						static_cast<const uint8_t*>(texels) + static_cast<size_t>(y) * kSize * bytesPerPixel,
						static_cast<size_t>(kSize) * bytesPerPixel);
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

			/**
			* 全テクセルが同一放射輝度のキューブマップ(= 一様な環境)。ミップは 1 枚。
			* 消費側は roughness × (mipCount - 1) で引くので、prefilteredMipCount = 1 を渡せば常に mip0。
			*/
			[[nodiscard]] uint32_t CreateUniformCubeSrv(float radiance)
			{
				constexpr uint32_t kFace{ 4 };
				rhi::TextureCreateDesc desc{};
				desc.width = kFace;
				desc.height = kFace;
				desc.depthOrArraySize = 6;
				desc.format = rhi::TextureFormat::R16G16B16A16_Float;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"AnalyticUniformCube";
				const rhi::TextureHandle cube{ _device->CreateTexture(desc) };
				_textures.push_back(cube);

				std::vector<uint16_t> face(static_cast<size_t>(kFace) * kFace * 4);
				for (size_t i{ 0 }; i < static_cast<size_t>(kFace) * kFace; ++i)
				{
					face[i * 4 + 0] = FloatToHalf(radiance);
					face[i * 4 + 1] = FloatToHalf(radiance);
					face[i * 4 + 2] = FloatToHalf(radiance);
					face[i * 4 + 3] = FloatToHalf(1.0f);
				}

				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = cube,
					.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				std::vector<rhi::BufferHandle> stagings{};
				for (uint32_t slice{ 0 }; slice < 6; ++slice)
				{
					// レイアウトは**ミップ**引数(スライスではない)。1 ミップなので常に 0。
					const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(cube, 0) };
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
						.debugName = u8"AnalyticCubeStaging" }) };
					uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
					for (uint32_t y{ 0 }; y < kFace; ++y)
					{
						std::memcpy(mapped + y * layout.rowPitchInBytes,
							reinterpret_cast<const uint8_t*>(face.data()) + static_cast<size_t>(y) * kFace * 8,
							static_cast<size_t>(kFace) * 8);
					}
					context->CopyBufferToTexture(cube, 0, slice, staging, 0);
					stagings.push_back(staging);
				}
				context->TextureLayoutBarrier({ .texture = cube,
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				for (const rhi::BufferHandle staging : stagings) { _device->DestroyBuffer(staging); }

				const rhi::TextureViewDesc cubeView{ .dimension = rhi::TextureViewDimension::TextureCube };
				return _device->GetSrvIndex(cube, cubeView);
			}

			/**
			* 一様放射輝度 L の環境に対応する SH9 放射照度バッファ。
			* 格納規約(SkyLightCapture.CsSkyIrradianceSh)は cosine 畳み込みと 1/π を焼き込み済みで、
			* 消費側は Σ sh[i]·Y_i(N) をそのまま拡散に使う。一様環境では L0 だけが残り、
			* Y_0 = 0.282095 なので sh[0] = L / Y_0。ここを取り違えると拡散だけが定数倍ずれる。
			*/
			[[nodiscard]] uint32_t CreateUniformIrradianceShSrv(float radiance)
			{
				constexpr float kY0{ 0.282095f };
				float coefficients[9 * 4]{};
				coefficients[0] = radiance / kY0;
				coefficients[1] = radiance / kY0;
				coefficients[2] = radiance / kY0;
				return CreateRawBufferSrv(coefficients, sizeof(coefficients), u8"AnalyticIrradianceSh");
			}

			/**
			* 出荷の LUT 生成 CS(Passes.EnvBrdfLut)をその場で 1 回焼いて SRV 添字を返す。
			* SkyLightFeature を経由しないのは、ここで見たいのが分割の閉じ方でありキャプチャ手順では
			* ないため。焼く実体は同じシェーダ・同じ解像度なので LUT 生成の退行もここに出る。
			*/
			[[nodiscard]] uint32_t BakeEnvBrdfLut()
			{
				rhi::TextureCreateDesc desc{};
				desc.width = SkyLightFeature::kEnvBrdfLutWidth;
				desc.height = SkyLightFeature::kEnvBrdfLutHeight;
				desc.format = rhi::TextureFormat::R16G16_Float;
				desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				desc.debugName = u8"AnalyticEnvBrdfLut";
				const rhi::TextureHandle lut{ _device->CreateTexture(desc) };
				_textures.push_back(lut);

				rhi::ComputePipelineDesc pipelineDesc{};
				pipelineDesc.computeShader = _shaders->GetBytecode("Passes.EnvBrdfLut", "CsEnvBrdfLut");
				pipelineDesc.debugName = u8"AnalyticEnvBrdfLutPipeline";
				const rhi::PipelineHandle pipeline{ _psoCache->GetOrCreate(pipelineDesc) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle lutHandle{ graph.ImportTexture(u8"AnalyticEnvBrdfLut", lut,
						_device->GetTextureDesc(lut), rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvPixel) };
					struct LutPassData
					{
						RGTextureUAV output{};
					};
					graph.AddComputePass<LutPassData>(u8"AnalyticEnvBrdfLut",
						[&](ComputePassBuilder& builder, LutPassData& data)
						{
							data.output = builder.Write(graph.CreateUAV(lutHandle));
							builder.SideEffect(); // グラフ内で消費されない永続 LUT = カリングさせない
						},
						[device = _device.get(), pipeline](
							const RenderGraphRegistry& registry, const LutPassData& data, rhi::CommandContext& ctx)
						{
							generated::targets::windows_dx12::gEnvBrdfConstantsCB constants{};
							constants.outputUavIndex = registry.GetUavIndex(data.output);
							constants.lutWidth = SkyLightFeature::kEnvBrdfLutWidth;
							constants.lutHeight = SkyLightFeature::kEnvBrdfLutHeight;
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((SkyLightFeature::kEnvBrdfLutWidth + 7) / 8,
								(SkyLightFeature::kEnvBrdfLutHeight + 7) / 8, 1);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();
				return _device->GetSrvIndex(lut);
			}

			/** 生バイト列を GPU バッファへ上げて bindless SRV 添字を返す。 */
			[[nodiscard]] uint32_t CreateRawBufferSrv(const void* data, size_t bytes, const char8_t* name)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = name }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"AnalyticBufferStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvPixel);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return _device->GetSrvIndex(buffer);
			}

			/**
			* G-Buffer 一式を合成する。alpha = 1.0 は標準シェーディングモデル
			* (Subsurface.slang の符号化で 0.75 以下が肌、[0.5, 0.75] が植生)。
			*/
			void BuildGBuffer(float albedo, float metallic, float shadingModelAlpha = 1.0f,
				uint8_t gbuffer2B = 0, uint8_t gbuffer2A = 0)
			{
				std::vector<uint16_t> baseColorData(static_cast<size_t>(kSize) * kSize * 4);
				std::vector<uint16_t> normalData(static_cast<size_t>(kSize) * kSize * 2);
				std::vector<uint8_t> rmData(static_cast<size_t>(kSize) * kSize * 4, 0);
				std::vector<float> depthData(static_cast<size_t>(kSize) * kSize);

				for (uint32_t py{ 0 }; py < kSize; ++py)
				{
					for (uint32_t px{ 0 }; px < kSize; ++px)
					{
						const size_t index{ static_cast<size_t>(py) * kSize + px };
						baseColorData[index * 4 + 0] = FloatToHalf(albedo);
						baseColorData[index * 4 + 1] = FloatToHalf(albedo);
						baseColorData[index * 4 + 2] = FloatToHalf(albedo);
						baseColorData[index * 4 + 3] = FloatToHalf(shadingModelAlpha); // 既定 1.0 = 標準シェーディングモデル

						float nx, ny, nz;
						PixelNormal(px, py, nx, ny, nz);
						float ou, ov;
						OctEncode(nx, ny, nz, ou, ov);
						normalData[index * 2 + 0] = FloatToHalf(ou);
						normalData[index * 2 + 1] = FloatToHalf(ov);

						rmData[index * 4 + 0] = static_cast<uint8_t>(PixelRoughness(px) * 255.0f + 0.5f);
						rmData[index * 4 + 1] = static_cast<uint8_t>(metallic * 255.0f + 0.5f);
						// b / a: クリアコートの量/粗さ、肌ではプロファイルの枠番号 / 1 − Subsurface Scale。
						rmData[index * 4 + 2] = gbuffer2B;
						rmData[index * 4 + 3] = gbuffer2A;

						// reverse-Z 無限遠: depth = near / viewZ。0 は「ジオメトリ無し」で早期 return される。
						depthData[index] = kNear / 5.0f;
					}
				}

				_baseColor = CreateFilled2D(rhi::TextureFormat::R16G16B16A16_Float, u8"AnalyticBaseColor",
					baseColorData.data(), 8);
				_normal = CreateFilled2D(rhi::TextureFormat::R16G16_Float, u8"AnalyticNormal",
					normalData.data(), 4);
				_rm = CreateFilled2D(rhi::TextureFormat::R8G8B8A8_Unorm, u8"AnalyticRm", rmData.data(), 4);
				_depth = CreateFilled2D(rhi::TextureFormat::R32_Float, u8"AnalyticDepth", depthData.data(), 4);
			}

			/** G-Buffer3(RGBA16F: rgb = エミッシブ / a = マテリアル AO)を全画素同じ値で作る(以後の RenderLighting が読む)。 */
			void SetGBufferEmissive(float r, float g, float b, float ao)
			{
				std::vector<uint16_t> data(static_cast<size_t>(kSize) * kSize * 4);
				for (size_t i{ 0 }; i < static_cast<size_t>(kSize) * kSize; ++i)
				{
					data[i * 4 + 0] = FloatToHalf(r);
					data[i * 4 + 1] = FloatToHalf(g);
					data[i * 4 + 2] = FloatToHalf(b);
					data[i * 4 + 3] = FloatToHalf(ao);
				}
				_emissive = CreateFilled2D(rhi::TextureFormat::R16G16B16A16_Float, u8"AnalyticEmissive", data.data(), 8);
			}

			/** SSAO の AO term(R8_Uint、可視率 × 255)を全画素同じ値で作る(以後の RenderLighting が読む)。 */
			void SetSsao(uint8_t visibility)
			{
				std::vector<uint8_t> data(static_cast<size_t>(kSize) * kSize, visibility);
				_ssao = CreateFilled2D(rhi::TextureFormat::R8_Uint, u8"AnalyticSsao", data.data(), 1);
			}

			/**
			* 肌の拡散の分離を有効にする(本番の r.SSS 有効時と同じ: ライティング PS が肌画素の拡散放射照度を UAV へ書く)。
			* 有効な間、RenderLighting は UAV の中身を _sssDiffusePixels へ読み戻す。肌画素の判定はこの分離が前提。
			*/
			void SetSubsurfaceSplit(const bool enabled) { _sssSplit = enabled; }

			void ClearOptionalInputs()
			{
				_emissive = rhi::TextureHandle{};
				_ssao = rhi::TextureHandle{};
			}

			/** ライティング PS を 1 回走らせて RGBA16F を CPU へ読み戻す(先頭 3 成分のみ使う)。 */
			[[nodiscard]] std::vector<float> RenderLighting(LightingConstants constants, const bool forwardSurface = false)
			{
				const rhi::PipelineHandle lightingPipeline{ forwardSurface ? _forwardSurfacePipeline : _lightingPipeline };
				constexpr uint32_t kRowPitch{ kSize * 8 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({
					.sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"AnalyticReadback" }) };
				const bool sssSplit{ _sssSplit };
				const rhi::BufferHandle sssReadback{ sssSplit ? _device->CreateBuffer({
					.sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"AnalyticSssReadback" }) : rhi::BufferHandle{} };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const auto importInput = [&](const char8_t* name, rhi::TextureHandle texture) -> RGTextureHandle
					{
						return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
							rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel);
					};
					const RGTextureHandle baseColor{ importInput(u8"AnalyticBaseColor", _baseColor) };
					const RGTextureHandle normal{ importInput(u8"AnalyticNormal", _normal) };
					const RGTextureHandle rm{ importInput(u8"AnalyticRm", _rm) };
					const RGTextureHandle depth{ importInput(u8"AnalyticDepth", _depth) };
					// 任意入力(無効 = 定数の無効値のまま = エミッシブ 0・AO 1 / SSAO なし)。
					const RGTextureHandle emissive{ _emissive.IsValid() ? importInput(u8"AnalyticEmissive", _emissive) : RGTextureHandle{} };
					const RGTextureHandle ssao{ _ssao.IsValid() ? importInput(u8"AnalyticSsao", _ssao) : RGTextureHandle{} };

					rhi::TextureDesc colorDesc{};
					colorDesc.width = kSize;
					colorDesc.height = kSize;
					colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
					colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
					const RGTextureHandle color{ graph.CreateTexture(u8"AnalyticLit", colorDesc) };
					RGTextureHandle sssDiffuse{};
					if (sssSplit)
					{
						rhi::TextureDesc sssDesc{};
						sssDesc.width = kSize;
						sssDesc.height = kSize;
						sssDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
						sssDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
						sssDiffuse = graph.CreateTexture(u8"AnalyticSssDiffuse", sssDesc);
					}

					// PerView(b1)。ワールド座標復元とカメラ位置に使う。解析入力は位置に依存しないが、
					// シェーダは常に復元するので恒等でない実行列を渡しておく。
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, kNear) };
					view.SetViewTransforms(Matrix44f::Identity, viewToClip);
					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.cameraWorldPos = Vector3f{ 0.0f, 0.0f, 0.0f };
					const rhi::TransientAllocation viewConstants{
						_device->AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));

					struct LightingPassData
					{
						RGTextureSRV baseColor{};
						RGTextureSRV normal{};
						RGTextureSRV rm{};
						RGTextureSRV depth{};
						RGTextureSRV emissive{};
						RGTextureSRV ssao{};
						RGTextureUAV sssDiffuse{};
					};
					graph.AddRasterPass<LightingPassData>(u8"AnalyticDeferredLighting",
						[&](RasterPassBuilder& builder, LightingPassData& data)
						{
							data.baseColor = builder.Read(graph.CreateSRV(baseColor), rhi::PipelineAccess::SrvPixel);
							data.normal = builder.Read(graph.CreateSRV(normal), rhi::PipelineAccess::SrvPixel);
							data.rm = builder.Read(graph.CreateSRV(rm), rhi::PipelineAccess::SrvPixel);
							data.depth = builder.Read(graph.CreateSRV(depth), rhi::PipelineAccess::SrvPixel);
							if (emissive.IsValid())
							{
								data.emissive = builder.Read(graph.CreateSRV(emissive), rhi::PipelineAccess::SrvPixel);
							}
							if (ssao.IsValid())
							{
								data.ssao = builder.Read(graph.CreateSRV(ssao), rhi::PipelineAccess::SrvPixel);
							}
							if (sssDiffuse.IsValid())
							{
								data.sssDiffuse = builder.Write(graph.CreateUAV(sssDiffuse), rhi::PipelineAccess::UavGraphics);
							}
							(void)builder.UseColorTarget(graph.CreateRTV(color),
								rhi::RenderTargetAction::Clear_Store);
						},
						[device = _device.get(), pipeline = lightingPipeline, constants,
							viewVa = viewConstants.gpuAddress](
							const RenderGraphRegistry& registry, const LightingPassData& data,
							rhi::CommandContext& ctx) mutable
						{
							constants.baseColorIndex = registry.GetSrvIndex(data.baseColor);
							constants.normalIndex = registry.GetSrvIndex(data.normal);
							constants.rmIndex = registry.GetSrvIndex(data.rm);
							constants.depthIndex = registry.GetSrvIndex(data.depth);
							if (data.emissive.IsValid())
							{
								constants.gbufferEmissiveIndex = registry.GetSrvIndex(data.emissive);
							}
							if (data.ssao.IsValid())
							{
								constants.ssaoIndex = registry.GetSrvIndex(data.ssao);
							}
							if (data.sssDiffuse.IsValid())
							{
								constants.sssDiffuseUavIndex = registry.GetUavIndex(data.sssDiffuse);
							}
							ctx.SetPipeline(pipeline);
							SetShaderConstants(ctx, ShaderConstantSlot::View, viewVa);
							UploadPassConstants(*device, ctx, constants);
							ctx.Draw(3, 1, 0, 0);
						});

					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"AnalyticReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
							.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
					};
					graph.AddComputePass<CopyData>(u8"AnalyticReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
						});

					if (sssSplit)
					{
						const RGBufferHandle sssReadbackHandle{ graph.ImportBuffer(u8"AnalyticSssReadback", sssReadback,
							rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
								.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
							rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
						graph.AddComputePass<CopyData>(u8"AnalyticSssReadbackCopy",
							[&](ComputePassBuilder& builder, CopyData& data)
							{
								data.color = builder.Read(graph.CreateSRV(sssDiffuse), rhi::PipelineAccess::CopySrc);
								(void)builder.Write(sssReadbackHandle, rhi::PipelineAccess::CopyDst);
							},
							[sssReadback, sssDiffuse](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
							{
								ctx.CopyTextureToBuffer(sssReadback, 0, registry.GetTexture(sssDiffuse), 0, 0);
							});
					}

					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				const auto decode = [this](const rhi::BufferHandle buffer) -> std::vector<float>
				{
					std::vector<float> pixels(static_cast<size_t>(kSize) * kSize * 4);
					const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(buffer)) };
					for (uint32_t y{ 0 }; y < kSize; ++y)
					{
						const uint16_t* row{ reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * kRowPitch) };
						for (uint32_t x{ 0 }; x < kSize * 4; ++x)
						{
							pixels[static_cast<size_t>(y) * kSize * 4 + x] = HalfToFloat(row[x]);
						}
					}
					_device->DestroyBuffer(buffer);
					return pixels;
				};
				_sssDiffusePixels.clear();
				if (sssSplit)
				{
					_sssDiffusePixels = decode(sssReadback);
				}
				return decode(readback);
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			rhi::PipelineHandle _lightingPipeline{};
			rhi::PipelineHandle _forwardSurfacePipeline{};
			rhi::TextureHandle _baseColor{};
			rhi::TextureHandle _normal{};
			rhi::TextureHandle _rm{};
			rhi::TextureHandle _depth{};
			rhi::TextureHandle _emissive{}; // 任意(SetGBufferEmissive)
			rhi::TextureHandle _ssao{};     // 任意(SetSsao)
			bool _sssSplit{ false };        // 肌の拡散の分離(SetSubsurfaceSplit)
			std::vector<float> _sssDiffusePixels{}; // 直前の RenderLighting の肌の拡散放射照度(分離が有効なときだけ)
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
		};
	}

	/**
	* ホワイトファーネス(解析解 = 入射放射輝度そのもの)。
	*
	* 一様放射輝度 L の環境にアルベド 1 の面を置くと、遮蔽が無い限り出射放射輝度も L になる
	* (面はエネルギーを作りも失いもしない)。この 1 行が、拡散と鏡面の**両方**の係数を同時に縛る。
	* SH の格納規約、プリフィルタの引き方、EnvBRDF LUT、エネルギー分割のどれが定数倍ずれても
	* ここが L から外れる。粗さと法線は画面全体に振ってあるので、特定の条件でだけ崩れる不具合も出る。
	*
	* 環境「以外」は全部切る: 光源 0 灯、SSAO/SSR/プローブ/影なし。EnvBRDF LUT を焼くのに
	* SkyLightFeature を使わず、この場で LUT だけ作るのは、ここで検証したいのが分割の閉じ方であって
	* キャプチャの手順ではないため。
	*/
	TEST_F(AnalyticLightingTest, UniformEnvironmentReturnsIncidentRadiance)
	{
		constexpr float kRadiance{ 2.0f };
		BuildGBuffer(/*albedo=*/1.0f, /*metallic=*/0.0f);

		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.skyIrradianceShIndex = CreateUniformIrradianceShSrv(kRadiance);
		constants.prefilteredEnvIndex = CreateUniformCubeSrv(kRadiance);
		constants.prefilteredMipCount = 1; // 一様なので mip は 1 枚で足りる
		constants.envBrdfLutIndex = BakeEnvBrdfLut();
		constants.directionalLightCount = 0;
		constants.pointLightCount = 0;
		constants.spotLightCount = 0;

		const std::vector<float> pixels{ RenderLighting(constants) };

		float worstError{ 0.0f };
		uint32_t worstX{ 0 }, worstY{ 0 };
		for (uint32_t py{ 0 }; py < kSize; ++py)
		{
			for (uint32_t px{ 0 }; px < kSize; ++px)
			{
				const float value{ pixels[(static_cast<size_t>(py) * kSize + px) * 4] };
				const float error{ std::abs(value - kRadiance) / kRadiance };
				if (error > worstError)
				{
					worstError = error;
					worstX = px;
					worstY = py;
				}
			}
		}
		// 許容 1%: half 格納(相対 5e-4)+ LUT の量子化(128×32 の RG16F)+ split-sum の
		// 1024 サンプル積分の残差。これを超える差はモデル側の係数ずれ。
		std::printf("White furnace: worst relative error = %.5f\n", worstError);
		EXPECT_LT(worstError, 0.01f)
			<< "最悪画素 (" << worstX << ", " << worstY << ") roughness=" << PixelRoughness(worstX)
			<< " 値=" << pixels[(static_cast<size_t>(worstY) * kSize + worstX) * 4]
			<< " 期待=" << kRadiance;
	}

	/**
	* ランバートの余弦則(解析解 = albedo × NoL / π × 放射輝度)。
	*
	* 環境光を切り、平行光源 1 灯だけにする。metallic = 0 なら f0 は 0.04 固定でアルベドに依存しないので、
	* アルベド A の画像から アルベド 0 の画像を引くと鏡面が完全に消え、拡散項だけが残る。
	* 残った値が上の閉じた式と一致すれば、ライトの単位(color × intensity)・oct 法線の復号・
	* 余弦の取り方・1/π の位置が全部正しい。どれか 1 つでも間違っていれば一致しない。
	*/
	TEST_F(AnalyticLightingTest, DirectionalLightObeysLambertCosineLaw)
	{
		constexpr float kAlbedo{ 0.6f };
		constexpr float kIntensity{ 3.0f };
		const float lightColor[3]{ 1.0f, 0.8f, 0.5f };
		// 進行方向(シェーダは -direction を入射方向にする)。斜めに当てて余弦を効かせる。
		const float travel[3]{ 0.3f, -0.9f, 0.31622776f };
		const float travelLength{ std::sqrt(travel[0] * travel[0] + travel[1] * travel[1] + travel[2] * travel[2]) };

		GpuDirectionalLight light{};
		light.color[0] = lightColor[0];
		light.color[1] = lightColor[1];
		light.color[2] = lightColor[2];
		light.intensity = kIntensity;
		light.direction[0] = travel[0] / travelLength;
		light.direction[1] = travel[1] / travelLength;
		light.direction[2] = travel[2] / travelLength;
		const uint32_t lightSrv{ CreateRawBufferSrv(&light, sizeof(light), u8"AnalyticDirectionalLight") };

		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.directionalLightBufferIndex = lightSrv;
		constants.directionalLightCount = 1;

		BuildGBuffer(kAlbedo, /*metallic=*/0.0f);
		const std::vector<float> lit{ RenderLighting(constants) };
		BuildGBuffer(0.0f, /*metallic=*/0.0f);
		const std::vector<float> specularOnly{ RenderLighting(constants) };

		// G-Buffer に実際に入っているアルベド(RGBA16F 往復後)。理想値で立てると格納誤差が
		// シェーディング誤差に化ける。
		const float storedAlbedo{ HalfToFloat(FloatToHalf(kAlbedo)) };
		// half 1 ulp(仮数 11bit)。差分は 2 枚の RGBA16F の引き算なので、両者の丸めが誤差の主項になる。
		const auto ulpOf = [](float value)
		{
			int exponent{ 0 };
			(void)std::frexp(std::abs(value), &exponent);
			return std::ldexp(1.0f, exponent - 11);
		};

		const float lightDir[3]{ -light.direction[0], -light.direction[1], -light.direction[2] };
		uint32_t compared{ 0 };
		float worstError{ 0.0f };
		for (uint32_t py{ 0 }; py < kSize; ++py)
		{
			for (uint32_t px{ 0 }; px < kSize; ++px)
			{
				// 期待値は「G-Buffer を往復した法線」で立てる(シェーダが見るのはこれ)。
				float nx, ny, nz;
				QuantizedPixelNormal(px, py, nx, ny, nz);
				const float nDotL{ nx * lightDir[0] + ny * lightDir[1] + nz * lightDir[2] };
				if (nDotL <= 0.05f)
				{
					continue; // 影側は解析解が 0。境界の丸めを避けて対象外にする
				}
				// 符号化の精度そのものはここで別に押さえる(往復した法線が理想からずれすぎない)。
				// 上限 0.005 の根拠: RG16F の 1.0 近傍の ulp は 2^-10 ≈ 9.8e-4。oct は [0,1] へ remap
				// してあるので方向としては倍の感度になり、復号のヤコビアンが八面体の稜線付近でさらに
				// 1〜2 倍に効く。実測の最悪は 2.2e-3 で、桁が変わる退行(格納フォーマットの取り違えや
				// 符号化式のズレ)だけを落とす閾値にしてある。
				float ix, iy, iz;
				PixelNormal(px, py, ix, iy, iz);
				const float encodeError{ std::sqrt((nx - ix) * (nx - ix) + (ny - iy) * (ny - iy) + (nz - iz) * (nz - iz)) };
				EXPECT_LT(encodeError, 0.005f) << "oct 符号化の往復誤差が大きすぎる 画素 (" << px << ", " << py << ")";
				const size_t index{ (static_cast<size_t>(py) * kSize + px) * 4 };
				for (uint32_t c{ 0 }; c < 3; ++c)
				{
					const float measured{ lit[index + c] - specularOnly[index + c] };
					const float expected{ storedAlbedo * nDotL / kPi * lightColor[c] * kIntensity };
					// 許容値は理論から立てる: 引き算する 2 枚の half 丸め(各 1 ulp)に、
					// 法線往復と光源方向の float 誤差ぶんとして相対 0.2% を足す。
					// 定数倍のズレ(1/π の位置・ライト単位・余弦の取り違え)は必ずこれを超える。
					const float tolerance{ 2.0f * (ulpOf(lit[index + c]) + ulpOf(specularOnly[index + c]))
						+ 0.002f * expected };
					worstError = (std::max)(worstError, std::abs(measured - expected) / tolerance);
					EXPECT_NEAR(measured, expected, tolerance)
						<< "画素 (" << px << ", " << py << ") ch=" << c << " 許容=" << tolerance;
				}
				++compared;
			}
		}
		ASSERT_GT(compared, 200u) << "比較画素が少なすぎる(法線分布か光源方向の設定ミス)";
		std::printf("Lambert cosine law: compared=%u  worst |error| / tolerance = %.3f\n", compared, worstError);
	}

	// ===== G-Buffer3(エミッシブ + マテリアル AO)と Unlit(Docs/Design/GBufferEmissiveAoUnlit.md §3) =====

	namespace
	{
		/** 2 枚の出力の rgb の最大差(相対。分母は max(|a|, 1e-3))。 */
		[[nodiscard]] float MaxRelativeRgbDifference(const std::vector<float>& a, const std::vector<float>& b)
		{
			float worst{ 0.0f };
			for (size_t i{ 0 }; i < a.size(); ++i)
			{
				if (i % 4 == 3)
				{
					continue;
				}
				worst = (std::max)(worst, std::abs(a[i] - b[i]) / (std::max)(std::abs(a[i]), 1e-3f));
			}
			return worst;
		}
	}

	/**
	* エミッシブは照明と独立に足される: 同じ照明で「G-Buffer3 あり − なし」が全画素でエミッシブに一致する。
	* AO = 1・エミッシブ 0 の G-Buffer3 は「G-Buffer3 なし」と同じ出力(既存の見た目を変えない)。
	*/
	TEST_F(AnalyticLightingTest, GBufferEmissiveIsAddedIndependentlyOfLighting)
	{
		constexpr float kRadiance{ 0.5f };
		BuildGBuffer(/*albedo=*/0.6f, /*metallic=*/0.0f);
		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.skyIrradianceShIndex = CreateUniformIrradianceShSrv(kRadiance);
		constants.prefilteredEnvIndex = CreateUniformCubeSrv(kRadiance);
		constants.prefilteredMipCount = 1;
		constants.envBrdfLutIndex = BakeEnvBrdfLut();

		ClearOptionalInputs();
		const std::vector<float> unbound{ RenderLighting(constants) };
		SetGBufferEmissive(0.0f, 0.0f, 0.0f, 1.0f);
		const std::vector<float> neutral{ RenderLighting(constants) };
		EXPECT_EQ(MaxRelativeRgbDifference(unbound, neutral), 0.0f) << "エミッシブ 0・AO 1 は G-Buffer3 なしと同じ";

		const float emissive[3]{ 0.25f, 0.5f, 1.5f };
		SetGBufferEmissive(emissive[0], emissive[1], emissive[2], 1.0f);
		const std::vector<float> lit{ RenderLighting(constants) };
		float worst{ 0.0f };
		for (size_t i{ 0 }; i < lit.size(); i += 4)
		{
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				// 出力は RGBA16F: 和の丸め(1 ulp)ぶんの誤差を許す。
				worst = (std::max)(worst, std::abs((lit[i + c] - unbound[i + c]) - emissive[c]));
			}
		}
		EXPECT_LT(worst, 4e-3f) << "lit − unbound はエミッシブそのもの";
	}

	/** Unlit(baseColor.a = 224/255)はライトも環境も見ず、G-Buffer3 の rgb をそのまま出す。 */
	TEST_F(AnalyticLightingTest, UnlitPixelsOutputGBufferEmissiveRegardlessOfLights)
	{
		GpuDirectionalLight light{};
		light.color[0] = 1.0f;
		light.color[1] = 1.0f;
		light.color[2] = 1.0f;
		light.intensity = 5.0f;
		light.direction[1] = -1.0f;
		const uint32_t lightSrv{ CreateRawBufferSrv(&light, sizeof(light), u8"UnlitDirectionalLight") };
		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.directionalLightBufferIndex = lightSrv;
		constants.directionalLightCount = 1;
		constants.skyIrradianceShIndex = CreateUniformIrradianceShSrv(1.0f);
		constants.prefilteredEnvIndex = CreateUniformCubeSrv(1.0f);
		constants.prefilteredMipCount = 1;
		constants.envBrdfLutIndex = BakeEnvBrdfLut();

		BuildGBuffer(/*albedo=*/0.8f, /*metallic=*/0.0f, /*shadingModelAlpha=*/224.0f / 255.0f);
		SetGBufferEmissive(0.75f, 0.5f, 0.125f, 0.25f); // AO は Unlit では使われない
		SetSsao(64);
		const std::vector<float> pixels{ RenderLighting(constants) };
		for (size_t i{ 0 }; i < pixels.size(); i += 4)
		{
			ASSERT_EQ(pixels[i + 0], 0.75f) << "画素 " << i / 4;
			ASSERT_EQ(pixels[i + 1], 0.5f) << "画素 " << i / 4;
			ASSERT_EQ(pixels[i + 2], 0.125f) << "画素 " << i / 4;
		}
	}

	namespace
	{
		/** 肌のテストの光: 正面と背面(透過)の平行光 + 点光源(ローカルライトの経路)。 */
		struct SkinLights final
		{
			uint32_t directionalSrv{ 0 };
			uint32_t pointSrv{ 0 };
		};

		void ApplySkinProfile(LightingConstants& constants, const SubsurfaceProfileGpu& profile)
		{
			constants.sssTransmissionScale = profile.transmission;
			constants.sssThicknessScaleWs = profile.thicknessScale;
			constants.sssDiffusionDistanceWs = Vector3f{
				profile.diffusionDistance[0], profile.diffusionDistance[1], profile.diffusionDistance[2] };
			constants.sssSpecularLobe = Vector3f{ profile.roughness0, profile.roughness1, profile.lobeMix };
			constants.sssShadowThicknessScale = profile.shadowThickness;
		}

		/** 肌の G-Buffer0 alpha(厚み 0..1 → 0..127 / 255)。 */
		[[nodiscard]] float SkinAlpha(const float thickness)
		{
			return thickness * 127.0f / 255.0f;
		}

		[[nodiscard]] float MaxRgb(const std::vector<float>& pixels)
		{
			float worst{ 0.0f };
			for (size_t i{ 0 }; i < pixels.size(); ++i)
			{
				if (i % 4 != 3)
				{
					worst = (std::max)(worst, pixels[i]);
				}
			}
			return worst;
		}
	}

	/**
	* 肌画素のプロファイルは **G-Buffer2 の b の枠番号で表から引いた値**になる(SubsurfaceScattering.md §8.1)。
	*
	* 表の枠 s に置いたプロファイルで描いた結果が、「表なし + パス定数にそのプロファイルを直接入れた」結果と一致することを、
	* 鏡面(lit)と拡散放射照度(UAV。透過を含む)の両方で確かめる。枠 0 / 1 / 255 で値をすべて変えてあるので、
	* 枠番号の復号・要素の位置・項目の並び・光の経路(平行光 / ローカルライト / 透過)のどれが違っても落ちる。
	*/
	TEST_F(AnalyticLightingTest, SkinPixelsUseTheProfileSelectedByGBufferSlot)
	{
		GpuDirectionalLight front{};
		front.color[0] = 1.0f; front.color[1] = 0.9f; front.color[2] = 0.8f;
		front.intensity = 3.0f;
		front.direction[0] = 0.3f; front.direction[1] = -0.9f; front.direction[2] = -0.31622776f;
		GpuDirectionalLight back{}; // 上向きに進む光 = 法線(上半球)の裏から当たる = 透過の経路
		back.color[0] = 0.8f; back.color[1] = 0.9f; back.color[2] = 1.0f;
		back.intensity = 4.0f;
		back.direction[0] = -0.2f; back.direction[1] = 0.9f; back.direction[2] = 0.3872983f;
		const GpuDirectionalLight directionals[2]{ front, back };
		GpuPointLight point{};
		point.color[0] = 1.0f; point.color[1] = 0.6f; point.color[2] = 0.3f;
		point.intensity = 20.0f;
		point.position[0] = 0.5f; point.position[1] = -1.5f; point.position[2] = -3.5f; // 下から = ローカルライトの透過も通す
		point.radius = 8.0f;
		point.sourceRadius = 0.1f;

		LightingConstants base{ MakeUnboundLightingConstants() };
		base.directionalLightBufferIndex = CreateRawBufferSrv(directionals, sizeof(directionals), u8"SkinDirectional");
		base.directionalLightCount = 2;
		base.pointLightBufferIndex = CreateRawBufferSrv(&point, sizeof(point), u8"SkinPoint");
		base.pointLightCount = 1;

		// 表: 使う 3 枠だけ値を変える(他は既定値)。
		std::vector<SubsurfaceProfileGpu> table(SubsurfaceProfileTable::kCapacity);
		const uint32_t slots[]{ 0, 1, 255 };
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			SubsurfaceProfileGpu& profile{ table[slots[i]] };
			const float k{ static_cast<float>(i) };
			profile.diffusionDistance[0] = 0.012f + 0.02f * k;
			profile.diffusionDistance[1] = 0.0042f + 0.012f * k;
			profile.diffusionDistance[2] = 0.0024f + 0.004f * k;
			profile.transmission = 1.0f + 0.75f * k;
			profile.thicknessScale = 0.02f + 0.015f * k;
			profile.shadowThickness = 1.0f;
			profile.roughness0 = 0.75f - 0.15f * k;
			profile.roughness1 = 1.3f + 0.4f * k;
			profile.lobeMix = 0.85f - 0.3f * k;
		}
		const uint32_t tableSrv{ CreateRawBufferSrv(table.data(), table.size() * sizeof(SubsurfaceProfileGpu), u8"SkinProfileTable") };

		SetSubsurfaceSplit(true);
		std::vector<float> litBySlot[3];
		std::vector<float> diffuseBySlot[3];
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			SCOPED_TRACE("slot " + std::to_string(slots[i]));
			BuildGBuffer(/*albedo=*/0.6f, /*metallic=*/0.0f, SkinAlpha(0.2f), static_cast<uint8_t>(slots[i]), /*1 − Scale*/ 0);

			// 表から引く: パス定数の sss* には**別の値**(枠 2 相当でないもの)を入れておく = 表が使われなければ一致しない。
			LightingConstants viaTable{ base };
			ApplySkinProfile(viaTable, SubsurfaceProfileGpu{ .diffusionDistance = { 0.5f, 0.4f, 0.3f }, .transmission = 0.1f,
				.thicknessScale = 0.5f, .roughness0 = 2.0f, .roughness1 = 3.0f, .lobeMix = 0.2f });
			viaTable.sssProfileBufferIndex = tableSrv;
			litBySlot[i] = RenderLighting(viaTable);
			diffuseBySlot[i] = _sssDiffusePixels;

			// 表なし: パス定数にその枠のプロファイルを直接入れる。
			LightingConstants direct{ base };
			ApplySkinProfile(direct, table[slots[i]]);
			const std::vector<float> litDirect{ RenderLighting(direct) };
			const std::vector<float> diffuseDirect{ _sssDiffusePixels };

			EXPECT_GT(MaxRgb(litDirect), 0.01f) << "前提: 鏡面が出ている";
			EXPECT_GT(MaxRgb(diffuseDirect), 0.01f) << "前提: 拡散放射照度が UAV へ出ている";
			EXPECT_LT(MaxRelativeRgbDifference(litDirect, litBySlot[i]), 2.0e-3f) << "鏡面: 表の枠のプロファイルと一致";
			EXPECT_LT(MaxRelativeRgbDifference(diffuseDirect, diffuseBySlot[i]), 2.0e-3f) << "拡散+透過: 表の枠のプロファイルと一致";
		}
		// 枠ごとに結果が違う(プロファイルが効いていない = 全部同じ、を除く)。
		EXPECT_GT(MaxRelativeRgbDifference(litBySlot[0], litBySlot[1]), 0.05f);
		EXPECT_GT(MaxRelativeRgbDifference(litBySlot[1], litBySlot[2]), 0.05f);
		EXPECT_GT(MaxRelativeRgbDifference(diffuseBySlot[0], diffuseBySlot[1]), 0.05f);
		EXPECT_GT(MaxRelativeRgbDifference(diffuseBySlot[1], diffuseBySlot[2]), 0.05f);

		// 肌画素の b / a はクリアコートとして読まれない: 表なしなら枠番号を変えても結果は同じ。
		LightingConstants direct{ base };
		ApplySkinProfile(direct, table[0]);
		BuildGBuffer(0.6f, 0.0f, SkinAlpha(0.2f), /*b=*/0, /*a=*/0);
		const std::vector<float> plain{ RenderLighting(direct) };
		BuildGBuffer(0.6f, 0.0f, SkinAlpha(0.2f), /*b=*/200, /*a=*/0);
		const std::vector<float> withSlotBits{ RenderLighting(direct) };
		EXPECT_EQ(MaxRelativeRgbDifference(plain, withSlotBits), 0.0f) << "肌の枠番号をクリアコートの量として読んでいる";
	}

	/**
	* プロファイルの透過の色・法線の歪み・アルベドの掛け方(§8.6)が、表から読まれて効くこと。
	*  - 透過の色 0 = 透過の強さ 0、透過の色 0.5 = 透過の強さ 0.5(色は透過項にだけ掛かる)
	*  - 法線の歪みを変えると透過が変わる
	*  - PrePost は分離バッファへ √アルベドを掛けて書く(lit = 鏡面は変わらない)
	*/
	TEST_F(AnalyticLightingTest, SkinProfileTransmissionTintNormalScaleAndAlbedoMode)
	{
		constexpr float kAlbedo{ 0.6f };
		GpuDirectionalLight front{};
		front.color[0] = 1.0f; front.color[1] = 0.9f; front.color[2] = 0.8f;
		front.intensity = 3.0f;
		front.direction[0] = 0.3f; front.direction[1] = -0.9f; front.direction[2] = -0.31622776f;
		GpuDirectionalLight back{};
		back.color[0] = 0.8f; back.color[1] = 0.9f; back.color[2] = 1.0f;
		back.intensity = 4.0f;
		back.direction[0] = -0.2f; back.direction[1] = 0.9f; back.direction[2] = 0.3872983f;
		const GpuDirectionalLight directionals[2]{ front, back };

		std::vector<SubsurfaceProfileGpu> table(SubsurfaceProfileTable::kCapacity);
		table[1].transmissionTint[0] = table[1].transmissionTint[1] = table[1].transmissionTint[2] = 0.0f;
		table[2].transmission = 0.0f;
		table[3].transmissionTint[0] = table[3].transmissionTint[1] = table[3].transmissionTint[2] = 0.5f;
		table[4].transmission = 0.5f;
		table[5].transmissionNormalScale = 0.9f;
		table[6].albedoMode = 1; // PrePost

		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.directionalLightBufferIndex = CreateRawBufferSrv(directionals, sizeof(directionals), u8"TintDirectional");
		constants.directionalLightCount = 2;
		ApplySkinProfile(constants, SubsurfaceProfileGpu{});
		constants.sssProfileBufferIndex = CreateRawBufferSrv(table.data(), table.size() * sizeof(SubsurfaceProfileGpu), u8"TintProfileTable");

		SetSubsurfaceSplit(true);
		std::vector<float> lit[7];
		std::vector<float> diffuse[7];
		for (uint32_t slot{ 0 }; slot < 7; ++slot)
		{
			BuildGBuffer(kAlbedo, /*metallic=*/0.0f, SkinAlpha(0.2f), static_cast<uint8_t>(slot), 0);
			lit[slot] = RenderLighting(constants);
			diffuse[slot] = _sssDiffusePixels;
		}
		EXPECT_GT(MaxRelativeRgbDifference(diffuse[0], diffuse[2]), 0.05f) << "前提: 透過が拡散放射照度に効いている";
		EXPECT_LT(MaxRelativeRgbDifference(diffuse[2], diffuse[1]), 1.0e-3f) << "透過の色 0 = 透過なし";
		EXPECT_LT(MaxRelativeRgbDifference(diffuse[4], diffuse[3]), 2.0e-3f) << "透過の色 0.5 = 透過の強さ 0.5";
		EXPECT_GT(MaxRelativeRgbDifference(diffuse[0], diffuse[5]), 0.01f) << "法線の歪みが透過に効いていない";

		// PrePost: 鏡面は同じ、分離バッファは √アルベド倍。
		EXPECT_EQ(MaxRelativeRgbDifference(lit[0], lit[6]), 0.0f);
		const float sqrtAlbedo{ std::sqrt(HalfToFloat(FloatToHalf(kAlbedo))) };
		std::vector<float> expected(diffuse[0]);
		for (float& value : expected) { value *= sqrtAlbedo; }
		EXPECT_GT(MaxRgb(diffuse[6]), 0.01f);
		EXPECT_LT(MaxRelativeRgbDifference(expected, diffuse[6]), 2.0e-3f) << "PrePost は √アルベドを掛けて分離する";
	}

	/**
	* 環境光の透過(§8.3): 厚みピンのある肌は、裏側(−N)の環境光が厚みの透過率ぶんだけ拡散放射照度へ足される。
	* 一様な環境(どの向きも同じ放射照度 E)・split-sum LUT なし(拡散の重み 1)なら、足される量は閉じた式になる:
	*   増分 = E × 強さ × Transmission × T(厚み)、T(s) = ¼(e^{−s} + 3e^{−s/3})、s = 厚み / d。
	* ピン 0・Scale 0・強さ 0 では足されない。
	*/
	TEST_F(AnalyticLightingTest, AmbientTransmissionAddsBackSideIrradianceThroughThePinThickness)
	{
		constexpr float kStrength{ 0.5f };
		constexpr float kPin{ 0.25f };
		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.skyIrradianceShIndex = CreateUniformIrradianceShSrv(2.0f);
		const SubsurfaceProfileGpu profile{};
		ApplySkinProfile(constants, profile);

		SetSubsurfaceSplit(true);
		const auto render = [&](const float pin, const uint8_t oneMinusScale, const float strength)
		{
			constants.sssAmbientTransmission = strength;
			BuildGBuffer(/*albedo=*/0.6f, /*metallic=*/0.0f, SkinAlpha(pin), /*枠*/ 0, oneMinusScale);
			(void)RenderLighting(constants);
			return _sssDiffusePixels;
		};
		const std::vector<float> base{ render(kPin, 0, 0.0f) };
		const std::vector<float> withTransmission{ render(kPin, 0, kStrength) };
		EXPECT_GT(MaxRgb(base), 0.1f) << "前提: 環境光の拡散が分離バッファへ出ている";

		// 厚み = ピン(G-Buffer の 8bit 相当に量子化された値)× 厚みの基準。
		const float storedPin{ HalfToFloat(FloatToHalf(SkinAlpha(kPin))) * 255.0f / 127.0f };
		const float thickness{ storedPin * profile.thicknessScale };
		float worst{ 0.0f };
		for (size_t i{ 0 }; i < base.size(); ++i)
		{
			if (i % 4 == 3)
			{
				continue;
			}
			const float d{ profile.diffusionDistance[i % 4] };
			const float sigma{ thickness / d };
			const float transmittance{ 0.25f * (std::exp(-sigma) + 3.0f * std::exp(-sigma / 3.0f)) };
			const float expected{ base[i] * (1.0f + kStrength * profile.transmission * transmittance) };
			worst = (std::max)(worst, std::abs(withTransmission[i] - expected) / (std::max)(expected, 1.0e-3f));
		}
		EXPECT_LT(worst, 5.0e-3f) << "環境光の透過の増分が閉じた式と合わない";

		EXPECT_EQ(MaxRelativeRgbDifference(render(0.0f, 0, 0.0f), render(0.0f, 0, kStrength)), 0.0f) << "ピン 0 は足さない";
		EXPECT_EQ(MaxRelativeRgbDifference(render(kPin, 255, 0.0f), render(kPin, 255, kStrength)), 0.0f) << "Scale 0 は足さない";
	}

	/**
	* 透過の厚みのフィルタ(§8.7): シャドウ深度差の厚みを複数タップで平均すると、影の縁で厚みが段にならない。
	* 太陽を面の裏から当て(表の拡散は 0 = 分離バッファは透過だけ)、シャドウマップの左 1/4 を「遮るもの無し」、
	* 残りを「4mm 手前にキャスタ」にする。縁の隣の列は、1 タップでは縁の影響を受けず、9 タップでは受ける
	* (明るい側は厚みが増えて透過が減り、影の側は厚みが減って透過が増える)。縁から遠い所はタップ数に依らない。
	*/
	TEST_F(AnalyticLightingTest, ShadowThicknessTapsSmoothTheTransmissionAcrossAShadowEdge)
	{
		constexpr uint32_t kMapSize{ 64 };
		constexpr float kSurfaceClipZ{ 0.25f };       // 面(view z = −5)の clip.z
		constexpr float kCasterDistance{ 0.004f };    // キャスタまでの距離(m)
		// 光は +Z へ進む(面の裏から)。clip = (x / 3, y / 3, (z + 10) / 20, 1): 光源に近い(z が小さい)ほど clip.z が小さい。
		const Matrix44f shadowMatrix{ Matrix44f::FromRows(
			Vector4f{ 1.0f / 3.0f, 0.0f, 0.0f, 0.0f },
			Vector4f{ 0.0f, 1.0f / 3.0f, 0.0f, 0.0f },
			Vector4f{ 0.0f, 0.0f, 1.0f / 20.0f, 0.5f },
			Vector4f{ 0.0f, 0.0f, 0.0f, 1.0f }) };
		std::vector<float> shadowData(static_cast<size_t>(kMapSize) * kMapSize);
		for (uint32_t y{ 0 }; y < kMapSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kMapSize; ++x)
			{
				shadowData[static_cast<size_t>(y) * kMapSize + x] = x < kMapSize / 4 ? 1.0f : kSurfaceClipZ - kCasterDistance / 20.0f;
			}
		}
		const rhi::TextureHandle shadowMap{ CreateFilled2D(rhi::TextureFormat::R32_Float, u8"ThicknessShadowMap", shadowData.data(), 4) };

		GpuDirectionalLight sun{};
		sun.color[0] = 1.0f; sun.color[1] = 1.0f; sun.color[2] = 1.0f;
		sun.intensity = 5.0f;
		sun.direction[2] = 1.0f;

		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.directionalLightBufferIndex = CreateRawBufferSrv(&sun, sizeof(sun), u8"ThicknessSun");
		constants.directionalLightCount = 1;
		ApplySkinProfile(constants, SubsurfaceProfileGpu{});
		constants.shadowCascadeCount = 1;
		constants.shadowMatrices[0] = shadowMatrix;
		constants.shadowMapIndices[0] = _device->GetSrvIndex(shadowMap);
		constants.shadowTexelSizes = Vector4f{ 6.0f / kMapSize, 0.0f, 0.0f, 0.0f };
		constants.shadowSplits = Vector4f{ 100.0f, 0.0f, 0.0f, 0.0f };
		constants.shadowInvResolution = 1.0f / kMapSize;
		constants.shadowDistance = 100.0f;
		constants.shadowNormalBiasScale = 0.0f;
		constants.shadowRangeNear = 0.0f;

		SetSubsurfaceSplit(true);
		BuildGBuffer(/*albedo=*/0.6f, /*metallic=*/0.0f, SkinAlpha(0.1f), 0, 0);
		const auto render = [&](const uint32_t taps)
		{
			constants.sssThicknessTaps = taps;
			(void)RenderLighting(constants);
			return _sssDiffusePixels;
		};
		const std::vector<float> one{ render(1) };
		const std::vector<float> four{ render(4) };
		const std::vector<float> nine{ render(9) };

		// 画素 x の中心のワールド x = (2(x + 0.5) / 64 − 1) × 5 tan(30°)。シャドウマップの 1 テクセル ≒ 1.04 画素。
		// 列 30 は縁(列 32 の左端)から約 1.4 テクセル明るい側。法線が光に背を向ける(nz > 0)行だけを見る。
		const auto columnMean = [](const std::vector<float>& pixels, const uint32_t x)
		{
			double sum{ 0.0 };
			uint32_t count{ 0 };
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				float nx, ny, nz;
				PixelNormal(x, y, nx, ny, nz);
				if (nz > 0.2f)
				{
					sum += pixels[(static_cast<size_t>(y) * kSize + x) * 4];
					++count;
				}
			}
			return count > 0 ? static_cast<float>(sum / count) : 0.0f;
		};
		// 縁はシャドウマップのテクセル 16 の左端 = 画素 15.4 付近(1 テクセル ≒ 1.04 画素)。法線が光に背を向ける
		// (nz > 0.2)行は列 2〜31 にある。
		//   列 14: 縁から 0.84 テクセル明るい側(1 タップのバイリニアは明るいテクセルだけ / 9 タップの +1.5 は影へ入る)
		//   列 16: 縁から 1.08 テクセル影の側(1 タップは影のテクセルだけ / 9 タップの −1.5 は明るい側へ入る)
		for (const uint32_t x : { 8u, 9u, 13u, 14u, 15u, 16u, 17u, 24u })
		{
			std::printf("thickness taps: column %2u one=%.5f four=%.5f nine=%.5f\n", x,
				columnMean(one, x), columnMean(four, x), columnMean(nine, x));
		}
		// 前提: 透過が出ていて、影の中は厚いぶん暗い(隣り合う列で比べる。法線の違いは小さい)。
		ASSERT_GT(columnMean(one, 14), 0.01f) << "前提: 明るい側に透過が出ている";
		EXPECT_LT(columnMean(one, 16), columnMean(one, 14) * 0.95f) << "前提: 影の側は厚い = 透過が減る";

		// 縁から遠い所: タップ数に依らない(一定の厚みの平均は同じ厚み)。
		for (const uint32_t x : { 8u, 9u, 24u })
		{
			EXPECT_NEAR(columnMean(nine, x), columnMean(one, x), columnMean(one, x) * 2.0e-3f) << "列 " << x;
			EXPECT_NEAR(columnMean(four, x), columnMean(one, x), columnMean(one, x) * 2.0e-3f) << "列 " << x;
		}
		// 縁の隣(明るい側): 9 タップは縁の向こうの厚みを拾って暗くなる。
		EXPECT_LT(columnMean(nine, 14), columnMean(one, 14) * 0.995f) << "9 タップが縁の厚みを平均していない";
		// 縁の隣(影の側): 9 タップは明るい側の厚み 0 を拾って明るくなる。
		EXPECT_GT(columnMean(nine, 16), columnMean(one, 16) * 1.005f);
	}

	/**
	* Subsurface Scale = 0(G-Buffer2 の a = 255)の肌画素は、既定のシェーディングモデルと同じ結果になる(§8.4):
	* 鏡面は単層に戻り、透過は出ず、拡散は「分離された放射照度 × アルベド」を足し戻すと既定の拡散に一致する。
	* Scale = 1 では違う結果になる(前提)。
	*/
	TEST_F(AnalyticLightingTest, SubsurfaceScaleZeroMatchesDefaultShading)
	{
		constexpr float kAlbedo{ 0.6f };
		GpuDirectionalLight front{};
		front.color[0] = 1.0f; front.color[1] = 0.9f; front.color[2] = 0.8f;
		front.intensity = 3.0f;
		front.direction[0] = 0.3f; front.direction[1] = -0.9f; front.direction[2] = -0.31622776f;
		GpuDirectionalLight back{};
		back.color[0] = 0.8f; back.color[1] = 0.9f; back.color[2] = 1.0f;
		back.intensity = 4.0f;
		back.direction[0] = -0.2f; back.direction[1] = 0.9f; back.direction[2] = 0.3872983f;
		const GpuDirectionalLight directionals[2]{ front, back };

		LightingConstants constants{ MakeUnboundLightingConstants() };
		constants.directionalLightBufferIndex = CreateRawBufferSrv(directionals, sizeof(directionals), u8"ScaleDirectional");
		constants.directionalLightCount = 2;
		constants.skyIrradianceShIndex = CreateUniformIrradianceShSrv(0.5f);
		constants.prefilteredEnvIndex = CreateUniformCubeSrv(0.5f);
		constants.prefilteredMipCount = 1;
		constants.envBrdfLutIndex = BakeEnvBrdfLut();
		ApplySkinProfile(constants, SubsurfaceProfileGpu{});

		SetSubsurfaceSplit(true);
		BuildGBuffer(kAlbedo, /*metallic=*/0.0f); // 既定のシェーディングモデル
		const std::vector<float> standard{ RenderLighting(constants) };
		EXPECT_EQ(MaxRgb(_sssDiffusePixels), 0.0f) << "肌でない画素は UAV へ 0 を書く";

		const float storedAlbedo{ HalfToFloat(FloatToHalf(kAlbedo)) };
		const auto recombine = [storedAlbedo](const std::vector<float>& lit, const std::vector<float>& diffuse)
		{
			std::vector<float> out(lit);
			for (size_t i{ 0 }; i < out.size(); ++i)
			{
				if (i % 4 != 3)
				{
					out[i] += storedAlbedo * diffuse[i];
				}
			}
			return out;
		};

		BuildGBuffer(kAlbedo, 0.0f, SkinAlpha(0.2f), /*枠*/ 0, /*1 − Scale = 1*/ 255);
		const std::vector<float> scaleZeroLit{ RenderLighting(constants) };
		const std::vector<float> scaleZero{ recombine(scaleZeroLit, _sssDiffusePixels) };
		// 2 枚の RGBA16F の和(丸め 2 回)ぶんだけ許す。
		EXPECT_LT(MaxRelativeRgbDifference(standard, scaleZero), 4.0e-3f) << "Scale 0 の肌は既定モデルと一致する";

		BuildGBuffer(kAlbedo, 0.0f, SkinAlpha(0.2f), /*枠*/ 0, /*1 − Scale = 0*/ 0);
		const std::vector<float> scaleOneLit{ RenderLighting(constants) };
		const std::vector<float> scaleOne{ recombine(scaleOneLit, _sssDiffusePixels) };
		EXPECT_GT(MaxRelativeRgbDifference(standard, scaleOne), 0.05f) << "前提: Scale 1 の肌は既定モデルと違う";
	}

	/**
	* マテリアル AO は SSAO と **min** で合成する(掛け算で二重に暗くしない)。範囲は環境光だけで、直接光には掛けない。
	*  - 環境光のみ: SSAO = v だけ ≒ マテリアル AO = v だけ ≒ 両方 v(掛け算なら v² になる)
	*  - 直接光のみ: AO を入れても出力は変わらない
	*/
	TEST_F(AnalyticLightingTest, MaterialAoCombinesWithSsaoByMinAndOnlyOccludesAmbient)
	{
		constexpr uint8_t kSsao{ 128 };
		const float visibility{ static_cast<float>(kSsao) / 255.0f };
		BuildGBuffer(/*albedo=*/1.0f, /*metallic=*/0.0f);
		{
			LightingConstants ambient{ MakeUnboundLightingConstants() };
			ambient.skyIrradianceShIndex = CreateUniformIrradianceShSrv(2.0f);
			ambient.prefilteredEnvIndex = CreateUniformCubeSrv(2.0f);
			ambient.prefilteredMipCount = 1;
			ambient.envBrdfLutIndex = BakeEnvBrdfLut();

			ClearOptionalInputs();
			const std::vector<float> open{ RenderLighting(ambient) };
			SetSsao(kSsao);
			const std::vector<float> ssaoOnly{ RenderLighting(ambient) };
			ClearOptionalInputs();
			SetGBufferEmissive(0.0f, 0.0f, 0.0f, visibility);
			const std::vector<float> materialOnly{ RenderLighting(ambient) };
			SetSsao(kSsao);
			const std::vector<float> both{ RenderLighting(ambient) };

			// half の AO(相対 5e-4)と出力の丸めぶんだけ許す。掛け算なら both は ssaoOnly の約半分 = 差 ~50%。
			EXPECT_LT(MaxRelativeRgbDifference(ssaoOnly, materialOnly), 3e-3f) << "マテリアル AO は SSAO と同じ掛かり方";
			EXPECT_LT(MaxRelativeRgbDifference(ssaoOnly, both), 3e-3f) << "両方 = min(二重に暗くならない)";
			EXPECT_GT(MaxRelativeRgbDifference(open, ssaoOnly), 0.3f) << "AO が環境光に効いている(前提)";
		}
		{
			GpuDirectionalLight light{};
			light.color[0] = 1.0f;
			light.color[1] = 1.0f;
			light.color[2] = 1.0f;
			light.intensity = 3.0f;
			light.direction[1] = -1.0f;
			LightingConstants direct{ MakeUnboundLightingConstants() };
			direct.directionalLightBufferIndex = CreateRawBufferSrv(&light, sizeof(light), u8"AoDirectionalLight");
			direct.directionalLightCount = 1;
			ClearOptionalInputs();
			const std::vector<float> open{ RenderLighting(direct) };
			SetGBufferEmissive(0.0f, 0.0f, 0.0f, 0.0f);
			const std::vector<float> occluded{ RenderLighting(direct) };
			EXPECT_EQ(MaxRelativeRgbDifference(open, occluded), 0.0f) << "マテリアル AO は直接光に掛からない";
		}
	}

	/**
	* 半透明の forward(ForwardSurfaceRadiance)と遅延ライティングが**同じ式**であること(LitTranslucency.md §3)。
	* 同じ G-Buffer(法線・粗さを画面全体で振る)を両方で照らし、画素ごとに一致することを光源の組み合わせごとに検査する。
	* 片方の組み立て(環境光・平行光・ローカルライトのどれか)だけを変えると落ちる。
	*/
	TEST_F(AnalyticLightingTest, ForwardSurfaceMatchesDeferredLighting)
	{
		GpuDirectionalLight sun{};
		sun.color[0] = 1.0f; sun.color[1] = 0.9f; sun.color[2] = 0.8f;
		sun.intensity = 3.0f;
		sun.direction[0] = 0.3f; sun.direction[1] = -0.9f; sun.direction[2] = -0.31622776f;
		sun.angularRadius = 0.01f; // 太陽円盤(鏡面の代表方向)も通す
		GpuDirectionalLight fill{};
		fill.color[0] = 0.4f; fill.color[1] = 0.5f; fill.color[2] = 1.0f;
		fill.intensity = 1.0f;
		fill.direction[0] = -0.6f; fill.direction[1] = -0.2f; fill.direction[2] = -0.77459667f;
		const GpuDirectionalLight directionals[2]{ sun, fill };
		const uint32_t directionalSrv{ CreateRawBufferSrv(directionals, sizeof(directionals), u8"EquivDirectional") };

		GpuPointLight point{};
		point.color[0] = 1.0f; point.color[1] = 0.6f; point.color[2] = 0.3f;
		point.intensity = 20.0f;
		point.position[0] = 0.5f; point.position[1] = 0.5f; point.position[2] = -3.5f;
		point.radius = 8.0f;
		point.sourceRadius = 0.1f;
		const uint32_t pointSrv{ CreateRawBufferSrv(&point, sizeof(point), u8"EquivPoint") };
		GpuSpotLight spot{};
		spot.color[0] = 0.3f; spot.color[1] = 1.0f; spot.color[2] = 0.5f;
		spot.intensity = 30.0f;
		spot.position[0] = -0.5f; spot.position[1] = 0.0f; spot.position[2] = -2.5f;
		spot.direction[0] = 0.0f; spot.direction[1] = 0.0f; spot.direction[2] = -1.0f;
		spot.radius = 8.0f;
		spot.cosInner = 0.8f;
		spot.cosOuter = 0.4f;
		const uint32_t spotSrv{ CreateRawBufferSrv(&spot, sizeof(spot), u8"EquivSpot") };

		const uint32_t skyShSrv{ CreateUniformIrradianceShSrv(0.5f) };
		const uint32_t cubeSrv{ CreateUniformCubeSrv(0.5f) };
		const uint32_t lutSrv{ BakeEnvBrdfLut() };

		struct Case
		{
			const char* name;
			bool directional;
			bool local;
			bool environment;
		};
		const Case cases[]{
			{ "directional x2", true, false, false },
			{ "point + spot", false, true, false },
			{ "environment", false, false, true },
			{ "all", true, true, true },
		};
		for (const float metallic : { 0.0f, 0.7f })
		{
			BuildGBuffer(/*albedo=*/0.6f, metallic);
			for (const Case& c : cases)
			{
				SCOPED_TRACE(std::string{ c.name } + (metallic > 0.0f ? " metallic" : " dielectric"));
				LightingConstants constants{ MakeUnboundLightingConstants() };
				if (c.directional)
				{
					constants.directionalLightBufferIndex = directionalSrv;
					constants.directionalLightCount = 2;
				}
				if (c.local)
				{
					constants.pointLightBufferIndex = pointSrv;
					constants.pointLightCount = 1;
					constants.spotLightBufferIndex = spotSrv;
					constants.spotLightCount = 1;
				}
				if (c.environment)
				{
					constants.skyIrradianceShIndex = skyShSrv;
					constants.prefilteredEnvIndex = cubeSrv;
					constants.prefilteredMipCount = 1;
					constants.envBrdfLutIndex = lutSrv;
				}
				const std::vector<float> deferred{ RenderLighting(constants) };
				const std::vector<float> forward{ RenderLighting(constants, /*forwardSurface*/ true) };
				float worst{ 0.0f };
				float lit{ 0.0f };
				for (size_t i{ 0 }; i < deferred.size(); ++i)
				{
					if (i % 4 == 3) { continue; }
					// NaN は max で消える = 先に有限性を確かめる(forward だけ NaN でも一致扱いにしない)。
					ASSERT_TRUE(std::isfinite(deferred[i]) && std::isfinite(forward[i])) << "非有限の出力 i=" << i;
					worst = (std::max)(worst, std::abs(deferred[i] - forward[i]) / (std::max)(std::abs(deferred[i]), 1.0e-2f));
					lit = (std::max)(lit, deferred[i]);
				}
				EXPECT_GT(lit, 0.01f) << "前提: 光が当たっている";
				// 出力は RGBA16F(相対 ~5e-4)。同じ式なら丸めの差だけ。
				EXPECT_LT(worst, 2.0e-3f) << "遅延と forward の出射放射輝度が食い違う";
			}
		}
	}
}
