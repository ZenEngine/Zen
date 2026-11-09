#include <ZnRenderCore/ShaderConstantSlot.h>
#include "Lighting/SsrPass.h"
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <gtest/gtest.h>
#include "TestCVars.h"
#include "TestImageAnalysis.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

// SSR(Hi-Z トレース + resolve + テンポラル)の実 GPU 検証。解析的な「鏡の床 + 色付きの壁」(壁なし = 床 + 空)を
// 深度/法線として合成し、SsrPass を数フレーム回して最後の SSR term(rgb = 反射色、a = 信頼度)を float で読む。
//   1. 鏡像: ミラーモードの反射色が CPU で解いた鏡像の位置の色(前フレームカラー = UV グラデーション)と一致する
//   2. 数値: どの構成でも NaN / Inf / 負値が出ず、信頼度は [0, 1]
//   3. 空だけ: 反射が空へ抜ける床に誤ヒット(信頼度 > 0)が出ない
//   4. 穴: 確実に当たるはずの領域に信頼度の抜け・孤立した外れ値が無い
//   5. 画面端のフェード・粗さのフェードに段・逆転・傾きの折れ(マッハバンド)が無い
// 前フレーム色は 2 フレーム目以降(frame0 = 履歴 capture のみ)で供給される。
namespace zen::test
{
	namespace
	{
		constexpr float kNear{ 0.1f };
		constexpr float kFovY{ 1.0471976f };      // 60°
		constexpr float kFloorY{ -1.0f };         // 床平面(法線 +Y・ミラー)
		constexpr float kWallZ{ -6.0f };          // 壁平面(法線 +Z・カメラ向き)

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

		/** half → float(符号・非正規化数・Inf・NaN を含む全域。NaN を読み落とさない)。 */
		[[nodiscard]] float HalfToFloat(const uint16_t h)
		{
			const float sign{ (h & 0x8000) != 0 ? -1.0f : 1.0f };
			const uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1F) };
			const uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FF) };
			if (exponent == 31)
			{
				return mantissa == 0 ? sign * std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
			}
			if (exponent == 0)
			{
				return sign * std::ldexp(static_cast<float>(mantissa) / 1024.0f, -14);
			}
			return sign * std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, static_cast<int32_t>(exponent) - 15);
		}

		/** oct 符号化(シェーダ ZnShaders.Core.Normal の OctEncode と同一。**[0,1] 域**へ remap する規約)。 */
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

		struct Ray final
		{
			float x, y, z;
		};

		/** ピクセル → カメラレイ(カメラ原点・-Z 前方・aspect 1)。 */
		[[nodiscard]] Ray PixelRay(uint32_t px, uint32_t py, uint32_t size)
		{
			const float tanHalf{ std::tan(kFovY * 0.5f) };
			const float ndcX{ (static_cast<float>(px) + 0.5f) / static_cast<float>(size) * 2.0f - 1.0f };
			const float ndcY{ 1.0f - (static_cast<float>(py) + 0.5f) / static_cast<float>(size) * 2.0f };
			return Ray{ ndcX * tanHalf, ndcY * tanHalf, -1.0f };
		}

		/** UV グラデーション(前フレーム色として使うパターン)。 */
		void GradientColor(float u, float v, float& r, float& g, float& b)
		{
			r = u;
			g = v;
			b = 0.25f;
		}

		/**
		* 床の画素 (px, py) のミラー反射が壁に当たる位置の UV(当たらない / 床でない = false)。
		* 床の法線 +Y: 反射方向 = (d.x, −d.y, d.z)。壁 z = kWallZ との交点を射影する。
		*/
		[[nodiscard]] bool ExpectedMirrorHitUv(uint32_t px, uint32_t py, uint32_t size, float& u, float& v)
		{
			const Ray d{ PixelRay(px, py, size) };
			if (d.y >= 0.0f || kFloorY / d.y >= kWallZ / d.z)
			{
				return false; // 床ではない
			}
			const float t{ kFloorY / d.y };
			const float hx{ d.x * t }, hy{ kFloorY }, hz{ d.z * t };
			const float t2{ (kWallZ - hz) / d.z };
			if (t2 <= 0.0f)
			{
				return false;
			}
			const float qx{ hx + d.x * t2 }, qy{ hy - d.y * t2 }, qz{ kWallZ };
			const float tanHalf{ std::tan(kFovY * 0.5f) };
			u = (qx / -qz) / tanHalf * 0.5f + 0.5f;
			v = 0.5f - (qy / -qz) / tanHalf * 0.5f;
			return true;
		}

		/** 合成するシーンと SSR の設定。 */
		struct SsrScene final
		{
			uint32_t size{ 128 };      // 正方(aspect 1)
			bool wall{ true };         // false = 床 + 空(深度 0)
			float roughness{ 0.0f };   // 全画素の粗さ(G-Buffer2 r。8bit)
			bool stochastic{ false };  // r.SSR.Stochastic(false = ミラーの決定的なトレース)
			bool quadShare{ true };    // r.SSR.QuadShareRoughness 既定(粗い面は 2×2 で 1 本)/ false = 共有しない(全画素トレース)
			float wallStep{ 1.0f };    // 1 未満: 段差の画素の壁をこの倍率で手前へ = 平行な別の面
			bool wallStepCorners{ false }; // false = 画面右半分(px > size/2。2×2 の境界をまたぐ奇数列から)/ true = 全 2×2 の右下の画素だけ
			bool denoiser{ false };    // r.SSR.Denoiser 1(SsrDenoise.slang の再投影 → 空間フィルタ → テンポラル。履歴 3 枚を足して渡す)
			float denoiserVarianceThreshold{ 0.0f }; // r.SSR.Denoiser.VarianceThreshold(負 = 分散で追加のレイを飛ばさない)
			int32_t traceKernel{ 0 };  // r.SSR.TraceKernel(0 = Zen の Hi-Z / 1 = FFX SSSR の階層走査。比較用)
		};

		/** 壁の z(段差の画素は wallStep 倍 = 手前の平行な別の面)。 */
		[[nodiscard]] float WallZ(const SsrScene& scene, uint32_t px, uint32_t py)
		{
			const bool stepped{ scene.wallStepCorners ? (px % 2 == 1 && py % 2 == 1) : px > scene.size / 2 };
			return stepped ? kWallZ * scene.wallStep : kWallZ;
		}

		/** SSR term(RGBA float、行詰め)。 */
		struct SsrImage final
		{
			uint32_t size{ 0 };
			std::vector<float> rgba{};
			uint32_t rayCount{ 0 }; // 最後のフレームでトレースしたレイの本数

			[[nodiscard]] const float* At(uint32_t px, uint32_t py) const { return rgba.data() + (static_cast<size_t>(py) * size + px) * 4; }
		};

		class SsrPassTest : public ::testing::Test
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
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** size² のテクスチャを CPU データからアップロードして SrvCompute 状態にする。 */
			[[nodiscard]] rhi::TextureHandle CreateFilled(uint32_t size, rhi::TextureFormat format, const char8_t* name,
				const void* texels, uint32_t bytesPerPixel)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = size;
				desc.height = size;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"SsrTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < size; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						static_cast<const uint8_t*>(texels) + static_cast<size_t>(y) * size * bytesPerPixel,
						static_cast<size_t>(size) * bytesPerPixel);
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
				_textures.push_back(texture);
				return texture;
			}

			/** シーンを合成して SSR を 3 フレーム回し、最後の term を返す(無効 = size 0)。 */
			[[nodiscard]] SsrImage RunSsr(const SsrScene& scene)
			{
				const uint32_t size{ scene.size };
				std::vector<float> depthData(static_cast<size_t>(size) * size);
				std::vector<uint16_t> normalData(static_cast<size_t>(size) * size * 2);
				std::vector<uint8_t> rmData(static_cast<size_t>(size) * size * 4, 0);
				std::vector<uint16_t> colorData(static_cast<size_t>(size) * size * 4);
				const uint8_t roughness8{ static_cast<uint8_t>(std::lround(std::clamp(scene.roughness, 0.0f, 1.0f) * 255.0f)) };
				for (uint32_t py{ 0 }; py < size; ++py)
				{
					for (uint32_t px{ 0 }; px < size; ++px)
					{
						const size_t i{ static_cast<size_t>(py) * size + px };
						const Ray d{ PixelRay(px, py, size) };
						// 床(y=kFloorY・d.y<0)と壁(z=kWallZ)の近い方。壁が無ければ床以外は空(深度 0)。
						const float tFloor{ d.y < 0.0f ? kFloorY / d.y : 1.0e9f };
						const float tWall{ scene.wall ? WallZ(scene, px, py) / d.z : 1.0e9f };
						float nx{ 0.0f }, ny{ 0.0f }, nz{ 1.0f };
						float depth{ 0.0f };
						if (tFloor < tWall)
						{
							ny = 1.0f;
							nz = 0.0f;
							depth = kNear / (-d.z * tFloor); // reverse-Z 無限遠の格納形(viewZ = −hit.z)
						}
						else if (scene.wall)
						{
							depth = kNear / (-d.z * tWall);
						}
						depthData[i] = depth;
						float ou, ov;
						OctEncode(nx, ny, nz, ou, ov);
						normalData[i * 2 + 0] = FloatToHalf(ou);
						normalData[i * 2 + 1] = FloatToHalf(ov);
						rmData[i * 4 + 0] = roughness8;
						float r, g, b;
						GradientColor((static_cast<float>(px) + 0.5f) / static_cast<float>(size), (static_cast<float>(py) + 0.5f) / static_cast<float>(size), r, g, b);
						colorData[i * 4 + 0] = FloatToHalf(r);
						colorData[i * 4 + 1] = FloatToHalf(g);
						colorData[i * 4 + 2] = FloatToHalf(b);
						colorData[i * 4 + 3] = FloatToHalf(1.0f);
					}
				}
				const rhi::TextureHandle depthTex{ CreateFilled(size, rhi::TextureFormat::R32_Float, u8"SsrTestDepth", depthData.data(), 4) };
				const rhi::TextureHandle normalTex{ CreateFilled(size, rhi::TextureFormat::R16G16_Float, u8"SsrTestNormal", normalData.data(), 4) };
				const rhi::TextureHandle rmTex{ CreateFilled(size, rhi::TextureFormat::R8G8B8A8_Unorm, u8"SsrTestRm", rmData.data(), 4) };
				const rhi::TextureHandle colorTex{ CreateFilled(size, rhi::TextureFormat::R16G16B16A16_Float, u8"SsrTestColor", colorData.data(), 8) };

				ScopedCVars cvars{};
				(void)cvars.Set(u8"r.SSR.Stochastic", scene.stochastic ? u8"1" : u8"0");
				if (!scene.quadShare)
				{
					(void)cvars.Set(u8"r.SSR.QuadShareRoughness", u8"2");
				}
				(void)cvars.Set(u8"r.SSR.Denoiser", scene.denoiser ? u8"1" : u8"0");
				(void)cvars.Set(u8"r.SSR.TraceKernel", scene.traceKernel == 1 ? u8"1" : u8"0");
				{
					char buffer[32]{};
					(void)std::snprintf(buffer, sizeof(buffer), "%g", static_cast<double>(scene.denoiserVarianceThreshold));
					(void)cvars.Set(u8"r.SSR.Denoiser.VarianceThreshold", reinterpret_cast<const char8_t*>(buffer));
				}

				SsrPass ssr{ *_device, *_shaders, *_psoCache };
				// 履歴は view 状態(ViewportHistory)所有の設計 — テストではフレームを跨ぐ実体をここで持つ。
				HistoryTexture colorHistory{ *_device, u8"SsrColorHistory", rhi::PipelineAccess::SrvCompute };
				HistoryTexture ssrHistory{ *_device, u8"SsrHistory", rhi::PipelineAccess::SrvCompute };
				HistoryTexture momentsHistory{ *_device, u8"SsrMomentsHistory", rhi::PipelineAccess::SrvCompute };
				HistoryTexture surfaceHistory{ *_device, u8"SsrSurfaceHistory", rhi::PipelineAccess::SrvCompute };
				HistoryTexture depthHistory{ *_device, u8"SsrDepthHistory", rhi::PipelineAccess::SrvCompute };
				const SsrDenoiserHistories denoiserHistories{ &momentsHistory, &surfaceHistory, &depthHistory };
				const uint32_t rowPitch{ (size * 8 + 255) & ~255u }; // テクスチャ→バッファのコピーは行を 256B 境界に揃える(2 冪でない size)
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = rowPitch * size,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"SsrTestReadback" }) };
				const rhi::BufferHandle rayReadback{ _device->CreateBuffer({ .sizeInBytes = 16,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"SsrTestRayReadback" }) };

				bool termValid{ false };
				for (uint32_t frame{ 0 }; frame < 3; ++frame)
				{
					_device->BeginFrame();
					RenderView view{};
					view.SetDimensions(size, size);
					const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(kFovY, 1.0f, kNear) };
					view.SetViewTransforms(Matrix44f::Identity, viewToClip);
					view.SetNearPlane(kNear);
					view.SetPrevViewProj(view.ViewProj()); // 静止カメラ = 恒等再投影
					view.SetFrameIndex(frame);

					RenderGraph graph{ *_device, *_pool };
					const auto importInput = [&](const char8_t* name, rhi::TextureHandle texture) -> RGTextureHandle
					{
						return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					const SsrInputs inputs{
						importInput(u8"SsrTestDepth", depthTex),
						importInput(u8"SsrTestNormal", normalTex),
						importInput(u8"SsrTestRm", rmTex) };
					const RGTextureHandle colorHandle{ importInput(u8"SsrTestColor", colorTex) };

					const RGTextureHandle term{ ssr.AddPasses(graph, view, inputs, size, size, colorHistory, ssrHistory,
						scene.denoiser ? denoiserHistories : SsrDenoiserHistories{}) };
					if (frame == 0)
					{
						EXPECT_FALSE(term.IsValid()) << "初回は前フレーム色が無い = SSR term なし";
					}
					ssr.AddSceneColorCapture(graph, colorHandle, size, size, colorHistory); // AddPasses と対(履歴 cur の書き込み契約)

					if (term.IsValid() && frame == 2)
					{
						struct ReadbackData
						{
							RGTextureSRV term{};
						};
						const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SsrTestReadback", readback,
							rhi::BufferDesc{ .sizeInBytes = rowPitch * size, .usage = rhi::BufferUsage::CopyDst,
								.memory = rhi::MemoryAccess::Readback },
							rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
						graph.AddComputePass<ReadbackData>(u8"SsrTestReadbackCopy",
							[&](ComputePassBuilder& builder, ReadbackData& data)
							{
								data.term = builder.Read(graph.CreateSRV(term), rhi::PipelineAccess::CopySrc);
								(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
							},
							[readback, term](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
							{
								ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(term), 0, 0);
							});
						termValid = true;

						// トレースしたレイの本数(分類が積んだ一覧の長さ)。
						const RGBufferHandle rayArgs{ ssr.LastRayArgs() };
						const RGBufferHandle rayReadbackHandle{ graph.ImportBuffer(u8"SsrTestRayReadback", rayReadback,
							rhi::BufferDesc{ .sizeInBytes = 16, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
							rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
						struct RayReadbackData
						{
							RGBufferReadAccess rayArgs{};
						};
						graph.AddComputePass<RayReadbackData>(u8"SsrTestRayReadbackCopy",
							[&](ComputePassBuilder& builder, RayReadbackData& data)
							{
								data.rayArgs = builder.Read(rayArgs, rhi::PipelineAccess::CopySrc);
								(void)builder.Write(rayReadbackHandle, rhi::PipelineAccess::CopyDst);
							},
							[rayReadback](const RenderGraphRegistry& registry, const RayReadbackData& data, rhi::CommandContext& ctx)
							{
								ctx.CopyBuffer(rayReadback, 0, registry.GetBuffer(data.rayArgs), 0, 16);
							});
					}

					graph.Compile();
					_device->WaitCpu(graph.Execute());
					_device->EndFrame();
				}
				_device->WaitIdle();

				SsrImage image{};
				if (termValid)
				{
					image.size = size;
					image.rgba.resize(static_cast<size_t>(size) * size * 4);
					const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
					for (uint32_t py{ 0 }; py < size; ++py)
					{
						const uint16_t* row{ reinterpret_cast<const uint16_t*>(mapped + py * rowPitch) };
						for (uint32_t i{ 0 }; i < size * 4; ++i)
						{
							image.rgba[static_cast<size_t>(py) * size * 4 + i] = HalfToFloat(row[i]);
						}
					}
				}
				if (termValid)
				{
					std::memcpy(&image.rayCount, _device->GetMappedAddress(rayReadback), sizeof(uint32_t));
				}
				_device->DestroyBuffer(readback);
				_device->DestroyBuffer(rayReadback);
				return image;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::vector<rhi::TextureHandle> _textures{};
		};
	}

	namespace
	{
		/** 床の鏡面反射の色が、CPU で解いた鏡像位置の壁のグラデーション色と一致するか(検証した画素数を返す)。 */
		uint32_t VerifyMirrorFloorColors(const SsrImage& image)
		{
			uint32_t verified{ 0 };
			for (uint32_t py{ image.size * 3 / 4 }; py < image.size - 8; py += 8)
			{
				for (uint32_t px{ 16 }; px < image.size - 16; px += 8)
				{
					float u, v;
					if (!ExpectedMirrorHitUv(px, py, image.size, u, v) || u < 0.1f || u > 0.9f || v < 0.1f || v > 0.9f)
					{
						continue; // 床ではない / 画面端フェード帯
					}
					float expectedR, expectedG, expectedB;
					GradientColor(u, v, expectedR, expectedG, expectedB);
					const float* term{ image.At(px, py) };
					EXPECT_GT(term[3], 0.5f) << "px=" << px << " py=" << py << ": 床の鏡面ヒットが無い";
					if (term[3] > 0.5f)
					{
						// 半解像度 Hi-Z + バイリニアなので緩めの許容(グラデーションは滑らか)。
						EXPECT_NEAR(term[0], expectedR, 0.06f) << "px=" << px << " py=" << py;
						EXPECT_NEAR(term[1], expectedG, 0.06f) << "px=" << px << " py=" << py;
						++verified;
					}
				}
			}
			return verified;
		}
	}

	TEST_F(SsrPassTest, MirrorFloorReflectsWallFromPreviousFrameColor)
	{
		const SsrImage image{ RunSsr(SsrScene{}) };
		ASSERT_EQ(image.size, 128u) << "SSR term が作られない";
		EXPECT_GT(VerifyMirrorFloorColors(image), 20u) << "検証対象の床ピクセルが少なすぎる(シーン合成の破れ)";
	}

	// r.SSR.Denoiser 1(SsrDenoise.slang・RenderPipeline.md §2-1-m): 鏡面は denoiser を素通りする(空間フィルタは粗さ 0 を除外・テンポラルは静止で恒等)ので
	// 従来と同じ鏡像の色になるはず。履歴 3 枚(分散 / 法線 / 深度)の配線と 3 CS の実行の確認。
	TEST_F(SsrPassTest, DenoiserMirrorFloorReflectsWallFromPreviousFrameColor)
	{
		const SsrImage image{ RunSsr(SsrScene{ .denoiser = true }) };
		ASSERT_EQ(image.size, 128u) << "SSR term が作られない";
		EXPECT_GT(VerifyMirrorFloorColors(image), 20u) << "検証対象の床ピクセルが少なすぎる(シーン合成の破れ)";
	}

	// 比較用の FFX SSSR の階層走査(r.SSR.TraceKernel 1。RenderPipeline.md §2-1-n)でも、鏡の床は壁を前フレームの色で映す。
	TEST_F(SsrPassTest, FfxTraceKernelMirrorFloorReflectsWallFromPreviousFrameColor)
	{
		const SsrImage image{ RunSsr(SsrScene{ .traceKernel = 1 }) };
		ASSERT_EQ(image.size, 128u) << "SSR term が作られない";
		EXPECT_GT(VerifyMirrorFloorColors(image), 20u) << "検証対象の床ピクセルが少なすぎる(シーン合成の破れ)";
	}

	TEST_F(SsrPassTest, OutputsAreFiniteNonNegativeAndConfidenceInRange)
	{
		struct Case final { const char* name; SsrScene scene; };
		const Case cases[]{
			{ "鏡・壁あり", SsrScene{} },
			{ "粗さ 0.3・確率的", SsrScene{ .roughness = 0.3f, .stochastic = true } },
			{ "粗さ 0.55(フェード帯)", SsrScene{ .roughness = 0.55f } },
			{ "粗さ 0.03・確率的(pdf の上限)", SsrScene{ .roughness = 0.03f, .stochastic = true } },
			{ "壁なし(空へ抜ける)", SsrScene{ .wall = false } },
			{ "denoiser・粗さ 0.3・確率的", SsrScene{ .roughness = 0.3f, .stochastic = true, .denoiser = true } },
			{ "denoiser・鏡", SsrScene{ .denoiser = true } },
			{ "denoiser・壁なし", SsrScene{ .wall = false, .denoiser = true } },
			{ "FFX 走査・粗さ 0.3・確率的", SsrScene{ .roughness = 0.3f, .stochastic = true, .traceKernel = 1 } },
			{ "FFX 走査・壁なし", SsrScene{ .wall = false, .traceKernel = 1 } },
		};
		for (const Case& c : cases)
		{
			const SsrImage image{ RunSsr(c.scene) };
			ASSERT_GT(image.size, 0u) << c.name << ": SSR term が作られない";
			const uint32_t nonFinite{ CountNonFinite(image.rgba.data(), image.rgba.size()) };
			const uint32_t negative{ CountNegative(image.rgba.data(), image.rgba.size()) };
			uint32_t confidenceOutOfRange{ 0 };
			for (size_t i = 3; i < image.rgba.size(); i += 4)
			{
				confidenceOutOfRange += image.rgba[i] > 1.0f + 1.0e-3f ? 1u : 0u;
			}
			std::printf("[ssr numeric] %s: NaN・Inf %u / 負値 %u / 信頼度 > 1 %u\n", c.name, nonFinite, negative, confidenceOutOfRange);
			EXPECT_EQ(nonFinite, 0u) << c.name << ": SSR term に NaN / Inf";
			EXPECT_EQ(negative, 0u) << c.name << ": SSR term に負値";
			EXPECT_EQ(confidenceOutOfRange, 0u) << c.name << ": 信頼度が 1 を超える";
		}
	}

	TEST_F(SsrPassTest, SkyOnlyFloorHasNoFalseHits)
	{
		// 床 + 空(深度 0)だけ。床の反射はすべて空へ抜ける = どこにも当たらない。誤ヒットは床に空でない何かを映す。
		const SsrImage image{ RunSsr(SsrScene{ .wall = false }) };
		ASSERT_GT(image.size, 0u);
		float maxConfidence{ 0.0f };
		for (size_t i = 3; i < image.rgba.size(); i += 4) { maxConfidence = (std::max)(maxConfidence, image.rgba[i]); }
		std::printf("[ssr sky] 最大の信頼度 %.4f\n", maxConfidence);
		EXPECT_LT(maxConfidence, 0.01f) << "空へ抜ける反射に誤ヒットがある";
	}

	namespace
	{
		/** 確実に当たる領域(鏡像の UV が画面端のフェード帯 0.07 から十分内側の床の画素)での信頼度の抜けと孤立外れ値。 */
		struct MirrorHoleStats final
		{
			uint32_t region{ 0 };
			uint32_t holes{ 0 };
			uint32_t confidenceOutliers{ 0 };
		};

		MirrorHoleStats CountMirrorHoles(const SsrImage& image)
		{
			MirrorHoleStats stats{};
			std::vector<float> confidence(static_cast<size_t>(image.size) * image.size, 1.0f); // 領域外は 1(輪郭は外れ値に数えない)
			for (uint32_t py{ 0 }; py < image.size; ++py)
			{
				for (uint32_t px{ 0 }; px < image.size; ++px)
				{
					float u, v;
					const bool inside{ ExpectedMirrorHitUv(px, py, image.size, u, v) && u > 0.15f && u < 0.85f && v > 0.15f && v < 0.85f };
					const float* term{ image.At(px, py) };
					if (!inside)
					{
						continue;
					}
					++stats.region;
					stats.holes += term[3] < 0.9f ? 1u : 0u;
					confidence[static_cast<size_t>(py) * image.size + px] = term[3];
				}
			}
			stats.confidenceOutliers = CountIsolatedOutliers(confidence.data(), image.size, image.size, 0.2f, 0.0f);
			return stats;
		}
	}

	TEST_F(SsrPassTest, MirrorReflectionHasNoHolesOrIsolatedOutliers)
	{
		const SsrImage image{ RunSsr(SsrScene{}) };
		ASSERT_GT(image.size, 0u);
		const MirrorHoleStats stats{ CountMirrorHoles(image) };
		std::printf("[ssr holes] 領域 %u 画素 / 信頼度の抜け %u / 信頼度の孤立外れ値 %u\n", stats.region, stats.holes, stats.confidenceOutliers);
		EXPECT_GT(stats.region, 500u) << "前提: 検証する領域が十分ある";
		EXPECT_EQ(stats.holes, 0u) << "当たるはずの床の反射に穴(信頼度の抜け)がある";
		EXPECT_EQ(stats.confidenceOutliers, 0u) << "信頼度に孤立した外れ値(画素の欠け)がある";
	}

	// 2 冪でない解像度。Hi-Z は 2 冪へ縮めた格子(270 → 256 セル = 1 セル 1.0547 テクセル。1080p の縦と同じ比)で、
	// セル境界がテクセル境界と揃わない。走査の開始で Hi-Z のセルだけ抜けると発射元テクセルの中に残り、浅い角度で見る
	// 床が自分自身に当たって背面ヒット棄却で抜け、反射がずれの位相の周期(約 18 行)で横縞に途切れていた
	// (HiZTrace.slang の TraceHiZ。2 冪の解像度ではセルがちょうど 2 テクセルで揃うので上のテストでは起きない)。
	TEST_F(SsrPassTest, MirrorReflectionHasNoHolesAtNonPowerOfTwoResolution)
	{
		SsrScene scene{};
		scene.size = 270;
		const SsrImage image{ RunSsr(scene) };
		ASSERT_GT(image.size, 0u);
		const MirrorHoleStats stats{ CountMirrorHoles(image) };
		std::printf("[ssr holes npot] 領域 %u 画素 / 信頼度の抜け %u / 信頼度の孤立外れ値 %u\n", stats.region, stats.holes, stats.confidenceOutliers);
		EXPECT_GT(stats.region, 2000u) << "前提: 検証する領域が十分ある";
		EXPECT_EQ(stats.holes, 0u) << "2 冪でない解像度で床の反射に穴(自己交差で横縞)がある";
		EXPECT_EQ(stats.confidenceOutliers, 0u) << "信頼度に孤立した外れ値(画素の欠け)がある";
	}

	// denoiser の分類(RenderPipeline.md §2-1-m): 2×2 に 1 本(r.SSR.Denoiser.SamplesPerQuad 1。平面の判定なし)+ 前フレームの分散が
	// 閾値を超えた画素に 1 本。分散の追加を切ると(閾値 負)粗い床のレイは全画素の 1/4 前後、分散の追加を入れる(閾値 0)と増える。
	// 鏡面(粗さ ≈ 0)は denoiser を通らないので常に全画素。
	TEST_F(SsrPassTest, DenoiserClassifyTracesOneRayPerQuadPlusVarianceGuidedRays)
	{
		SsrScene scene{};
		scene.roughness = 0.4f;
		scene.stochastic = true;
		scene.quadShare = false; // 従来の共有は切って全画素の本数を測る
		const SsrImage perPixel{ RunSsr(scene) };
		scene.denoiser = true;
		scene.denoiserVarianceThreshold = -1.0f;
		const SsrImage quadOnly{ RunSsr(scene) };
		scene.denoiserVarianceThreshold = 0.0f;
		const SsrImage varianceGuided{ RunSsr(scene) };
		ASSERT_EQ(perPixel.size, 128u);
		ASSERT_EQ(quadOnly.size, 128u);
		ASSERT_EQ(varianceGuided.size, 128u);
		std::printf("[ssr denoiser classify] レイ 全画素 %u / 2×2 に 1 本 %u / + 分散 %u\n", perPixel.rayCount, quadOnly.rayCount, varianceGuided.rayCount);
		EXPECT_GT(quadOnly.rayCount, 0u);
		EXPECT_LT(quadOnly.rayCount, perPixel.rayCount * 3 / 10) << "denoiser の分類で 2×2 に 1 本になっていない";
		EXPECT_GE(quadOnly.rayCount, perPixel.rayCount / 5) << "2×2 に 1 本より少ない(要る画素を落としている)";
		EXPECT_GE(varianceGuided.rayCount, quadOnly.rayCount) << "分散で追加するレイが 2×2 に 1 本より少ない";
		EXPECT_LE(varianceGuided.rayCount, perPixel.rayCount) << "分散の追加で全画素より多い";

		// 鏡面の床は denoiser でも全画素(粗さ 0 の分散は 0 で履歴の分散も立たない)。
		SsrScene mirror{};
		mirror.denoiser = true;
		mirror.quadShare = false;
		const SsrImage mirrorDenoiser{ RunSsr(mirror) };
		mirror.denoiser = false;
		const SsrImage mirrorLegacy{ RunSsr(mirror) };
		std::printf("[ssr denoiser classify] 鏡 denoiser %u / 従来 %u\n", mirrorDenoiser.rayCount, mirrorLegacy.rayCount);
		EXPECT_EQ(mirrorDenoiser.rayCount, mirrorLegacy.rayCount) << "鏡面のレイを 2×2 で共有している";
	}

	// 粗い面は 2×2 で 1 本のレイを共有する(r.SSR.QuadShareRoughness。トレースの本数を減らす)。共有しても見た目
	// (床の反射の色と信頼度)が全画素トレースと変わらないこと。粗さ 0.4 のローブは広く、resolve が近傍のレイを
	// 粗さに比例した半径で再利用するので、隣の画素から飛ばしたレイとの差は平均に埋もれる。
	TEST_F(SsrPassTest, QuadSharedRaysMatchPerPixelRaysOnRoughFloor)
	{
		SsrScene scene{};
		scene.roughness = 0.4f;
		scene.stochastic = true;
		const SsrImage shared{ RunSsr(scene) };
		scene.quadShare = false;
		const SsrImage perPixel{ RunSsr(scene) };
		ASSERT_EQ(shared.size, 128u);
		ASSERT_EQ(perPixel.size, 128u);
		// 共有は実際に効いている(粗い床と壁は 1 枚の平面 = 2×2 で 1 本 → 全画素の 1/4 前後)。
		std::printf("[ssr quad share] レイ 共有 %u / 全画素 %u\n", shared.rayCount, perPixel.rayCount);
		EXPECT_GT(shared.rayCount, 0u);
		EXPECT_LT(shared.rayCount, perPixel.rayCount * 4 / 10) << "粗い平面なのに 2×2 の共有でレイが減っていない";

		double sumShared[4]{}, sumPerPixel[4]{};
		uint32_t count{ 0 };
		for (uint32_t py{ shared.size * 3 / 4 }; py < shared.size - 4; ++py)
		{
			for (uint32_t px{ 16 }; px < shared.size - 16; ++px)
			{
				float u, v;
				if (!ExpectedMirrorHitUv(px, py, shared.size, u, v) || u < 0.15f || u > 0.85f || v < 0.15f || v > 0.85f)
				{
					continue;
				}
				for (uint32_t c{ 0 }; c < 4; ++c)
				{
					ASSERT_TRUE(std::isfinite(shared.At(px, py)[c]));
					sumShared[c] += shared.At(px, py)[c];
					sumPerPixel[c] += perPixel.At(px, py)[c];
				}
				++count;
			}
		}
		ASSERT_GT(count, 500u) << "前提: 検証する床の領域が十分ある";
		for (uint32_t c{ 0 }; c < 4; ++c)
		{
			const double a{ sumShared[c] / count };
			const double b{ sumPerPixel[c] / count };
			std::printf("[ssr quad share] ch%u 共有 %.4f / 全画素 %.4f\n", c, a, b);
			EXPECT_NEAR(a, b, 0.03) << "ch" << c << ": 2×2 で共有すると床の反射の平均が変わる";
		}
		EXPECT_GT(sumShared[3] / count, 0.3) << "前提: 粗い床にも反射が当たっている";
	}

	// 近接した平行な別の面(深度 3% の段差)の境界をまたぐ 2×2 では、レイを共有しない(片方の面の交点・信頼度を
	// もう片方へ複製すると、境界で反射が漏れる / 欠ける)。段差の列(2×2 の境界をまたぐ奇数列)にかかる壁の 2×2 は
	// 全画素トレースになる = 段差なしよりレイが「またぐ 2×2 の数 × 3」以上増える。
	TEST_F(SsrPassTest, QuadSharingDoesNotCrossNearbyParallelSurfaces)
	{
		SsrScene scene{};
		scene.roughness = 0.4f;
		const SsrImage flat{ RunSsr(scene) };
		scene.wallStep = 0.97f;
		const SsrImage stepped{ RunSsr(scene) };
		ASSERT_EQ(flat.size, 128u);
		ASSERT_EQ(stepped.size, 128u);

		// 段差をまたぐ 2×2(列 size/2 と size/2+1 の組)のうち、4 画素とも壁の行の数。
		uint32_t straddlingQuads{ 0 };
		const uint32_t px{ scene.size / 2 };
		for (uint32_t py{ 0 }; py + 1 < scene.size; py += 2)
		{
			bool allWall{ true };
			for (uint32_t k{ 0 }; k < 4; ++k)
			{
				const uint32_t x{ px + (k & 1u) };
				const Ray d{ PixelRay(x, py + (k >> 1), scene.size) };
				const float tFloor{ d.y < 0.0f ? kFloorY / d.y : 1.0e9f };
				const float tWall{ WallZ(scene, x, py + (k >> 1)) / d.z };
				allWall = allWall && tWall < tFloor;
			}
			straddlingQuads += allWall ? 1u : 0u;
		}
		std::printf("[ssr quad edge] レイ 段差なし %u / 段差あり %u / またぐ 2×2 %u\n", flat.rayCount, stepped.rayCount, straddlingQuads);
		ASSERT_GT(straddlingQuads, 10u) << "前提: 段差をまたぐ壁の 2×2 が十分ある";
		EXPECT_GE(stepped.rayCount, flat.rayCount + straddlingQuads * 3) << "近接した別の面の境界で 2×2 のレイを共有している";
	}

	// 2×2 のうち右下の 1 画素だけが別の面(全 2×2 で右下だけ 1.5% 手前)でも共有しない。1.5% は 4 隅の平面性の検査
	// (許容 2%)を**通る**段差で、捕まえるのは右下を頂点とする三角形の幾何法線だけ(3 隅だけで法線を求めると共有してしまう)。
	// 壁の 2×2 はすべて全画素トレース = レイが「壁の 2×2 の数 × 3」以上増える。
	TEST_F(SsrPassTest, QuadSharingDoesNotCrossASingleCornerPixelSurface)
	{
		SsrScene scene{};
		scene.roughness = 0.4f;
		const SsrImage flat{ RunSsr(scene) };
		scene.wallStep = 0.985f;
		scene.wallStepCorners = true;
		const SsrImage cornered{ RunSsr(scene) };
		ASSERT_EQ(flat.size, 128u);
		ASSERT_EQ(cornered.size, 128u);

		uint32_t wallQuads{ 0 };
		for (uint32_t py{ 0 }; py + 1 < scene.size; py += 2)
		{
			for (uint32_t px{ 0 }; px + 1 < scene.size; px += 2)
			{
				bool allWall{ true };
				for (uint32_t k{ 0 }; k < 4; ++k)
				{
					const Ray d{ PixelRay(px + (k & 1u), py + (k >> 1), scene.size) };
					const float tFloor{ d.y < 0.0f ? kFloorY / d.y : 1.0e9f };
					allWall = allWall && kWallZ / d.z < tFloor;
				}
				wallQuads += allWall ? 1u : 0u;
			}
		}
		std::printf("[ssr quad corner] レイ 段差なし %u / 右下だけ段差 %u / 壁の 2×2 %u\n", flat.rayCount, cornered.rayCount, wallQuads);
		ASSERT_GT(wallQuads, 100u) << "前提: 壁の 2×2 が十分ある";
		EXPECT_GE(cornered.rayCount, flat.rayCount + wallQuads * 3 * 9 / 10) << "右下の 1 画素だけ別の面の 2×2 でレイを共有している";
	}

	TEST_F(SsrPassTest, ScreenEdgeFadeHasNoStepsReversalsOrKinks)
	{
		// 床の 1 行を中央から左端へ走査する。鏡像の UV(u)は単調に 0 へ近づき、信頼度は画面端のフェード(u < 0.07)で 1 → 0 へ下がる。
		// 線形のフェードは u = 0.07 で傾きが折れ、反射の縁に明暗の筋(マッハバンド)が出る。フェード幅が 1 画素ぶん以上の
		// 標本を持つよう 512 px で撮る。
		constexpr uint32_t kSize{ 512 };
		const SsrImage image{ RunSsr(SsrScene{ .size = kSize }) };
		ASSERT_GT(image.size, 0u);
		// 鏡像の v が中ほど(上下の端のフェードに掛からない)の床の行。
		uint32_t row{ 0 };
		for (uint32_t py{ kSize - 1 }; py > kSize / 2; --py)
		{
			float u, v;
			if (ExpectedMirrorHitUv(kSize / 2, py, kSize, u, v) && v > 0.4f && v < 0.6f)
			{
				row = py;
				break;
			}
		}
		ASSERT_GT(row, 0u) << "前提: 鏡像が画面の中ほどに来る床の行がある";
		std::vector<float> profile{};
		float firstU{ 0.0f };
		float lastU{ 0.0f };
		for (int32_t px{ static_cast<int32_t>(kSize / 2) }; px >= 0; --px)
		{
			float u, v;
			if (!ExpectedMirrorHitUv(static_cast<uint32_t>(px), row, kSize, u, v) || u < 0.0f)
			{
				break;
			}
			if (profile.empty()) { firstU = u; }
			lastU = u;
			profile.push_back(image.At(static_cast<uint32_t>(px), row)[3]);
		}
		ASSERT_GT(profile.size(), 40u) << "前提: 走査線が十分長い";
		const ScanlineSmoothness s{ MeasureScanline(profile, -1, 0.02f) };
		// 物差し: フェード(u 0.07 → 0)を線形に分けたときの 1 歩の変化。
		const float uPerPixel{ (firstU - lastU) / static_cast<float>(profile.size() - 1) };
		const float linearStep{ uPerPixel / 0.07f };
		std::printf("[ssr edge] 行 %u・%zu 画素(u %.3f → %.3f): 最大の段 %.4f / 線形の 1 歩 %.4f / 最大の折れ %.4f(折れ/段 = %.3f)/ 逆転 %u / 端の信頼度 %.3f\n",
			row, profile.size(), firstU, lastU, s.maxStep, linearStep, s.maxKink, s.maxKink / (std::max)(s.maxStep, 1.0e-9f), s.reversals, profile.back());
		ASSERT_EQ(s.nonFinite, 0u);
		EXPECT_GT(profile.front(), 0.9f) << "前提: 画面の中ほどの鏡像は信頼度 1";
		EXPECT_LT(profile.back(), 0.15f) << "画面端で信頼度が下がらない";
		EXPECT_EQ(s.reversals, 0u) << "画面端へ向かって信頼度が戻る(穴・ちらつき)";
		EXPECT_LT(s.maxStep, 2.5f * linearStep) << "画面端のフェードに段がある";
		EXPECT_LT(s.maxKink, 0.4f * s.maxStep) << "画面端のフェードで傾きが折れる(マッハバンドの原因)";
	}

	TEST_F(SsrPassTest, RoughnessFadeIsMonotonicWithoutSteps)
	{
		// 粗さの上限(r.SSR.MaxRoughness 既定 0.6)の手前 0.48 → 0.6 で信頼度を 1 → 0 へフェードする。確実に当たる領域の
		// 信頼度の平均を粗さの関数として測り、単調・段なしであることを見る(上限でハードカットするとポップする)。
		std::vector<float> profile{};
		std::vector<float> roughnesses{};
		for (uint32_t i = 0; i <= 18; ++i)
		{
			roughnesses.push_back(0.42f + 0.01f * static_cast<float>(i)); // 0.42 … 0.60
		}
		for (const float roughness : roughnesses)
		{
			const SsrImage image{ RunSsr(SsrScene{ .roughness = roughness }) };
			ASSERT_GT(image.size, 0u);
			double sum{ 0.0 };
			uint32_t count{ 0 };
			for (uint32_t py{ 0 }; py < image.size; ++py)
			{
				for (uint32_t px{ 0 }; px < image.size; ++px)
				{
					float u, v;
					if (ExpectedMirrorHitUv(px, py, image.size, u, v) && u > 0.15f && u < 0.85f && v > 0.15f && v < 0.85f)
					{
						sum += image.At(px, py)[3];
						++count;
					}
				}
			}
			profile.push_back(count == 0 ? 0.0f : static_cast<float>(sum / count));
		}
		const ScanlineSmoothness s{ MeasureScanline(profile, -1, 0.01f) };
		std::printf("[ssr roughness] 粗さ 0.42 → 0.60: 信頼度 %.3f → %.3f / 最大の段 %.3f / 逆転 %u\n",
			profile.front(), profile.back(), s.maxStep, s.reversals);
		ASSERT_EQ(s.nonFinite, 0u);
		EXPECT_GT(profile.front(), 0.9f) << "フェードの手前は信頼度 1";
		EXPECT_LT(profile.back(), 0.05f) << "上限で信頼度 0";
		EXPECT_EQ(s.reversals, 0u) << "粗さを上げて信頼度が戻る";
		// smoothstep(0.48, 0.6) を 0.01 刻みで引いたときの最大の 1 歩 ≈ 0.125(8bit の粗さの量子化で少し揺れる)。
		EXPECT_LT(s.maxStep, 0.2f) << "粗さのフェードに段がある(ハードカット?)";
	}
}
