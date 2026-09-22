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

#include <cmath>
#include <cstring>
#include <memory>
#include <vector>

// SSR(Hi-Z トレース + resolve + テンポラル)の実 GPU 検証。解析的な「鏡の床 + 色付きの壁」を
// 深度/法線として合成し、ミラーモード(r.SSR.Stochastic 0 = 決定的)でトレースした反射色が、
// CPU で解いた鏡像の期待位置の色(前フレームカラー = UV グラデーション)と一致することを見る。
// 前フレーム色は 2 フレーム実行(frame0 = 履歴 capture のみ / frame1 = 本番)で供給する。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };          // 正方(aspect 1)
		constexpr float kNear{ 0.1f };
		constexpr float kFovY{ 1.0471976f };      // 60°
		constexpr float kFloorY{ -1.0f };         // 床平面(法線 +Y・ミラー)
		constexpr float kWallZ{ -6.0f };          // 壁平面(法線 +Z・カメラ向き)

		class SsrPassTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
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
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** RGBA16F/R32F/RG16F テクスチャを CPU データからアップロードして SrvCompute 状態にする。 */
			[[nodiscard]] rhi::TextureHandle CreateFilled(rhi::TextureFormat format, const char8_t* name,
				const void* texels, uint32_t bytesPerPixel)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"SsrTestStaging" }) };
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
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				_stagingTrash.push_back(texture);
				return texture;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::vector<rhi::TextureHandle> _stagingTrash{};
		};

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
		[[nodiscard]] Ray PixelRay(uint32_t px, uint32_t py)
		{
			const float tanHalf{ std::tan(kFovY * 0.5f) };
			const float ndcX{ (static_cast<float>(px) + 0.5f) / kSize * 2.0f - 1.0f };
			const float ndcY{ 1.0f - (static_cast<float>(py) + 0.5f) / kSize * 2.0f };
			return Ray{ ndcX * tanHalf, ndcY * tanHalf, -1.0f };
		}

		/** UV グラデーション(前フレーム色として使うパターン)。 */
		[[nodiscard]] void GradientColor(float u, float v, float& r, float& g, float& b)
		{
			r = u;
			g = v;
			b = 0.25f;
		}
	}

	TEST_F(SsrPassTest, MirrorFloorReflectsWallFromPreviousFrameColor)
	{
		// ---- 解析シーンを G-Buffer 相当のテクスチャへ合成(depth は R32F 代用 = SsrPass は Load のみ)。 ----
		std::vector<float> depthData(kSize * kSize);
		std::vector<uint16_t> normalData(kSize * kSize * 2);
		std::vector<uint8_t> rmData(kSize * kSize * 4, 0);       // roughness=0(ミラー)
		std::vector<uint16_t> colorData(kSize * kSize * 4);

		for (uint32_t py{ 0 }; py < kSize; ++py)
		{
			for (uint32_t px{ 0 }; px < kSize; ++px)
			{
				const Ray d{ PixelRay(px, py) };
				// 床(y=kFloorY・d.y<0)と壁(z=kWallZ)の近い方。viewZ = -hit.z(前方 -Z)。
				float tFloor{ d.y < 0.0f ? kFloorY / d.y : 1.0e9f };
				float tWall{ kWallZ / d.z };
				float nx{ 0.0f }, ny{ 0.0f }, nz{ 0.0f };
				float t;
				if (tFloor < tWall)
				{
					t = tFloor;
					ny = 1.0f;
				}
				else
				{
					t = tWall;
					nz = 1.0f;
				}
				const float viewZ{ -d.z * t };
				depthData[py * kSize + px] = kNear / viewZ; // reverse-Z 無限遠の格納形

				float ou, ov;
				OctEncode(nx, ny, nz, ou, ov);
				normalData[(py * kSize + px) * 2 + 0] = FloatToHalf(ou);
				normalData[(py * kSize + px) * 2 + 1] = FloatToHalf(ov);

				float r, g, b;
				GradientColor((static_cast<float>(px) + 0.5f) / kSize, (static_cast<float>(py) + 0.5f) / kSize, r, g, b);
				colorData[(py * kSize + px) * 4 + 0] = FloatToHalf(r);
				colorData[(py * kSize + px) * 4 + 1] = FloatToHalf(g);
				colorData[(py * kSize + px) * 4 + 2] = FloatToHalf(b);
				colorData[(py * kSize + px) * 4 + 3] = FloatToHalf(1.0f);
			}
		}

		const rhi::TextureHandle depthTex{ CreateFilled(rhi::TextureFormat::R32_Float, u8"SsrTestDepth",
			depthData.data(), 4) };
		const rhi::TextureHandle normalTex{ CreateFilled(rhi::TextureFormat::R16G16_Float, u8"SsrTestNormal",
			normalData.data(), 4) };
		const rhi::TextureHandle rmTex{ CreateFilled(rhi::TextureFormat::R8G8B8A8_Unorm, u8"SsrTestRm",
			rmData.data(), 4) };
		const rhi::TextureHandle colorTex{ CreateFilled(rhi::TextureFormat::R16G16B16A16_Float, u8"SsrTestColor",
			colorData.data(), 8) };

		// ミラーモード(決定的)で検証する。
		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.SSR.Stochastic 0");

		SsrPass ssr{ *_device, *_shaders, *_psoCache };
		// 履歴は view 状態(ViewportHistory)所有の設計 — テストではフレームを跨ぐ実体をここで持つ。
		HistoryTexture colorHistory{ *_device, u8"SsrColorHistory", rhi::PipelineAccess::SrvCompute };
		HistoryTexture ssrHistory{ *_device, u8"SsrHistory", rhi::PipelineAccess::SrvCompute };
		constexpr uint32_t kRowPitch{ kSize * 8 };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kRowPitch * kSize,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"SsrTestReadback" }) };

		RGTextureHandle lastTerm{};
		for (uint32_t frame{ 0 }; frame < 3; ++frame)
		{
			_device->BeginFrame();
			RenderView view{};
			view.SetDimensions(kSize, kSize);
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

			const RGTextureHandle term{ ssr.AddPasses(graph, view, inputs, kSize, kSize, colorHistory, ssrHistory) };
			if (frame == 0)
			{
				EXPECT_FALSE(term.IsValid()) << "初回は前フレーム色が無い = SSR term なし";
			}
			else
			{
				EXPECT_TRUE(term.IsValid());
			}
			ssr.AddSceneColorCapture(graph, colorHandle, kSize, kSize, colorHistory); // AddPasses と対(履歴 cur の書き込み契約)

			if (term.IsValid())
			{
				struct ReadbackData
				{
					RGTextureSRV term{};
				};
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"SsrTestReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst,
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
				lastTerm = term;
			}

			graph.Compile();
			_device->WaitCpu(graph.Execute());
			_device->EndFrame();
		}
		_device->WaitIdle();
		(void)console.Execute(u8"r.SSR.Stochastic 1"); // 既定へ戻す

		ASSERT_TRUE(lastTerm.IsValid());
		const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		const auto readTerm = [&](uint32_t px, uint32_t py, float out[4])
		{
			const uint16_t* texel{ reinterpret_cast<const uint16_t*>(mapped + py * kRowPitch + px * 8) };
			for (int c{ 0 }; c < 4; ++c)
			{
				// half → float(正の通常数のみで足りる)
				const uint16_t h{ texel[c] };
				const uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1F) };
				const uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FF) };
				out[c] = exponent == 0 ? 0.0f
					: std::ldexp(1.0f + static_cast<float>(mantissa) / 1024.0f, static_cast<int>(exponent) - 15);
			}
		};

		// ---- CPU リファレンス: 床ピクセルの鏡像を解き、壁ヒットの UV グラデーションと比較する。 ----
		const float tanHalf{ std::tan(kFovY * 0.5f) };
		uint32_t verified{ 0 };
		for (uint32_t py{ kSize * 3 / 4 }; py < kSize - 8; py += 8)
		{
			for (uint32_t px{ 16 }; px < kSize - 16; px += 8)
			{
				const Ray d{ PixelRay(px, py) };
				if (d.y >= 0.0f || kFloorY / d.y >= kWallZ / d.z)
				{
					continue; // 床ではない
				}
				const float t{ kFloorY / d.y };
				const float hx{ d.x * t }, hy{ kFloorY }, hz{ d.z * t };
				// ミラー反射(床法線 +Y): r = (d.x, -d.y, d.z)。壁 z=kWallZ との交点。
				const float t2{ (kWallZ - hz) / d.z };
				if (t2 <= 0.0f)
				{
					continue;
				}
				const float qx{ hx + d.x * t2 }, qy{ hy - d.y * t2 }, qz{ kWallZ };
				// 射影 → uv(視線 -Z・aspect 1)。
				const float u{ (qx / -qz) / tanHalf * 0.5f + 0.5f };
				const float v{ 0.5f - (qy / -qz) / tanHalf * 0.5f };
				if (u < 0.1f || u > 0.9f || v < 0.1f || v > 0.9f)
				{
					continue; // 画面端フェード帯は除外
				}
				float expectedR, expectedG, expectedB;
				GradientColor(u, v, expectedR, expectedG, expectedB);

				float term[4];
				readTerm(px, py, term);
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
		EXPECT_GT(verified, 20u) << "検証対象の床ピクセルが少なすぎる(シーン合成の破れ)";

		_device->DestroyBuffer(readback);
		for (const rhi::TextureHandle texture : _stagingTrash)
		{
			_device->DestroyTexture(texture);
		}
	}
}
