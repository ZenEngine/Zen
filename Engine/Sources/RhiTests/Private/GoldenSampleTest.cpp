#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// @thirdparty Begin - agfx
// テクスチャサンプリング(2D / 2D 配列 / 3D / キューブ / 深度テクスチャ)・サンプラ状態(フィルタ / アドレスモード /
// 比較)・Gather・サンプラとテクスチャビューのハンドルのテストは agfx の src/agfx/agfx_tests/tests/
// sampling_common.{h,cpp} / sampler_comparison_common.{h,cpp} / test_sample_2d.cpp / test_sample_2d_array.cpp /
// test_sample_3d.cpp / test_sample_cube.cpp / test_sample_depth_texture.cpp / test_sampler.cpp /
// test_sampler_filter.cpp / test_sampler_address_mode.cpp / test_sampler_comparison.cpp / test_texture_gather.cpp /
// test_texture_view_handle.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		/** 1 層ぶんの寸法(入力・出力とも 64x64。層・面は出力の Y 方向に積む)。 */
		constexpr uint32_t kSize{ 64 };
		constexpr uint32_t kGroupSize{ 8 }; // [numthreads(8,8,1)]
		constexpr uint32_t kLayerCount{ 4 };
		constexpr uint32_t kFaceCount{ 6 };

		// SampleGolden.slang の cbuffer SampleGoldenPush と一致。
		struct SampleGoldenPush
		{
			uint32_t srcIndex{ rhi::InvalidBindlessIndex };
			uint32_t samplerIndex{ rhi::InvalidBindlessIndex };
			uint32_t dstIndex{ rhi::InvalidBindlessIndex };
			uint32_t width{ kSize };
			uint32_t height{ kSize };
			uint32_t sliceCount{ 1 };
			uint32_t auxIndex{ rhi::InvalidBindlessIndex };
			uint32_t pad0{ 0 };
			float params[4]{ 1.0f, 1.0f, 0.0f, 0.0f }; // サンプル: (uvScale.xy, uvOffset.xy) / 比較: 帯ごとの参照深度
		};
		static_assert(sizeof(SampleGoldenPush) == 48);

		[[nodiscard]] constexpr uint32_t GroupCount(uint32_t size)
		{
			return (size + kGroupSize - 1) / kGroupSize;
		}

		/** 4 倍拡大(中央 1/4 の窓 [0.375, 0.625] を出力全体へ)。clamp は発火しない。 */
		constexpr float kMagnifyScale{ 0.25f };
		constexpr float kMagnifyOffset{ 0.375f };

		/** host で作る 2D のシード: R = x*255/63、G = y*255/63(整数除算)、B = 8 画素の市松、A = 255。 */
		[[nodiscard]] std::vector<uint8_t> HostPattern()
		{
			std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * kSize + x) * 4 };
					p[0] = static_cast<uint8_t>(x * 255 / (kSize - 1));
					p[1] = static_cast<uint8_t>(y * 255 / (kSize - 1));
					p[2] = static_cast<uint8_t>((((x / 8) + (y / 8)) % 2) != 0 ? 255 : 0);
					p[3] = 255;
				}
			}
			return pixels;
		}

		/** キューブの面 f: R = x*255/63、G = y*255/63、B = f*255/5、A = 255。 */
		[[nodiscard]] std::vector<uint8_t> CubeFacePattern(uint32_t face)
		{
			std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * kSize + x) * 4 };
					p[0] = static_cast<uint8_t>(x * 255 / (kSize - 1));
					p[1] = static_cast<uint8_t>(y * 255 / (kSize - 1));
					p[2] = static_cast<uint8_t>(face * 255 / (kFaceCount - 1));
					p[3] = 255;
				}
			}
			return pixels;
		}

		/** Gather の入力の R(x, y)。隣同士が必ず異なり、4 値の取り違えが見分けられる。 */
		[[nodiscard]] constexpr uint8_t GatherRed(uint32_t x, uint32_t y)
		{
			return static_cast<uint8_t>((x * 5 + y * 37 + ((x * y) & 0x1Fu)) & 0xFFu);
		}

		[[nodiscard]] std::vector<uint8_t> GatherSourcePattern()
		{
			std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * kSize + x) * 4 };
					p[0] = GatherRed(x, y);
					p[1] = static_cast<uint8_t>(255 - x);
					p[2] = static_cast<uint8_t>(255 - y);
					p[3] = 255;
				}
			}
			return pixels;
		}

		/**
		* Gather の解析期待値: 共有角 (p+1)/64 の 4 テクセル。GatherRed の成分順は
		* x = (-,+)(左下)、y = (+,+)、z = (+,-)、w = (-,-)(左上)。右端・下端は clamp で同じテクセルを 2 回読む。
		*/
		[[nodiscard]] std::vector<uint8_t> GatherExpected()
		{
			std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					const uint32_t x1{ x + 1 < kSize ? x + 1 : kSize - 1 };
					const uint32_t y1{ y + 1 < kSize ? y + 1 : kSize - 1 };
					uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * kSize + x) * 4 };
					p[0] = GatherRed(x, y1);
					p[1] = GatherRed(x1, y1);
					p[2] = GatherRed(x1, y);
					p[3] = GatherRed(x, y);
				}
			}
			return pixels;
		}

		/** 画像が期待バイト列と完全一致するか(許容差 0、アルファ込み)。 */
		[[nodiscard]] ::testing::AssertionResult EqualsExactly(const TestImage& image, const std::vector<uint8_t>& expected)
		{
			if (image.rgba.size() != expected.size())
			{
				return ::testing::AssertionFailure() << "画素数が違う: " << image.rgba.size() << " / " << expected.size();
			}
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const uint8_t* a{ image.PixelAt(x, y) };
					const uint8_t* e{ expected.data() + (static_cast<size_t>(y) * image.width + x) * 4 };
					if (a[0] != e[0] || a[1] != e[1] || a[2] != e[2] || a[3] != e[3])
					{
						return ::testing::AssertionFailure() << "(" << x << "," << y << ") = (" << static_cast<uint32_t>(a[0]) << ","
							<< static_cast<uint32_t>(a[1]) << "," << static_cast<uint32_t>(a[2]) << "," << static_cast<uint32_t>(a[3])
							<< ") 期待 (" << static_cast<uint32_t>(e[0]) << "," << static_cast<uint32_t>(e[1]) << ","
							<< static_cast<uint32_t>(e[2]) << "," << static_cast<uint32_t>(e[3]) << ")";
					}
				}
			}
			return ::testing::AssertionSuccess();
		}

		/** 浮動小数画像の矩形 [x0, x1) × [y0, y1) の R が全画素ちょうど expected か。 */
		[[nodiscard]] ::testing::AssertionResult RedIsExactly(const TestImageF& image, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1, float expected)
		{
			if (x1 > image.width || y1 > image.height)
			{
				return ::testing::AssertionFailure() << "矩形が画像の外にはみ出す";
			}
			for (uint32_t y{ y0 }; y < y1; ++y)
			{
				for (uint32_t x{ x0 }; x < x1; ++x)
				{
					const float r{ image.PixelAt(x, y)[0] };
					if (r != expected)
					{
						return ::testing::AssertionFailure() << "(" << x << "," << y << ") の R = " << r << " 期待 " << expected;
					}
				}
			}
			return ::testing::AssertionSuccess();
		}

		/** D3D の比較サンプラの判定「ref OP texel」。 */
		[[nodiscard]] constexpr bool ComparePasses(rhi::CompareOp op, float ref, float texel)
		{
			switch (op)
			{
			case rhi::CompareOp::Never: return false;
			case rhi::CompareOp::Less: return ref < texel;
			case rhi::CompareOp::Equal: return ref == texel;
			case rhi::CompareOp::LessEqual: return ref <= texel;
			case rhi::CompareOp::Greater: return ref > texel;
			case rhi::CompareOp::NotEqual: return ref != texel;
			case rhi::CompareOp::GreaterEqual: return ref >= texel;
			case rhi::CompareOp::Always:
			default: return true;
			}
		}

		/** 比較サンプラの場面: クリア深度 0.5 に対し、3 本の縦帯を参照深度 0.25 / 0.5 / 0.75 で比べる。 */
		constexpr float kCmpClearDepth{ 0.5f };
		constexpr uint32_t kCmpBandCount{ 3 };
		constexpr float kCmpRefs[kCmpBandCount]{ 0.25f, 0.5f, 0.75f };

		/**
		* 全画素の R,G,B が帯の期待値(白 255 / 黒 0)と厳密に一致し、A が 255 か。
		* 帯 b = min(x * 3 / 64, 2)(シェーダと同じ整数式)。
		*/
		[[nodiscard]] ::testing::AssertionResult MatchesBands(const TestImage& image, rhi::CompareOp op)
		{
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const uint32_t band{ (std::min)(x * kCmpBandCount / image.width, kCmpBandCount - 1) };
					const uint8_t expected{ ComparePasses(op, kCmpRefs[band], kCmpClearDepth) ? uint8_t{ 255 } : uint8_t{ 0 } };
					const uint8_t* p{ image.PixelAt(x, y) };
					if (p[0] != expected || p[1] != expected || p[2] != expected || p[3] != 255)
					{
						return ::testing::AssertionFailure() << "(" << x << "," << y << ") 帯 " << band << " = (" << static_cast<uint32_t>(p[0])
							<< "," << static_cast<uint32_t>(p[1]) << "," << static_cast<uint32_t>(p[2]) << "," << static_cast<uint32_t>(p[3])
							<< ") 期待 " << static_cast<uint32_t>(expected);
					}
				}
			}
			return ::testing::AssertionSuccess();
		}

		/** 互いに異なる index か(重複があれば位置を報告)。 */
		[[nodiscard]] ::testing::AssertionResult AllDistinct(const std::vector<uint32_t>& indices)
		{
			for (size_t i{ 0 }; i < indices.size(); ++i)
			{
				for (size_t j{ i + 1 }; j < indices.size(); ++j)
				{
					if (indices[i] == indices[j])
					{
						return ::testing::AssertionFailure() << "[" << i << "] と [" << j << "] が同じ index " << indices[i];
					}
				}
			}
			return ::testing::AssertionSuccess();
		}
	}

	class GoldenSampleTest : public GoldenRhiTest
	{
	public:
		/** 動的サンプラ。mip は 1 枚なので maxLod = 0(mipFilter は結果に関係しない)。 */
		[[nodiscard]] rhi::SamplerHandle CreateTestSampler(rhi::SamplerFilter filter, rhi::SamplerAddressMode address,
			bool compareEnable = false, rhi::CompareOp compareOp = rhi::CompareOp::LessEqual)
		{
			const rhi::SamplerHandle sampler{ Device().CreateSampler({
				.minFilter = filter, .magFilter = filter, .mipFilter = rhi::SamplerFilter::Point,
				.addressU = address, .addressV = address, .addressW = address,
				.compareEnable = compareEnable, .compareOp = compareOp,
				.minLod = 0.0f, .maxLod = 0.0f, .debugName = u8"SampleGoldenSampler" }) };
			EXPECT_TRUE(sampler.IsValid());
			return sampler;
		}

		/** 2D RGBA8 テクスチャを作り、mip 0 / スライス 0 へ詰めた画素を書く(SrvCompute で返す)。 */
		[[nodiscard]] rhi::TextureHandle CreateUploaded2D(const std::vector<uint8_t>& pixels, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kSize;
			desc.height = kSize;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = name;
			const rhi::TextureHandle texture{ Device().CreateTexture(desc) };
			UploadTexture(texture, pixels.data(), 0, 0, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute);
			return texture;
		}

		/** compute でシードを書く(texture は Undefined → UavCompute → SrvCompute)。push.srcIndex に UAV を入れておく。 */
		void Seed(zen::Span<const std::byte> shader, rhi::TextureHandle texture, const SampleGoldenPush& push)
		{
			const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = shader, .debugName = u8"SampleGoldenSeedPSO" }) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(GroupCount(push.width), GroupCount(push.height), push.sliceCount);
					ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::SrvCompute });
				});
			Device().DestroyPipeline(pso);
		}

		/**
		* サンプル用のコンピュートを 1 回走らせ、出力テクスチャ(width × height*groupsZ、CopySrc 遷移済み)を返す。
		* 入力は SrvCompute に遷移済みであること。push.dstIndex はここで埋める。破棄は呼び出し側。
		*/
		[[nodiscard]] rhi::TextureHandle RunSample(zen::Span<const std::byte> shader, SampleGoldenPush push, uint32_t groupsZ,
			rhi::TextureFormat outputFormat)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = push.width;
			desc.height = push.height * groupsZ;
			desc.format = outputFormat;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource;
			desc.debugName = u8"SampleGoldenOutput";
			const rhi::TextureHandle output{ Device().CreateTexture(desc) };
			push.dstIndex = Device().GetUavIndex(output);

			const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = shader, .debugName = u8"SampleGoldenPSO" }) };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = output, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(GroupCount(push.width), GroupCount(push.height), groupsZ);
					ctx.TextureLayoutBarrier({ .texture = output, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
				});
			Device().DestroyPipeline(pso);
			return output;
		}

		/** RunSample の RGBA8 版(読み戻して出力を破棄する)。 */
		[[nodiscard]] TestImage SampleRgba8(zen::Span<const std::byte> shader, const SampleGoldenPush& push, uint32_t groupsZ = 1)
		{
			const rhi::TextureHandle output{ RunSample(shader, push, groupsZ, rhi::TextureFormat::R8G8B8A8_Unorm) };
			TestImage image{ ReadbackRgba8(output) };
			Device().DestroyTexture(output);
			return image;
		}

		/** 2D 配列(is3D=false)または 3D の 64x64x4 を compute でシードし、4 倍拡大で全層をサンプルする。 */
		[[nodiscard]] TestImage SampleVolume(bool is3D)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = kSize;
			desc.height = kSize;
			desc.depthOrArraySize = static_cast<uint16_t>(kLayerCount);
			desc.dimension = is3D ? rhi::TextureDimension::Texture3D : rhi::TextureDimension::Texture2D;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = is3D ? u8"SampleGolden3D" : u8"SampleGolden2DArray";
			const rhi::TextureHandle source{ Device().CreateTexture(desc) };

			// 既定 UAV = 全層の RWTexture2DArray / 全 W の RWTexture3D、既定 SRV = Texture2DArray / Texture3D。
			SampleGoldenPush seed{};
			seed.srcIndex = Device().GetUavIndex(source);
			seed.sliceCount = kLayerCount;
			Seed(is3D ? AsBytes(shaders::g_CsSampleGoldenSeed3D) : AsBytes(shaders::g_CsSampleGoldenSeedArray), source, seed);

			const rhi::SamplerHandle sampler{ CreateTestSampler(rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Clamp) };
			SampleGoldenPush push{};
			push.srcIndex = Device().GetSrvIndex(source);
			push.samplerIndex = Device().GetSamplerIndex(sampler);
			push.sliceCount = kLayerCount;
			push.params[0] = kMagnifyScale;
			push.params[1] = kMagnifyScale;
			push.params[2] = kMagnifyOffset;
			push.params[3] = kMagnifyOffset;
			const TestImage image{ SampleRgba8(is3D ? AsBytes(shaders::g_CsSampleGolden3D) : AsBytes(shaders::g_CsSampleGolden2DArray),
				push, kLayerCount) };

			Device().DestroySampler(sampler);
			Device().DestroyTexture(source);
			return image;
		}

		/** D32 を clearDepth でクリアし、drawTriangle なら深度 0.25 の三角形を描く(SrvCompute で返す)。 */
		[[nodiscard]] rhi::TextureHandle CreateDepthSource(float clearDepth, bool drawTriangle)
		{
			const rhi::TextureHandle depth{ CreateDepthTarget(kSize, kSize, rhi::TextureFormat::D32_Float, clearDepth,
				rhi::TextureUsage::ShaderResource, u8"SampleGoldenDepth") };

			rhi::PipelineHandle pso{};
			if (drawTriangle)
			{
				// 深度のみ(カラー 0 枚・PS 無し)。ALWAYS + 書き込みで、三角形の深度がクリア値を無条件に置き換える。
				rhi::GraphicsPipelineDesc desc{};
				desc.vertexShader = AsBytes(shaders::g_VsSampleGoldenDepthTriangle);
				desc.raster.cullMode = rhi::CullMode::None;
				desc.depthStencil.depthTestEnable = true;
				desc.depthStencil.depthWriteEnable = true;
				desc.depthStencil.depthCompareOp = rhi::CompareOp::Always;
				desc.numColorTargets = 0;
				desc.depthFormat = rhi::TextureFormat::D32_Float;
				desc.debugName = u8"SampleGoldenDepthPSO";
				pso = Device().CreateGraphicsPipeline(desc);
			}

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = depth, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::DsvWrite });
					rhi::RenderingInfo info{};
					info.numColorAttachments = 0;
					info.depthStencil = { .texture = depth, .depthAction = rhi::DepthStencilTargetAction::Clear_Store, .clearDepth = clearDepth };
					ctx.BeginRendering(info);
					if (drawTriangle)
					{
						ctx.SetPipeline(pso);
						ctx.Draw(3);
					}
					ctx.EndRendering();
					ctx.TextureLayoutBarrier({ .texture = depth, .before = rhi::PipelineAccess::DsvWrite, .after = rhi::PipelineAccess::SrvCompute });
				});
			if (drawTriangle)
			{
				Device().DestroyPipeline(pso);
			}
			return depth;
		}

		/** 比較サンプラ(NEAREST / CLAMP / compareOp)で帯ごとの比較結果を描いた画像。 */
		[[nodiscard]] TestImage SampleComparison(rhi::CompareOp op)
		{
			const rhi::TextureHandle depth{ CreateDepthSource(kCmpClearDepth, false) };
			const rhi::SamplerHandle sampler{ CreateTestSampler(rhi::SamplerFilter::Point, rhi::SamplerAddressMode::Clamp, true, op) };
			SampleGoldenPush push{};
			push.srcIndex = Device().GetSrvIndex(depth); // 既定 SRV = D32 の R32_FLOAT ビュー
			push.samplerIndex = Device().GetSamplerIndex(sampler);
			push.sliceCount = kCmpBandCount;
			push.params[0] = kCmpRefs[0];
			push.params[1] = kCmpRefs[1];
			push.params[2] = kCmpRefs[2];
			push.params[3] = 0.0f;
			const TestImage image{ SampleRgba8(AsBytes(shaders::g_CsSampleGoldenCmp), push) };
			Device().DestroySampler(sampler);
			Device().DestroyTexture(depth);
			return image;
		}
	};

	// host で書いた 64x64 の中央 1/4 を LINEAR / CLAMP で 4 倍拡大する。
	// 4 倍拡大の重みは 1/8 の倍数で、UNORM 化で厳密に x.5 になる画素が多い(丸めの向きは GPU 依存)ので既定の許容差 1 を使う。
	TEST_F(GoldenSampleTest, Sample2D)
	{
		const rhi::TextureHandle source{ CreateUploaded2D(HostPattern(), u8"SampleGolden2D") };
		const rhi::SamplerHandle sampler{ CreateTestSampler(rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Clamp) };
		SampleGoldenPush push{};
		push.srcIndex = Device().GetSrvIndex(source);
		push.samplerIndex = Device().GetSamplerIndex(sampler);
		push.params[0] = kMagnifyScale;
		push.params[1] = kMagnifyScale;
		push.params[2] = kMagnifyOffset;
		push.params[3] = kMagnifyOffset;
		const TestImage image{ SampleRgba8(AsBytes(shaders::g_CsSampleGolden2D), push) };
		EXPECT_TRUE(MatchesGolden(image, "sample_2d.png"));
		Device().DestroySampler(sampler);
		Device().DestroyTexture(source);
	}

	// 4 層の 2D 配列。層座標は正規化しない層 index で、層間のフィルタが起きないこと(帯が混ざらない)を見る。
	TEST_F(GoldenSampleTest, Sample2DArray)
	{
		const TestImage image{ SampleVolume(false) };
		EXPECT_TRUE(MatchesGolden(image, "sample_2d_array.png"));
	}

	// 64x64x4 の 3D。w をスライス中心に置くので z 方向の重みが 0 になり、2D 配列と同じ画像になる。
	TEST_F(GoldenSampleTest, Sample3D)
	{
		const TestImage image{ SampleVolume(true) };
		EXPECT_TRUE(MatchesGolden(image, "sample_3d.png"));
	}

	// キューブ: 面 f・テクセル中心へ戻る方向でサンプルし、面画像がそのまま(1:1)出ること。面選択と面の基底を見る。
	TEST_F(GoldenSampleTest, SampleCube)
	{
		rhi::TextureCreateDesc desc{};
		desc.width = kSize;
		desc.height = kSize;
		desc.depthOrArraySize = static_cast<uint16_t>(kFaceCount);
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = u8"SampleGoldenCube";
		const rhi::TextureHandle cube{ Device().CreateTexture(desc) };
		for (uint32_t face{ 0 }; face < kFaceCount; ++face)
		{
			const std::vector<uint8_t> pixels{ CubeFacePattern(face) };
			UploadTexture(cube, pixels.data(), face, 0, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute);
		}

		const rhi::SamplerHandle sampler{ CreateTestSampler(rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Clamp) };
		SampleGoldenPush push{};
		push.srcIndex = Device().GetSrvIndex(cube, rhi::TextureViewDesc{ .dimension = rhi::TextureViewDimension::TextureCube });
		push.samplerIndex = Device().GetSamplerIndex(sampler);
		push.sliceCount = kFaceCount;
		const TestImage image{ SampleRgba8(AsBytes(shaders::g_CsSampleGoldenCube), push, kFaceCount) };
		EXPECT_TRUE(MatchesGolden(image, "sample_cube.png"));
		Device().DestroySampler(sampler);
		Device().DestroyTexture(cube);
	}

	// D32 を 0.75 でクリア → 深度 0.25 の三角形を描き、R32F ビューを POINT / CLAMP で RGBA32F へ読む。
	// 0.25 / 0.75 は float32 で厳密なので、golden の前に隅(遠)と中央(近)を厳密値で判定する
	// (0 を返す・別チャンネルを返す・比較結果を返す実装はここで落ちる)。
	TEST_F(GoldenSampleTest, SampleDepthTexture)
	{
		constexpr float kFarDepth{ 0.75f };
		constexpr float kNearDepth{ 0.25f };
		constexpr uint32_t kSpot{ 8 };

		const rhi::TextureHandle depth{ CreateDepthSource(kFarDepth, true) };
		const rhi::SamplerHandle sampler{ CreateTestSampler(rhi::SamplerFilter::Point, rhi::SamplerAddressMode::Clamp) };
		SampleGoldenPush push{};
		push.srcIndex = Device().GetSrvIndex(depth); // 既定 SRV = R32_FLOAT(リソースは R32_TYPELESS)
		push.samplerIndex = Device().GetSamplerIndex(sampler);
		const rhi::TextureHandle output{ RunSample(AsBytes(shaders::g_CsSampleGoldenDepth), push, 1, rhi::TextureFormat::R32G32B32A32_Float) };
		const TestImageF image{ ReadbackFloat4(output) };

		EXPECT_TRUE(RedIsExactly(image, 0, 0, kSpot, kSpot, kFarDepth)) << "三角形の外が遠いクリア深度でない";
		EXPECT_TRUE(RedIsExactly(image, kSize / 2 - kSpot / 2, kSize / 2 - kSpot / 2, kSize / 2 + kSpot / 2, kSize / 2 + kSpot / 2, kNearDepth))
			<< "三角形の中心が描いた近い深度でない";
		EXPECT_TRUE(MatchesGoldenHdr(image, "sample_depth_texture.hdr"));

		Device().DestroyTexture(output);
		Device().DestroySampler(sampler);
		Device().DestroyTexture(depth);
	}

	// GatherRed: 共有角の 4 テクセルの R が成分順どおりに返る。解析期待値と完全一致 → golden の順で判定する。
	TEST_F(GoldenSampleTest, TextureGather)
	{
		const rhi::TextureHandle source{ CreateUploaded2D(GatherSourcePattern(), u8"SampleGoldenGather") };
		const rhi::SamplerHandle sampler{ CreateTestSampler(rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Clamp) };
		SampleGoldenPush push{};
		push.srcIndex = Device().GetSrvIndex(source);
		push.samplerIndex = Device().GetSamplerIndex(sampler);
		const TestImage image{ SampleRgba8(AsBytes(shaders::g_CsSampleGoldenGather), push) };
		EXPECT_TRUE(EqualsExactly(image, GatherExpected()));
		EXPECT_TRUE(MatchesGolden(image, "texture_gather.png"));
		Device().DestroySampler(sampler);
		Device().DestroyTexture(source);
	}

	// サンプラ状態(フィルタ / アドレスモード)。入力は compute で書いた 64x64 のランプ + 市松。
	struct SampleGoldenStateCase
	{
		rhi::SamplerFilter filter;
		rhi::SamplerAddressMode address;
		float uvScale;
		float uvOffset;
		const char* golden;
	};

	class GoldenSamplerStateTest : public GoldenSampleTest, public ::testing::WithParamInterface<SampleGoldenStateCase>
	{
	};

	TEST_P(GoldenSamplerStateTest, SampleWithSamplerState)
	{
		const SampleGoldenStateCase& param{ GetParam() };
		rhi::TextureCreateDesc desc{};
		desc.width = kSize;
		desc.height = kSize;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		desc.debugName = u8"SampleGoldenOps";
		const rhi::TextureHandle source{ Device().CreateTexture(desc) };
		SampleGoldenPush seed{};
		seed.srcIndex = Device().GetUavIndex(source);
		Seed(AsBytes(shaders::g_CsSampleGoldenSeedOps), source, seed);

		const rhi::SamplerHandle sampler{ CreateTestSampler(param.filter, param.address) };
		SampleGoldenPush push{};
		push.srcIndex = Device().GetSrvIndex(source);
		push.samplerIndex = Device().GetSamplerIndex(sampler);
		push.params[0] = param.uvScale;
		push.params[1] = param.uvScale;
		push.params[2] = param.uvOffset;
		push.params[3] = param.uvOffset;
		const TestImage image{ SampleRgba8(AsBytes(shaders::g_CsSampleGolden2D), push) };
		EXPECT_TRUE(MatchesGolden(image, param.golden));
		Device().DestroySampler(sampler);
		Device().DestroyTexture(source);
	}

	// フィルタ: 4 倍拡大で NEAREST はブロック、LINEAR は補間になる。
	// アドレスモード: uv ∈ [-1, 2](3 倍 - 1)で両側へ 1 周期ずつはみ出す。pos = 3x - 63 は整数なので全サンプルがテクセル中心。
	INSTANTIATE_TEST_SUITE_P(SamplerStates, GoldenSamplerStateTest, ::testing::Values(
		SampleGoldenStateCase{ rhi::SamplerFilter::Point, rhi::SamplerAddressMode::Clamp, kMagnifyScale, kMagnifyOffset, "sampler_filter_nearest.png" },
		SampleGoldenStateCase{ rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Clamp, kMagnifyScale, kMagnifyOffset, "sampler_filter_linear.png" },
		SampleGoldenStateCase{ rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Wrap, 3.0f, -1.0f, "sampler_address_mode_repeat.png" },
		SampleGoldenStateCase{ rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Mirror, 3.0f, -1.0f, "sampler_address_mode_mirrored_repeat.png" },
		SampleGoldenStateCase{ rhi::SamplerFilter::Linear, rhi::SamplerAddressMode::Clamp, 3.0f, -1.0f, "sampler_address_mode_clamp_to_edge.png" }),
		[](const ::testing::TestParamInfo<SampleGoldenStateCase>& info) { return GoldenCaseName(info.param.golden); });

	// 比較サンプラ 7 関数: クリア深度 0.5 に対し参照 (0.25, 0.5, 0.75) のどの帯が白になるか。
	// golden の前に、解析的な帯の白黒(厳密一致)を判定する。
	struct SampleGoldenCompareCase
	{
		rhi::CompareOp compare;
		const char* golden;
	};

	class GoldenSamplerComparisonTest : public GoldenSampleTest, public ::testing::WithParamInterface<SampleGoldenCompareCase>
	{
	};

	TEST_P(GoldenSamplerComparisonTest, SampleCmp)
	{
		const SampleGoldenCompareCase& param{ GetParam() };
		const TestImage image{ SampleComparison(param.compare) };
		EXPECT_TRUE(MatchesBands(image, param.compare));
		EXPECT_TRUE(MatchesGolden(image, param.golden));
	}

	INSTANTIATE_TEST_SUITE_P(CompareOps, GoldenSamplerComparisonTest, ::testing::Values(
		SampleGoldenCompareCase{ rhi::CompareOp::Never, "sampler_comparison_never.png" },
		SampleGoldenCompareCase{ rhi::CompareOp::Less, "sampler_comparison_less.png" },
		SampleGoldenCompareCase{ rhi::CompareOp::Equal, "sampler_comparison_equal.png" },
		SampleGoldenCompareCase{ rhi::CompareOp::LessEqual, "sampler_comparison_less_equal.png" },
		SampleGoldenCompareCase{ rhi::CompareOp::Greater, "sampler_comparison_greater.png" },
		SampleGoldenCompareCase{ rhi::CompareOp::NotEqual, "sampler_comparison_not_equal.png" },
		SampleGoldenCompareCase{ rhi::CompareOp::GreaterEqual, "sampler_comparison_greater_equal.png" }),
		[](const ::testing::TestParamInfo<SampleGoldenCompareCase>& info) { return GoldenCaseName(info.param.golden); });

	// ALWAYS(golden 無し。比較無しを ALWAYS で表す API では表現できないが、Zen は compareEnable と独立に書ける)。全帯が白。
	TEST_F(GoldenSampleTest, SampleCmpAlways)
	{
		const TestImage image{ SampleComparison(rhi::CompareOp::Always) };
		EXPECT_TRUE(MatchesBands(image, rhi::CompareOp::Always));
	}

	// 動的サンプラのハンドル(golden 無し)。Zen のサンプラヒープでは index 0 も正当なので「!= 0」は見ず、
	// 有効・互いに異なる index・同じハンドルの再取得で同じ index・記述の往復(異方性 16 / maxLod 16 を含む)を見る。
	TEST_F(GoldenSampleTest, SamplerHandleNotNull)
	{
		const rhi::SamplerDesc descs[3]{
			{ .minFilter = rhi::SamplerFilter::Linear, .magFilter = rhi::SamplerFilter::Linear, .mipFilter = rhi::SamplerFilter::Linear,
				.addressU = rhi::SamplerAddressMode::Wrap, .addressV = rhi::SamplerAddressMode::Wrap, .addressW = rhi::SamplerAddressMode::Wrap,
				.maxAnisotropy = 1, .minLod = 0.0f, .maxLod = 16.0f, .debugName = u8"LinearRepeat" },
			{ .minFilter = rhi::SamplerFilter::Point, .magFilter = rhi::SamplerFilter::Point, .mipFilter = rhi::SamplerFilter::Point,
				.addressU = rhi::SamplerAddressMode::Clamp, .addressV = rhi::SamplerAddressMode::Clamp, .addressW = rhi::SamplerAddressMode::Clamp,
				.maxAnisotropy = 1, .minLod = 0.0f, .maxLod = 16.0f, .debugName = u8"NearestClamp" },
			{ .minFilter = rhi::SamplerFilter::Linear, .magFilter = rhi::SamplerFilter::Linear, .mipFilter = rhi::SamplerFilter::Linear,
				.addressU = rhi::SamplerAddressMode::Mirror, .addressV = rhi::SamplerAddressMode::Mirror, .addressW = rhi::SamplerAddressMode::Mirror,
				.maxAnisotropy = 16, .minLod = 0.0f, .maxLod = 16.0f, .debugName = u8"LinearMirrorAniso16" } };

		rhi::SamplerHandle samplers[3]{};
		std::vector<uint32_t> indices{};
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			samplers[i] = Device().CreateSampler(descs[i]);
			ASSERT_TRUE(samplers[i].IsValid()) << "サンプラ " << i;
			const uint32_t index{ Device().GetSamplerIndex(samplers[i]) };
			EXPECT_NE(index, rhi::InvalidBindlessIndex) << "サンプラ " << i;
			EXPECT_EQ(Device().GetSamplerIndex(samplers[i]), index) << "サンプラ " << i;
			indices.push_back(index);

			const rhi::SamplerDesc& stored{ Device().GetSamplerDesc(samplers[i]) };
			EXPECT_EQ(stored.minFilter, descs[i].minFilter) << "サンプラ " << i;
			EXPECT_EQ(stored.addressU, descs[i].addressU) << "サンプラ " << i;
			EXPECT_EQ(stored.addressW, descs[i].addressW) << "サンプラ " << i;
			EXPECT_EQ(stored.maxAnisotropy, descs[i].maxAnisotropy) << "サンプラ " << i;
			EXPECT_EQ(stored.maxLod, descs[i].maxLod) << "サンプラ " << i;
		}
		EXPECT_TRUE(AllDistinct(indices));

		for (const rhi::SamplerHandle sampler : samplers)
		{
			Device().DestroySampler(sampler);
		}
	}

	// テクスチャビューのハンドル(golden 無し)。64x64・6 層・4 mip の RGBA8 2D 配列に 6 種のビューを作る。
	// 0 は正当な bindless index なので「!= 0」は見ず、有効・互いに異なる・同じ要求で同じ index・SRV と UAV が別を見る。
	TEST_F(GoldenSampleTest, TextureViewHandleNotNull)
	{
		rhi::TextureCreateDesc desc{};
		desc.width = kSize;
		desc.height = kSize;
		desc.depthOrArraySize = 6;
		desc.numMipLevels = 4;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::UnorderedAccess;
		desc.debugName = u8"SampleGoldenViews";
		const rhi::TextureHandle texture{ Device().CreateTexture(desc) };

		// 「層を 2D として見る」ビューは、Zen では配列リソースへの Texture2D ビューを禁止している
		// (D3D12 の TEXTURE2D ビューは FirstArraySlice を持てず先頭スライス固定になるため)ので、
		// 単スライスの Texture2DArray ビューに置き換える。
		const rhi::TextureViewDesc mip2View{ .dimension = rhi::TextureViewDimension::Texture2DArray, .baseMip = 2, .mipCount = 1 };
		const rhi::TextureViewDesc layer3View{ .dimension = rhi::TextureViewDimension::Texture2DArray, .mipCount = 1, .firstSlice = 3, .sliceCount = 1 };
		const rhi::TextureViewDesc layer0StorageView{ .dimension = rhi::TextureViewDimension::Texture2DArray, .mipCount = 1, .firstSlice = 0, .sliceCount = 1 };
		const rhi::TextureViewDesc srgbView{ .colorSpace = rhi::TextureViewColorSpace::Srgb };

		const uint32_t sampledAll{ Device().GetSrvIndex(texture) };
		const uint32_t sampledMip2{ Device().GetSrvIndex(texture, mip2View) };
		const uint32_t sampledLayer3{ Device().GetSrvIndex(texture, layer3View) };
		const uint32_t storageLayer0{ Device().GetUavIndex(texture, layer0StorageView) };
		const uint32_t storageMip1{ Device().GetUavIndex(texture, 1) };
		const uint32_t sampledSrgb{ Device().GetSrvIndex(texture, srgbView) };
		const uint32_t storageMip0{ Device().GetUavIndex(texture) };

		const std::vector<uint32_t> indices{ sampledAll, sampledMip2, sampledLayer3, storageLayer0, storageMip1, sampledSrgb, storageMip0 };
		for (size_t i{ 0 }; i < indices.size(); ++i)
		{
			EXPECT_NE(indices[i], rhi::InvalidBindlessIndex) << "ビュー " << i;
		}
		EXPECT_TRUE(AllDistinct(indices));

		// 同じ要求は同じ index(GetOrCreate)。既定と同じ要求は既定の index。
		EXPECT_EQ(Device().GetSrvIndex(texture, rhi::TextureViewDesc{}), sampledAll);
		EXPECT_EQ(Device().GetSrvIndex(texture, mip2View), sampledMip2);
		EXPECT_EQ(Device().GetSrvIndex(texture, layer3View), sampledLayer3);
		EXPECT_EQ(Device().GetUavIndex(texture, layer0StorageView), storageLayer0);
		EXPECT_EQ(Device().GetSrvIndex(texture, srgbView), sampledSrgb);
		EXPECT_EQ(Device().GetUavIndex(texture, 1), storageMip1);
		EXPECT_EQ(Device().GetUavIndex(texture, rhi::TextureViewDesc{ .dimension = rhi::TextureViewDimension::Texture2DArray, .baseMip = 1, .mipCount = 1 }),
			storageMip1);

		Device().DestroyTexture(texture);
	}

	// sRGB 再解釈ビュー(Zen 独自の強化。golden 無し): 128 を書いた画素を線形ビューと sRGB ビューで Load し、
	// sRGB ビューが本当にデコードする(128/255 → 約 0.2159)ことを見る。
	TEST_F(GoldenSampleTest, TextureViewSrgbDecodes)
	{
		const std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4, uint8_t{ 128 });
		const rhi::TextureHandle source{ CreateUploaded2D(pixels, u8"SampleGoldenSrgbView") };
		SampleGoldenPush push{};
		push.srcIndex = Device().GetSrvIndex(source);
		push.auxIndex = Device().GetSrvIndex(source, rhi::TextureViewDesc{ .colorSpace = rhi::TextureViewColorSpace::Srgb });
		ASSERT_NE(push.auxIndex, push.srcIndex);
		push.width = 2;
		push.height = 1;

		// 出力 2x1 なので RunSample の dispatch は 1 グループ。シェーダは [numthreads(1,1,1)] で (0,0) と (1,0) を書く。
		const rhi::TextureHandle output{ RunSample(AsBytes(shaders::g_CsSampleGoldenLoadViews), push, 1, rhi::TextureFormat::R32G32B32A32_Float) };
		const TestImageF image{ ReadbackFloat4(output) };

		const float linearValue{ 128.0f / 255.0f };
		const float srgbDecoded{ std::pow((linearValue + 0.055f) / 1.055f, 2.4f) };
		const float* linearTexel{ image.PixelAt(0, 0) };
		const float* srgbTexel{ image.PixelAt(1, 0) };
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			EXPECT_NEAR(linearTexel[c], linearValue, 1.0e-4f) << "線形ビュー ch" << c;
			EXPECT_NEAR(srgbTexel[c], srgbDecoded, 2.0e-3f) << "sRGB ビュー ch" << c;
		}
		// アルファは sRGB でも線形のまま。
		EXPECT_NEAR(linearTexel[3], linearValue, 1.0e-4f);
		EXPECT_NEAR(srgbTexel[3], linearValue, 1.0e-4f);

		Device().DestroyTexture(output);
		Device().DestroyTexture(source);
	}
}
// @thirdparty End - agfx
