#include "Hair/HairCompositePass.h"
#include "Hair/HairRasterPass.h"
#include "Hair/HairThickPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderer/Pipeline/SceneTextures.h> // kGBufferDepthFormat
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// 髪の太い毛のハードウェア経路(Passes/HairThick.slang)と、速度の出力(Passes/HairComposite.slang の PsHairCompositeVelocity)の
// GPU 検証(Docs/Design/StrandHair.md §4.5 / §4.6)。シーンの色・深度・速度に見立てたターゲットへ描いて読み戻す。
namespace zen::test
{
	namespace
	{
		constexpr float kNear{ 0.1f };
		constexpr float kFovY{ 1.0471976f }; // 60°
		constexpr uint32_t kSize{ 64 };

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
			const float width, const float z, const uint32_t pointIndex = 0, const bool root = true, const bool tip = true)
		{
			HairScreenSegment s{};
			s.p0[0] = x0; s.p0[1] = y0;
			s.p1[0] = x1; s.p1[1] = y1;
			s.z0 = z; s.z1 = z;
			s.width = width;
			s.packed = HairScreenSegment::Pack(pointIndex, root, tip, 255);
			return s;
		}

		[[nodiscard]] Matrix44f Translation(const float x, const float y, const float z)
		{
			return Matrix44f::FromColumns(Vector4f{ 1.0f, 0.0f, 0.0f, 0.0f }, Vector4f{ 0.0f, 1.0f, 0.0f, 0.0f },
				Vector4f{ 0.0f, 0.0f, 1.0f, 0.0f }, Vector4f{ x, y, z, 1.0f });
		}

		/** シーンに見立てたターゲット(テストのグラフの中で作って 0 でクリアする)。 */
		struct SceneTargets final
		{
			RGTextureHandle color{};    // RGBA16F
			RGTextureHandle depth{};    // D32(reverse-Z。0 = 無限遠)
			RGTextureHandle velocity{}; // RG16F
		};

		struct Image final
		{
			std::vector<float> color{};    // rgba × 画素
			std::vector<float> velocity{}; // xy × 画素

			[[nodiscard]] float Color(const uint32_t x, const uint32_t y, const uint32_t c) const
			{
				return color[(static_cast<size_t>(y) * kSize + x) * 4 + c];
			}
			[[nodiscard]] float Velocity(const uint32_t x, const uint32_t y, const uint32_t c) const
			{
				return velocity[(static_cast<size_t>(y) * kSize + x) * 2 + c];
			}
			/** 赤の合計(白い毛を描いた画素の数を数えるのに使う)。 */
			[[nodiscard]] double RedSum() const
			{
				double sum{ 0.0 };
				for (size_t i{ 0 }; i < color.size(); i += 4) { sum += color[i]; }
				return sum;
			}
		};

		class HairThickPassTest : public ::testing::Test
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
				_thick = std::make_unique<HairThickPass>(*_device, *_shaders, *_psoCache);
				_composite = std::make_unique<HairCompositePass>(*_device, *_shaders, *_psoCache);
				_raster = std::make_unique<HairRasterPass>(*_device, *_shaders, *_psoCache);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_thick.reset();
				_composite.reset();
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

			/** 線分の列を GPU バッファへ上げ、グラフへ取り込む(頂点シェーダとコンピュートの両方から読める状態)。 */
			[[nodiscard]] RGBufferHandle ImportSegments(RenderGraph& graph, const std::vector<HairScreenSegment>& segments)
			{
				const size_t bytes{ (std::max)(segments.size(), size_t{ 1 }) * sizeof(HairScreenSegment) };
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairThickTestSegments" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"HairThickTestSegmentStaging" }) };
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
				return graph.ImportBuffer(u8"HairThickTestSegments", buffer, _device->GetBufferDesc(buffer),
					rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
			}

			/**
			* ターゲットを作って 0 でクリアし、build(graph, view, targets)でパスを積ませ、色と速度を読み戻す。
			* ビュー = 原点から −Z を見る 60° の透視(前フレームも同じ = カメラは止まっている)。
			*/
			template <typename TBuild>
			[[nodiscard]] Image Render(TBuild&& build)
			{
				const uint64_t colorRowPitch{ static_cast<uint64_t>(kSize) * 8 };
				const uint64_t velocityRowPitch{ static_cast<uint64_t>(kSize) * 4 };
				const rhi::BufferHandle colorReadback{ _device->CreateBuffer({ .sizeInBytes = colorRowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairThickTestColorReadback" }) };
				const rhi::BufferHandle velocityReadback{ _device->CreateBuffer({ .sizeInBytes = velocityRowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairThickTestVelocityReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(kFovY, 1.0f, kNear));
					view.SetPrevViewProj(view.GetViewProj());

					rhi::TextureDesc colorDesc{};
					colorDesc.width = kSize;
					colorDesc.height = kSize;
					colorDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
					colorDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
					rhi::TextureDesc velocityDesc{ colorDesc };
					velocityDesc.format = rhi::TextureFormat::R16G16_Float;
					rhi::TextureDesc depthDesc{ colorDesc };
					depthDesc.format = kGBufferDepthFormat;
					depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
					SceneTargets targets{};
					targets.color = graph.CreateTexture(u8"HairThickTestColor", colorDesc);
					targets.velocity = graph.CreateTexture(u8"HairThickTestVelocity", velocityDesc);
					targets.depth = graph.CreateTexture(u8"HairThickTestDepth", depthDesc);

					struct ClearData
					{
					};
					(void)graph.AddRasterPass<ClearData>(u8"HairThickTestClear",
						[&](RasterPassBuilder& builder, ClearData&)
						{
							(void)builder.UseColorTarget(graph.CreateRTV(targets.color), rhi::RenderTargetAction::Clear_Store);
							(void)builder.UseColorTarget(graph.CreateRTV(targets.velocity), rhi::RenderTargetAction::Clear_Store);
							(void)builder.UseDepthTarget(graph.CreateDSV(targets.depth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f, /*readOnly=*/false);
						},
						[](const RenderGraphRegistry&, const ClearData&, rhi::CommandContext&)
						{
						});

					build(graph, view, targets);

					const RGBufferHandle colorReadbackHandle{ graph.ImportBuffer(u8"HairThickTestColorReadback", colorReadback,
						rhi::BufferDesc{ .sizeInBytes = colorRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					const RGBufferHandle velocityReadbackHandle{ graph.ImportBuffer(u8"HairThickTestVelocityReadback", velocityReadback,
						rhi::BufferDesc{ .sizeInBytes = velocityRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV color{};
						RGTextureSRV velocity{};
					};
					graph.AddComputePass<CopyData>(u8"HairThickTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.color = builder.Read(graph.CreateSRV(targets.color), rhi::PipelineAccess::CopySrc);
							data.velocity = builder.Read(graph.CreateSRV(targets.velocity), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(colorReadbackHandle, rhi::PipelineAccess::CopyDst);
							(void)builder.Write(velocityReadbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[colorReadback, velocityReadback, color = targets.color, velocity = targets.velocity](
							const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(colorReadback, 0, registry.GetTexture(color), 0, 0);
							ctx.CopyTextureToBuffer(velocityReadback, 0, registry.GetTexture(velocity), 0, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				Image image{};
				image.color.resize(static_cast<size_t>(kSize) * kSize * 4);
				image.velocity.resize(static_cast<size_t>(kSize) * kSize * 2);
				const uint8_t* colorMapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(colorReadback)) };
				const uint8_t* velocityMapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(velocityReadback)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					const uint16_t* colorRow{ reinterpret_cast<const uint16_t*>(colorMapped + static_cast<size_t>(y) * colorRowPitch) };
					const uint16_t* velocityRow{ reinterpret_cast<const uint16_t*>(velocityMapped + static_cast<size_t>(y) * velocityRowPitch) };
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						for (uint32_t c{ 0 }; c < 4; ++c)
						{
							image.color[(static_cast<size_t>(y) * kSize + x) * 4 + c] = HalfToFloat(colorRow[x * 4 + c]);
						}
						for (uint32_t c{ 0 }; c < 2; ++c)
						{
							image.velocity[(static_cast<size_t>(y) * kSize + x) * 2 + c] = HalfToFloat(velocityRow[x * 2 + c]);
						}
					}
				}
				_device->DestroyBuffer(colorReadback);
				_device->DestroyBuffer(velocityReadback);
				return image;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<HairThickPass> _thick{};
			std::unique_ptr<HairCompositePass> _composite{};
			std::unique_ptr<HairRasterPass> _raster{};
			std::vector<rhi::BufferHandle> _buffers{};
		};
	}

	/**
	* しきい値以上の幅の線分だけを、不透明の四角形として描く: 幅 8・長さ 40 の水平な毛 = 320 画素が白になる。
	* しきい値を幅より上げると何も描かない(その毛はソフトウェアのラスタの受け持ち)。
	*/
	TEST_F(HairThickPassTest, DrawsOnlySegmentsAtOrAboveTheWidthThresholdAsOpaqueQuads)
	{
		ASSERT_TRUE(_thick->IsValid());
		const std::vector<HairScreenSegment> segments{
			MakeSegment(10.0f, 32.0f, 50.0f, 32.0f, 8.0f, 2.0f),
			MakeSegment(10.0f, 10.5f, 50.0f, 10.5f, 1.0f, 2.0f), // 細い毛(描かない)
		};
		const auto render = [&](const float minWidth)
		{
			return Render([&](RenderGraph& graph, const RenderView& view, const SceneTargets& targets)
				{
					const RGBufferHandle buffer{ ImportSegments(graph, segments) };
					_thick->AddPass(graph, view, buffer, static_cast<uint32_t>(segments.size()), RGBufferHandle{},
						targets.color, targets.depth, RGTextureHandle{}, minWidth, HairMotion{});
				});
		};
		const Image drawn{ render(4.0f) };
		EXPECT_NEAR(drawn.RedSum(), 8.0 * 40.0, 0.5);
		EXPECT_EQ(drawn.Color(30, 32, 0), 1.0f);
		EXPECT_EQ(drawn.Color(30, 28, 1), 1.0f) << "幅の端(中心から 3.5 画素)";
		EXPECT_EQ(drawn.Color(30, 27, 0), 0.0f) << "幅の外";
		EXPECT_EQ(drawn.Color(30, 10, 0), 0.0f) << "しきい値より細い毛を描いた";
		EXPECT_EQ(drawn.Color(9, 32, 0), 0.0f) << "ストランドの端は伸ばさない";

		const Image none{ render(16.0f) };
		EXPECT_EQ(none.RedSum(), 0.0);
	}

	/**
	* 太い毛は深度を書く: その後のソフトウェアのラスタで、奥の細い毛は隠れ、手前の細い毛は上に重なる。
	* 白の太い水平な毛(距離 2)に、赤の細い垂直な毛(幅 1)を交差させる。
	*/
	TEST_F(HairThickPassTest, ThickHairOccludesThinHairBehindItThroughTheDepthBuffer)
	{
		ASSERT_TRUE(_thick->IsValid());
		const auto render = [&](const float thinDistance)
		{
			// 点 0・1 = 白(太い毛)、点 2・3 = 赤(細い毛)。
			const std::vector<HairScreenSegment> segments{
				MakeSegment(10.0f, 32.0f, 50.0f, 32.0f, 8.0f, 2.0f, 0),
				MakeSegment(30.5f, 10.0f, 30.5f, 54.0f, 1.0f, thinDistance, 2),
			};
			const std::vector<float> pointColors{
				1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
				1.0f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 1.0f };
			return Render([&](RenderGraph& graph, const RenderView& view, const SceneTargets& targets)
				{
					const RGBufferHandle buffer{ ImportSegments(graph, segments) };
					const size_t colorBytes{ pointColors.size() * sizeof(float) };
					const rhi::BufferHandle colorBuffer{ _device->CreateBuffer({ .sizeInBytes = colorBytes,
						.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairThickTestColors" }) };
					_buffers.push_back(colorBuffer);
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = colorBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairThickTestColorStaging" }) };
					std::memcpy(_device->GetMappedAddress(staging), pointColors.data(), colorBytes);
					rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
					context->CopyBuffer(colorBuffer, 0, staging, 0, colorBytes);
					context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
					rhi::CommandContext* contexts[]{ context };
					_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
					_device->DestroyBuffer(staging);
					const RGBufferHandle colors{ graph.ImportBuffer(u8"HairThickTestColors", colorBuffer, _device->GetBufferDesc(colorBuffer),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };

					constexpr float kThickWidth{ 4.0f };
					_thick->AddPass(graph, view, buffer, static_cast<uint32_t>(segments.size()), colors,
						targets.color, targets.depth, RGTextureHandle{}, kThickWidth, HairMotion{});
					HairRasterSettings settings{};
					settings.thickWidth = kThickWidth;
					const HairRasterOutput raster{ _raster->AddPass(graph, view, buffer, static_cast<uint32_t>(segments.size()), colors,
						targets.depth, settings) };
					_composite->AddColor(graph, raster.color, targets.color);
				});
		};
		const Image behind{ render(3.0f) };
		EXPECT_EQ(behind.Color(30, 32, 1), 1.0f) << "奥の細い毛が、太い毛の上に出た";
		EXPECT_NEAR(behind.Color(30, 15, 0), 1.0f, 0.01f) << "太い毛の外では細い毛(赤)が見える";
		EXPECT_NEAR(behind.Color(30, 15, 1), 0.0f, 0.01f);
		EXPECT_EQ(behind.Color(20, 32, 2), 1.0f) << "太い毛は 1 回だけ描く(ソフトウェアのラスタは同じ毛を捨てる)";

		const Image front{ render(1.0f) };
		EXPECT_NEAR(front.Color(30, 32, 0), 1.0f, 0.01f);
		EXPECT_NEAR(front.Color(30, 32, 1), 0.0f, 0.01f) << "手前の細い毛(被覆 1 の赤)が太い毛を覆う";
	}

	/**
	* 速度: 髪の深度のある画素へ、インスタンスの剛体の動きから作った UV 差分を書く。
	* 距離 2 の毛を載せたインスタンスが +X へ 0.1 動いた(カメラは止まっている)→ NDC で 0.1 × (1 / tan 30°) / 2、UV でその半分。
	* 動いていなければ 0。髪の深度の無い画素(細い毛 1 本・髪の無い画素)は触らない。
	*/
	TEST_F(HairThickPassTest, VelocityFollowsTheRigidMotionOfTheInstanceWhereHairDepthIsWritten)
	{
		ASSERT_TRUE(_composite->IsValid());
		const std::vector<HairScreenSegment> segments{
			MakeSegment(10.0f, 32.0f, 50.0f, 32.0f, 4.0f, 2.0f), // 被覆 1 = 髪の深度を書く
			MakeSegment(10.0f, 10.5f, 50.0f, 10.5f, 0.3f, 2.0f), // 被覆 0.3 = 書かない
		};
		const auto render = [&](const Matrix44f& localToWorld, const Matrix44f& prevLocalToWorld)
		{
			return Render([&](RenderGraph& graph, const RenderView& view, const SceneTargets& targets)
				{
					const RGBufferHandle buffer{ ImportSegments(graph, segments) };
					const HairRasterOutput raster{ _raster->AddPass(graph, view, buffer, static_cast<uint32_t>(segments.size()),
						RGBufferHandle{}, RGTextureHandle{}, HairRasterSettings{}) };
					_composite->AddVelocity(graph, view, raster.depth, targets.velocity, MakeHairMotion(view, localToWorld, prevLocalToWorld));
				});
		};
		const Image still{ render(Translation(0.3f, 0.0f, 0.0f), Translation(0.3f, 0.0f, 0.0f)) };
		EXPECT_NEAR(still.Velocity(30, 32, 0), 0.0f, 1.0e-4f);
		EXPECT_NEAR(still.Velocity(30, 32, 1), 0.0f, 1.0e-4f);

		const float expected{ 0.1f * (1.0f / std::tan(kFovY * 0.5f)) / 2.0f * 0.5f };
		const Image moved{ render(Translation(0.1f, 0.0f, 0.0f), Matrix44f::Identity) };
		EXPECT_NEAR(moved.Velocity(30, 32, 0), expected, expected * 0.01f) << "右へ動いた = UV の x が増えた";
		EXPECT_NEAR(moved.Velocity(30, 32, 1), 0.0f, 1.0e-4f);
		EXPECT_NEAR(moved.Velocity(45, 33, 0), expected, expected * 0.01f);
		EXPECT_EQ(moved.Velocity(30, 10, 0), 0.0f) << "髪の深度を書かない画素(細い毛)の速度を書いた";
		EXPECT_EQ(moved.Velocity(30, 50, 0), 0.0f) << "髪の無い画素の速度を書いた";

		// 上へ動けば UV の y は減る(UV は上が 0)。
		const Image up{ render(Translation(0.0f, 0.1f, 0.0f), Matrix44f::Identity) };
		EXPECT_NEAR(up.Velocity(30, 32, 1), -expected, expected * 0.01f);
	}

	/**
	* 太い毛の経路も、速度バッファを渡せば同じ式で速度を書く(色・深度と同じ画素)。
	*/
	TEST_F(HairThickPassTest, ThickPathWritesTheSameVelocity)
	{
		ASSERT_TRUE(_thick->IsValid());
		const std::vector<HairScreenSegment> segments{ MakeSegment(10.0f, 32.0f, 50.0f, 32.0f, 8.0f, 2.0f) };
		const Image moved{ Render([&](RenderGraph& graph, const RenderView& view, const SceneTargets& targets)
			{
				const RGBufferHandle buffer{ ImportSegments(graph, segments) };
				_thick->AddPass(graph, view, buffer, 1, RGBufferHandle{}, targets.color, targets.depth, targets.velocity, 4.0f,
					MakeHairMotion(view, Translation(0.1f, 0.0f, 0.0f), Matrix44f::Identity));
			}) };
		const float expected{ 0.1f * (1.0f / std::tan(kFovY * 0.5f)) / 2.0f * 0.5f };
		EXPECT_EQ(moved.Color(30, 32, 0), 1.0f);
		EXPECT_NEAR(moved.Velocity(30, 32, 0), expected, expected * 0.01f);
		EXPECT_NEAR(moved.Velocity(30, 32, 1), 0.0f, 1.0e-4f);
		EXPECT_EQ(moved.Velocity(30, 20, 0), 0.0f) << "毛の外";
	}
}
