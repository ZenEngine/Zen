#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include "../Shaders/Generated/TestShaders.h"
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Color.h>
#include <ZnRhi/Rhi.h>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// @thirdparty Begin - agfx
// コンピュートのテスト(アトミック・複数 dispatch・groupshared・テクスチャの書き込み/Load・2D 配列・3D・
// compute キュー → graphics キューの受け渡し・UAV バリア・HDR 書き込み)は agfx の src/agfx/agfx_tests/tests/
// test_compute_atomics.cpp / test_compute_multi_dispatch_buffer.cpp / test_compute_multi_dispatch_texture.cpp /
// test_compute_shared_memory.cpp / test_compute_texture_write.cpp / test_compute_texture_load.cpp /
// test_compute_texture_write_2d_array.cpp / test_compute_texture_load_2d_array.cpp / test_compute_texture_write_3d.cpp /
// test_compute_texture_load_3d.cpp / test_compute_queue_to_render_queue.cpp / queue_handoff_common.{h,cpp} /
// test_uav_barriers.cpp / test_write_hdr_texture.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		// ComputeGolden.slang の cbuffer ComputeGoldenPush と一致。
		struct ComputeGoldenTexturePush
		{
			uint32_t source{ 0 };
			uint32_t destination{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t sliceCount{ 0 };
			uint32_t passIndex{ 0 };
			uint32_t pad[2]{};
		};
		static_assert(sizeof(ComputeGoldenTexturePush) == 32);

		// ComputeGoldenBuffer.slang の cbuffer ComputeGoldenBufferPush と一致。
		struct ComputeGoldenBufferPush
		{
			uint32_t rwBuffer{ 0 };
			uint32_t readBuffer{ 0 };
			uint32_t elementCount{ 0 };
			uint32_t passIndex{ 0 };
			uint32_t rwTexture{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t pad{ 0 };
		};
		static_assert(sizeof(ComputeGoldenBufferPush) == 32);

		// Sampling.slang の cbuffer Push と一致(compute → graphics の受け渡しで共有テクスチャを描くのに使う)。
		struct ComputeGoldenSamplePush
		{
			uint32_t texIndex{ 0 };
			uint32_t samplerSelect{ 0 }; // 1 = PointClamp(s0)
		};
		static_assert(sizeof(ComputeGoldenSamplePush) == 8);

		/** [0, 1] の float を UNORM8 へ(最近接。比較は許容差 1 で行うので .5 ちょうどの扱いは問わない)。 */
		[[nodiscard]] uint8_t ToUnorm8(float value)
		{
			const double scaled{ std::floor(static_cast<double>(value) * 255.0 + 0.5) };
			return static_cast<uint8_t>(scaled < 0.0 ? 0.0 : (scaled > 255.0 ? 255.0 : scaled));
		}

		/** 8x8 のチェッカー((0,0) のマスは 0)。ComputeGolden.slang の ComputeGoldenChecker と一致。 */
		[[nodiscard]] bool CheckerOn(uint32_t x, uint32_t y)
		{
			return (((x >> 3) + (y >> 3)) & 1u) != 0u;
		}

		/** 書き込みパターン(R = x/(w-1)、G = y/(h-1)、B = チェッカー)を tint 倍した RGBA8 の期待値。 */
		[[nodiscard]] std::array<uint8_t, 4> PatternTexel(uint32_t x, uint32_t y, uint32_t width, uint32_t height, float tint)
		{
			const float r{ static_cast<float>(x) / static_cast<float>(width - 1) };
			const float g{ static_cast<float>(y) / static_cast<float>(height - 1) };
			const float b{ CheckerOn(x, y) ? 1.0f : 0.0f };
			return { ToUnorm8(r * tint), ToUnorm8(g * tint), ToUnorm8(b * tint), 255 };
		}

		/** image の全画素を expected(x, y) と比べ、許容差を超えた画素数を返す(最初の 1 件を firstMismatch に書く)。 */
		template<typename ExpectedFn>
		[[nodiscard]] uint32_t CountMismatches(const TestImage& image, uint8_t tolerance, ExpectedFn&& expected, std::string& firstMismatch)
		{
			uint32_t mismatches{ 0 };
			for (uint32_t y{ 0 }; y < image.height; ++y)
			{
				for (uint32_t x{ 0 }; x < image.width; ++x)
				{
					const std::array<uint8_t, 4> e{ expected(x, y) };
					const uint8_t* p{ image.PixelAt(x, y) };
					bool bad{ false };
					for (uint32_t c{ 0 }; c < 4; ++c)
					{
						const int32_t d{ static_cast<int32_t>(p[c]) - static_cast<int32_t>(e[c]) };
						bad = bad || d > tolerance || -d > tolerance;
					}
					if (bad)
					{
						if (mismatches == 0)
						{
							firstMismatch = "(" + std::to_string(x) + "," + std::to_string(y) + ") = (" + std::to_string(p[0]) + "," + std::to_string(p[1]) + ","
								+ std::to_string(p[2]) + "," + std::to_string(p[3]) + ") 期待 (" + std::to_string(e[0]) + "," + std::to_string(e[1]) + ","
								+ std::to_string(e[2]) + "," + std::to_string(e[3]) + ")";
						}
						++mismatches;
					}
				}
			}
			return mismatches;
		}

		/** バイト列を uint32 (LE) の列として読む。 */
		[[nodiscard]] std::vector<uint32_t> AsWords(const std::vector<std::byte>& bytes)
		{
			std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
			std::memcpy(words.data(), bytes.data(), words.size() * sizeof(uint32_t));
			return words;
		}

		[[nodiscard]] zen::Span<const std::byte> ByteSpan(const std::vector<std::byte>& bytes)
		{
			return zen::Span<const std::byte>{ bytes.data(), bytes.size() };
		}

		constexpr uint32_t kVolumeSize{ 64 };
		constexpr uint32_t kVolumeSlices{ 4 };
	}

	class GoldenComputeTest : public GoldenRhiTest
	{
	public:
		/** コンピュートで書く・読むテクスチャ(最適化クリア値は持たない = RT/深度ではない)。 */
		[[nodiscard]] rhi::TextureHandle CreateComputeTexture(uint32_t width, uint32_t height, uint16_t depthOrArraySize, rhi::TextureDimension dimension,
			rhi::TextureFormat format, rhi::TextureUsage usage, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.depthOrArraySize = depthOrArraySize;
			desc.dimension = dimension;
			desc.format = format;
			desc.usage = usage;
			desc.debugName = name;
			return Device().CreateTexture(desc);
		}

		/** GPU 専用のバッファを作り、data を書き込んだ状態にする(アップロード用バッファからのコピー)。 */
		[[nodiscard]] rhi::BufferHandle CreateSeededBuffer(const void* data, uint64_t sizeInBytes, rhi::BufferUsage usage, const char8_t* name)
		{
			const rhi::BufferHandle buffer{ Device().CreateBuffer({
				.sizeInBytes = sizeInBytes,
				.usage = usage | rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::GpuOnly,
				.debugName = name }) };
			const rhi::BufferHandle staging{ CreateUploadBuffer(data, sizeInBytes, rhi::BufferUsage::CopySrc, u8"ComputeGoldenSeed") };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(buffer, 0, staging, 0, sizeInBytes);
				});
			Device().DestroyBuffer(staging);
			return buffer;
		}

		/** 2D 配列(スライスごとに読んで縦に連結。レイヤ 0 が上)/ 3D(深度スライスを縦に積む)を 1 枚の RGBA8 画像として読む。CopySrc 遷移済みであること。 */
		[[nodiscard]] TestImage ReadbackVolume(rhi::TextureHandle texture, bool is3D)
		{
			TestImage image{ .width = kVolumeSize, .height = kVolumeSize * kVolumeSlices };
			if (is3D)
			{
				const std::vector<uint8_t> bytes{ ReadbackTextureBytes(texture) };
				EXPECT_EQ(bytes.size(), static_cast<size_t>(kVolumeSize) * kVolumeSize * kVolumeSlices * 4);
				image.rgba = bytes;
				image.rgba.resize(static_cast<size_t>(image.width) * image.height * 4);
				return image;
			}
			image.rgba.reserve(static_cast<size_t>(image.width) * image.height * 4);
			for (uint32_t slice{ 0 }; slice < kVolumeSlices; ++slice)
			{
				const TestImage layer{ ReadbackRgba8(texture, slice) };
				image.rgba.insert(image.rgba.end(), layer.rgba.begin(), layer.rgba.end());
			}
			image.rgba.resize(static_cast<size_t>(image.width) * image.height * 4);
			return image;
		}

		/** 64x64x4 の 2D 配列 / 3D を書き込みパターンで埋めて読み戻す(1 回の (8,8,4) dispatch)。 */
		[[nodiscard]] TestImage RunVolumeWrite(bool is3D)
		{
			const rhi::TextureHandle texture{ CreateComputeTexture(kVolumeSize, kVolumeSize, kVolumeSlices,
				is3D ? rhi::TextureDimension::Texture3D : rhi::TextureDimension::Texture2D, rhi::TextureFormat::R8G8B8A8_Unorm,
				rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource,
				is3D ? u8"ComputeGoldenWrite3D" : u8"ComputeGoldenWriteArray") };
			const rhi::PipelineHandle pso{ Device().CreateComputePipeline({
				.computeShader = is3D ? AsBytes(shaders::g_CsGoldenWrite3D) : AsBytes(shaders::g_CsGoldenWriteArray),
				.debugName = is3D ? u8"ComputeGoldenWrite3DPSO" : u8"ComputeGoldenWriteArrayPSO" }) };
			const ComputeGoldenTexturePush push{ .destination = Device().GetUavIndex(texture), .width = kVolumeSize, .height = kVolumeSize,
				.sliceCount = kVolumeSlices };

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(kVolumeSize / 8, kVolumeSize / 8, kVolumeSlices);
					ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
				});

			TestImage image{ ReadbackVolume(texture, is3D) };
			Device().DestroyPipeline(pso);
			Device().DestroyTexture(texture);
			return image;
		}

		/**
		* source を書き込みパターンでシードし(UAV)、UAV → SRV へレイアウト遷移してから、X とレイヤ/深度を反転して .gbra で
		* target へ書く。outSource にシード結果(読み戻し)を返す。
		*/
		[[nodiscard]] TestImage RunVolumeLoad(bool is3D, TestImage& outSource)
		{
			const rhi::TextureDimension dimension{ is3D ? rhi::TextureDimension::Texture3D : rhi::TextureDimension::Texture2D };
			const rhi::TextureUsage usage{ rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource };
			const rhi::TextureHandle source{ CreateComputeTexture(kVolumeSize, kVolumeSize, kVolumeSlices, dimension, rhi::TextureFormat::R8G8B8A8_Unorm,
				usage, u8"ComputeGoldenLoadSource") };
			const rhi::TextureHandle target{ CreateComputeTexture(kVolumeSize, kVolumeSize, kVolumeSlices, dimension, rhi::TextureFormat::R8G8B8A8_Unorm,
				usage, u8"ComputeGoldenLoadTarget") };
			const rhi::PipelineHandle writePso{ Device().CreateComputePipeline({
				.computeShader = is3D ? AsBytes(shaders::g_CsGoldenWrite3D) : AsBytes(shaders::g_CsGoldenWriteArray),
				.debugName = u8"ComputeGoldenLoadSeedPSO" }) };
			const rhi::PipelineHandle loadPso{ Device().CreateComputePipeline({
				.computeShader = is3D ? AsBytes(shaders::g_CsGoldenLoad3D) : AsBytes(shaders::g_CsGoldenLoadArray),
				.debugName = u8"ComputeGoldenLoadPSO" }) };
			const ComputeGoldenTexturePush seedPush{ .destination = Device().GetUavIndex(source), .width = kVolumeSize, .height = kVolumeSize,
				.sliceCount = kVolumeSlices };
			const ComputeGoldenTexturePush loadPush{ .source = Device().GetSrvIndex(source), .destination = Device().GetUavIndex(target),
				.width = kVolumeSize, .height = kVolumeSize, .sliceCount = kVolumeSlices };

			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					const rhi::TextureBarrier toUav[]{
						{ .texture = source, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute },
						{ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute } };
					ctx.TextureLayoutBarrier(toUav);
					ctx.SetPipeline(writePso);
					ctx.SetPushConstants(seedPush);
					ctx.Dispatch(kVolumeSize / 8, kVolumeSize / 8, kVolumeSlices);
					// UAV バリアだけでは足りない: SRV として読むにはレイアウトを UNORDERED_ACCESS → SHADER_RESOURCE へ移す。
					ctx.TextureLayoutBarrier({ .texture = source, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::SrvCompute });
					ctx.SetPipeline(loadPso);
					ctx.SetPushConstants(loadPush);
					ctx.Dispatch(kVolumeSize / 8, kVolumeSize / 8, kVolumeSlices);
					const rhi::TextureBarrier toCopy[]{
						{ .texture = source, .before = rhi::PipelineAccess::SrvCompute, .after = rhi::PipelineAccess::CopySrc },
						{ .texture = target, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc } };
					ctx.TextureLayoutBarrier(toCopy);
				});

			outSource = ReadbackVolume(source, is3D);
			TestImage image{ ReadbackVolume(target, is3D) };
			Device().DestroyPipeline(loadPso);
			Device().DestroyPipeline(writePso);
			Device().DestroyTexture(target);
			Device().DestroyTexture(source);
			return image;
		}

		/** size x size の RGBA8 へ書き込みパターン(CsGoldenTextureWrite)を 1 回の dispatch で書き、読み戻す。 */
		[[nodiscard]] TestImage RunTextureWrite(uint32_t size, const char8_t* name)
		{
			const rhi::TextureHandle texture{ CreateComputeTexture(size, size, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R8G8B8A8_Unorm,
				rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource, name) };
			const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenTextureWrite),
				.debugName = u8"ComputeGoldenTextureWritePSO" }) };
			const ComputeGoldenTexturePush push{ .destination = Device().GetUavIndex(texture), .width = size, .height = size };
			SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
				{
					ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
					ctx.SetPipeline(pso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(size / 8, size / 8);
					ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
				});
			TestImage image{ ReadbackRgba8(texture) };
			Device().DestroyPipeline(pso);
			Device().DestroyTexture(texture);
			return image;
		}
	};

	// 128 スレッドが 8 スロットへ別々のアトミック演算(Add/And/Or/Xor/Min/Max/Exchange/CompareExchange)。
	// どの演算も実行順に依らない結果になる(CompareExchange は 1 スレッドだけが勝つ)。
	// 注: スロット 6/7 の演算の割り当て(Exchange / CompareExchange)は golden からは区別できず推定(どちらも結果 1)。
	TEST_F(GoldenComputeTest, Atomics)
	{
		constexpr uint32_t kThreads{ 128 };
		constexpr uint32_t kSeed[8]{ 0u, 0xFFFFFFFFu, 0u, 0u, 0xFFFFFFFFu, 0u, 0u, 0u };
		const rhi::BufferHandle buffer{ CreateSeededBuffer(kSeed, sizeof(kSeed), rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			u8"ComputeGoldenAtomics") };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenAtomics),
			.debugName = u8"ComputeGoldenAtomicsPSO" }) };
		const ComputeGoldenBufferPush push{ .rwBuffer = Device().GetUavIndex(buffer), .elementCount = kThreads };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(kThreads / 64);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(buffer, sizeof(kSeed)) };
		const std::vector<uint32_t> words{ AsWords(bytes) };
		ASSERT_EQ(words.size(), 8u);
		EXPECT_EQ(words[0], kThreads * (kThreads + 1) / 2) << "InterlockedAdd";
		EXPECT_EQ(words[1], 0u) << "InterlockedAnd";
		EXPECT_EQ(words[2], 0xFFFFFFFFu) << "InterlockedOr";
		EXPECT_EQ(words[3], 0u) << "InterlockedXor(各ビット 4 回で打ち消し)";
		EXPECT_EQ(words[4], 1u) << "InterlockedMin(符号なしで比べていない?)";
		EXPECT_EQ(words[5], kThreads) << "InterlockedMax";
		EXPECT_EQ(words[6], 1u) << "InterlockedExchange";
		EXPECT_EQ(words[7], 1u) << "InterlockedCompareExchange";
		EXPECT_TRUE(MatchesGoldenBytes(ByteSpan(bytes), "compute_buffer_atomics.bin"));

		Device().DestroyPipeline(pso);
		Device().DestroyBuffer(buffer);
	}

	// 同じバッファへ 4 回 dispatch(v = v*2 + i + passIndex)、間にグローバルの UAV バリア。結果 15i + 11。
	// 注: agfx は「バッファ用 UAV バリア」の入口を検査するが、Zen のバリアはグローバル(Barrier(UavCompute, UavCompute))1 種なので、
	// 検査対象はグローバル UAV バリアによる dispatch の直列化になる。
	TEST_F(GoldenComputeTest, MultiDispatchBuffer)
	{
		constexpr uint32_t kCount{ 64 };
		constexpr uint32_t kPasses{ 4 };
		const std::vector<uint32_t> zeros(kCount, 0u);
		const rhi::BufferHandle buffer{ CreateSeededBuffer(zeros.data(), kCount * sizeof(uint32_t),
			rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc, u8"ComputeGoldenMultiDispatchBuffer") };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenMultiDispatchBuffer),
			.debugName = u8"ComputeGoldenMultiDispatchBufferPSO" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.SetPipeline(pso);
				for (uint32_t pass{ 0 }; pass < kPasses; ++pass)
				{
					if (pass > 0)
					{
						ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);
					}
					const ComputeGoldenBufferPush push{ .rwBuffer = Device().GetUavIndex(buffer), .elementCount = kCount, .passIndex = pass };
					ctx.SetPushConstants(push);
					ctx.Dispatch(1);
				}
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(buffer, kCount * sizeof(uint32_t)) };
		const std::vector<uint32_t> words{ AsWords(bytes) };
		ASSERT_EQ(words.size(), static_cast<size_t>(kCount));
		uint32_t wrong{ 0 };
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			wrong += (words[i] != 15u * i + 11u) ? 1u : 0u;
		}
		EXPECT_EQ(wrong, 0u) << "4 回の dispatch が順に直列化されていない(先頭 = " << words[0] << "、期待 11)";
		EXPECT_TRUE(MatchesGoldenBytes(ByteSpan(bytes), "compute_multi_dispatch_buffer.bin"));

		Device().DestroyPipeline(pso);
		Device().DestroyBuffer(buffer);
	}

	// 同じ RGBA8 テクスチャへ 4 回 dispatch(前の値を UAV から読んで半分にし、重み付きの uv を足す)、間にグローバルの UAV バリア。
	// RGBA8 の typed UAV の読み(RWTexture2D<float4> の load)を使う。
	// 注: agfx は「テクスチャ用 UAV バリア」の入口を検査するが、Zen ではグローバル UAV バリアの検査になる。
	TEST_F(GoldenComputeTest, MultiDispatchTexture)
	{
		constexpr uint32_t kSize{ 64 };
		constexpr uint32_t kPasses{ 4 };
		const rhi::TextureHandle texture{ CreateComputeTexture(kSize, kSize, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R8G8B8A8_Unorm,
			rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource | rhi::TextureUsage::CopyDestination,
			u8"ComputeGoldenMultiDispatchTexture") };
		const std::vector<uint8_t> zeros(static_cast<size_t>(kSize) * kSize * 4, 0);
		UploadTexture(texture, zeros.data(), 0, 0, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute);
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenMultiDispatchTexture),
			.debugName = u8"ComputeGoldenMultiDispatchTexturePSO" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(pso);
				for (uint32_t pass{ 0 }; pass < kPasses; ++pass)
				{
					if (pass > 0)
					{
						ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);
					}
					const ComputeGoldenTexturePush push{ .destination = Device().GetUavIndex(texture), .width = kSize, .height = kSize, .passIndex = pass };
					ctx.SetPushConstants(push);
					ctx.Dispatch(kSize / 8, kSize / 8);
				}
				ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(texture) };
		// 式の形の検査(golden より先に): R は x だけ、G は y だけで決まり、G = R の転置、B は全画素で同じ、A = 255。
		uint32_t wrong{ 0 };
		const uint8_t b0{ image.PixelAt(0, 0)[2] };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const uint8_t* p{ image.PixelAt(x, y) };
				const bool ok{ p[0] == image.PixelAt(x, 0)[0] && p[1] == image.PixelAt(0, y)[1] && p[1] == image.PixelAt(y, x)[0]
					&& p[2] == b0 && p[3] == 255 };
				wrong += ok ? 0u : 1u;
			}
		}
		EXPECT_EQ(wrong, 0u) << "R = f(x) / G = f(y) / B 一定 / A = 255 の形になっていない";
		// B の最終値は 255 倍すると 195.4999... で .5 ちょうどに近い(GPU の変換によっては 196)。比較は既定の許容差 1。
		EXPECT_TRUE(MatchesGolden(image, "compute_multi_dispatch_texture.png"));

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(texture);
	}

	// 64 要素のグループごとに groupshared 経由で反転して書き、同じ配列で合計を縮約して末尾 4 語へ書く。
	TEST_F(GoldenComputeTest, SharedMemory)
	{
		constexpr uint32_t kCount{ 256 };
		constexpr uint32_t kGroups{ kCount / 64 };
		std::vector<uint32_t> input(kCount);
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			input[i] = i * 13u + 5u;
		}
		const rhi::BufferHandle source{ CreateSeededBuffer(input.data(), kCount * sizeof(uint32_t), rhi::BufferUsage::ShaderResource,
			u8"ComputeGoldenSharedInput") };
		const rhi::BufferHandle output{ Device().CreateBuffer({
			.sizeInBytes = (kCount + kGroups) * sizeof(uint32_t),
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"ComputeGoldenSharedOutput" }) };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenSharedMemory),
			.debugName = u8"ComputeGoldenSharedMemoryPSO" }) };
		const ComputeGoldenBufferPush push{ .rwBuffer = Device().GetUavIndex(output), .readBuffer = Device().GetSrvIndex(source), .elementCount = kCount };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(kGroups);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(output, (kCount + kGroups) * sizeof(uint32_t)) };
		const std::vector<uint32_t> words{ AsWords(bytes) };
		ASSERT_EQ(words.size(), static_cast<size_t>(kCount + kGroups));
		uint32_t wrong{ 0 };
		for (uint32_t g{ 0 }; g < kGroups; ++g)
		{
			uint32_t sum{ 0 };
			for (uint32_t t{ 0 }; t < 64; ++t)
			{
				wrong += (words[g * 64 + t] != input[g * 64 + 63 - t]) ? 1u : 0u;
				sum += input[g * 64 + t];
			}
			EXPECT_EQ(words[kCount + g], sum) << "グループ " << g << " の合計";
		}
		EXPECT_EQ(wrong, 0u) << "groupshared 経由の反転が崩れている(GroupMemoryBarrierWithGroupSync が効いていない?)";
		EXPECT_TRUE(MatchesGoldenBytes(ByteSpan(bytes), "compute_shared_memory.bin"));

		Device().DestroyPipeline(pso);
		Device().DestroyBuffer(output);
		Device().DestroyBuffer(source);
	}

	// 128x128 RGBA8 へ R = x/127、G = y/127、B = 8x8 チェッカーを書く。
	TEST_F(GoldenComputeTest, TextureWrite)
	{
		constexpr uint32_t kSize{ 128 };
		const TestImage image{ RunTextureWrite(kSize, u8"ComputeGoldenTextureWrite") };
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 1, [&](uint32_t x, uint32_t y) { return PatternTexel(x, y, kSize, kSize, 1.0f); }, first) };
		EXPECT_EQ(wrong, 0u) << "最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_texture_write.png"));
	}

	// SRV をサンプラ無しで Load(X 鏡映 + .gbra の並べ替え)して UAV へ書く。
	TEST_F(GoldenComputeTest, TextureLoad)
	{
		constexpr uint32_t kSize{ 64 };
		std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize * 4);
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				uint8_t* p{ pixels.data() + (static_cast<size_t>(y) * kSize + x) * 4 };
				p[0] = static_cast<uint8_t>(x * 255 / 63);
				p[1] = static_cast<uint8_t>(y * 255 / 63);
				p[2] = static_cast<uint8_t>(x < 16 ? 255 : 0);
				p[3] = 255;
			}
		}
		const rhi::TextureHandle source{ CreateComputeTexture(kSize, kSize, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R8G8B8A8_Unorm,
			rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination, u8"ComputeGoldenTextureLoadSource") };
		const rhi::TextureHandle target{ CreateComputeTexture(kSize, kSize, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R8G8B8A8_Unorm,
			rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource, u8"ComputeGoldenTextureLoadTarget") };
		UploadTexture(source, pixels.data(), 0, 0, rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute);
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenTextureLoad),
			.debugName = u8"ComputeGoldenTextureLoadPSO" }) };
		const ComputeGoldenTexturePush push{ .source = Device().GetSrvIndex(source), .destination = Device().GetUavIndex(target),
			.width = kSize, .height = kSize };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(kSize / 8, kSize / 8);
				ctx.TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImage image{ ReadbackRgba8(target) };
		// UNORM8 の Load → 書き込みは値が変わらないので、入力からの並べ替えと完全一致する。
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 0, [&](uint32_t x, uint32_t y)
			{
				const uint8_t* s{ pixels.data() + (static_cast<size_t>(y) * kSize + (kSize - 1 - x)) * 4 };
				return std::array<uint8_t, 4>{ s[1], s[2], s[0], s[3] };
			}, first) };
		EXPECT_EQ(wrong, 0u) << "最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_texture_load.png"));

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(target);
		Device().DestroyTexture(source);
	}

	// 64x64x4 の 2D 配列 / 3D へ 1 回の dispatch でレイヤ/深度ごとに tint (z+1)/4 を掛けたパターンを書く。2 つの golden はバイト同一。
	TEST_F(GoldenComputeTest, TextureWrite2DArray)
	{
		const TestImage image{ RunVolumeWrite(false) };
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 1, [](uint32_t x, uint32_t y)
			{
				const uint32_t z{ y / kVolumeSize };
				return PatternTexel(x, y % kVolumeSize, kVolumeSize, kVolumeSize, static_cast<float>(z + 1) / static_cast<float>(kVolumeSlices));
			}, first) };
		EXPECT_EQ(wrong, 0u) << "最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_texture_write_2d_array.png"));
	}

	TEST_F(GoldenComputeTest, TextureWrite3D)
	{
		const TestImage image{ RunVolumeWrite(true) };
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 1, [](uint32_t x, uint32_t y)
			{
				const uint32_t z{ y / kVolumeSize };
				return PatternTexel(x, y % kVolumeSize, kVolumeSize, kVolumeSize, static_cast<float>(z + 1) / static_cast<float>(kVolumeSlices));
			}, first) };
		EXPECT_EQ(wrong, 0u) << "最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_texture_write_3d.png"));
	}

	// 書き込みパターンでシードした 2D 配列 / 3D を SRV で Load し、X とレイヤ/深度を反転して .gbra で書く。
	TEST_F(GoldenComputeTest, TextureLoad2DArray)
	{
		TestImage source{};
		const TestImage image{ RunVolumeLoad(false, source) };
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 0, [&](uint32_t x, uint32_t y)
			{
				const uint32_t z{ y / kVolumeSize };
				const uint8_t* s{ source.PixelAt(kVolumeSize - 1 - x, (kVolumeSlices - 1 - z) * kVolumeSize + y % kVolumeSize) };
				return std::array<uint8_t, 4>{ s[1], s[2], s[0], s[3] };
			}, first) };
		EXPECT_EQ(wrong, 0u) << "シード結果からの並べ替えと一致しない。最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_texture_load_2d_array.png"));
	}

	TEST_F(GoldenComputeTest, TextureLoad3D)
	{
		TestImage source{};
		const TestImage image{ RunVolumeLoad(true, source) };
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 0, [&](uint32_t x, uint32_t y)
			{
				const uint32_t z{ y / kVolumeSize };
				const uint8_t* s{ source.PixelAt(kVolumeSize - 1 - x, (kVolumeSlices - 1 - z) * kVolumeSize + y % kVolumeSize) };
				return std::array<uint8_t, 4>{ s[1], s[2], s[0], s[3] };
			}, first) };
		EXPECT_EQ(wrong, 0u) << "シード結果からの並べ替えと一致しない。最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_texture_load_3d.png"));
	}

	// compute キューで共有テクスチャへ書き(TextureWrite と同じパターン)、graphics キューはその完了を GPU 側で待って
	// (WaitGpu(SyncPoint))サンプルして描く。CPU は最後に 1 回だけ待つ(途中で CPU が待つと、キュー間の GPU 待ちが
	// 無くても通ってしまう)。golden は compute_texture_write.png とバイト同一。
	TEST_F(GoldenComputeTest, QueueToRenderQueue)
	{
		constexpr uint32_t kSize{ 128 };
		const LinearColor black{ 0.0f, 0.0f, 0.0f, 1.0f };
		const rhi::TextureHandle shared{ CreateComputeTexture(kSize, kSize, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R8G8B8A8_Unorm,
			rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource, u8"ComputeGoldenHandoffShared") };
		const rhi::TextureHandle target{ CreateTarget(kSize, kSize, rhi::TextureFormat::R8G8B8A8_Unorm, black, rhi::TextureUsage::None,
			u8"ComputeGoldenHandoffTarget") };
		const rhi::PipelineHandle writePso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenTextureWrite),
			.debugName = u8"ComputeGoldenHandoffWritePSO" }) };
		const rhi::PipelineHandle drawPso{ CreateColorPipeline(AsBytes(shaders::g_VsFullscreen), AsBytes(shaders::g_PsSample2D), "ComputeGoldenHandoffDrawPSO") };
		const ComputeGoldenTexturePush writePush{ .destination = Device().GetUavIndex(shared), .width = kSize, .height = kSize };
		const ComputeGoldenSamplePush samplePush{ .texIndex = Device().GetSrvIndex(shared), .samplerSelect = 1 };

		// 1) compute キュー: Undefined → UNORDERED_ACCESS(このレイアウトはキュー種別に依存しない)へ移して書く。
		//    遷移の前後とも compute キューで扱えるアクセス(IsComputeQueueCompatible)だけを使う。
		static_assert(rhi::IsComputeQueueCompatible(rhi::PipelineAccess::UavCompute));
		rhi::CommandContext* computeContext{ Device().AcquireContext(rhi::CommandQueueType::Compute) };
		computeContext->TextureLayoutBarrier({ .texture = shared, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
		computeContext->SetPipeline(writePso);
		computeContext->SetPushConstants(writePush);
		computeContext->Dispatch(kSize / 8, kSize / 8);
		rhi::CommandContext* computeContexts[]{ computeContext };
		const rhi::SyncPoint written{ Device().GetQueue(rhi::CommandQueueType::Compute).Submit(computeContexts) };

		// 2) graphics キュー: compute の完了を GPU 側で待ってから UNORDERED_ACCESS → SrvPixel へ移し、1:1 でサンプルして描く。
		//    SrvPixel は compute キューで扱えないので、この遷移は graphics キュー側で行う。書き込みとの同期はフェンス待ちが済ませるが、
		//    遷移は同じコマンドリストの描画より前に終わる必要があるので externallySynchronized は使わない(通常の Sync/Access を付ける)。
		Device().GetQueue(rhi::CommandQueueType::Graphics).WaitGpu(written);
		rhi::CommandContext* graphicsContext{ Device().AcquireContext(rhi::CommandQueueType::Graphics) };
		const rhi::TextureBarrier toDraw[]{
			{ .texture = shared, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::SrvPixel },
			{ .texture = target, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::Rtv } };
		graphicsContext->TextureLayoutBarrier(toDraw);
		rhi::RenderingInfo info{};
		info.numColorAttachments = 1;
		info.colorAttachments[0] = { .texture = target, .action = rhi::RenderTargetAction::Clear_Store, .clearColor = black };
		graphicsContext->BeginRendering(info);
		graphicsContext->SetPipeline(drawPso);
		graphicsContext->SetPushConstants(samplePush);
		graphicsContext->Draw(3);
		graphicsContext->EndRendering();
		graphicsContext->TextureLayoutBarrier({ .texture = target, .before = rhi::PipelineAccess::Rtv, .after = rhi::PipelineAccess::CopySrc });
		rhi::CommandContext* graphicsContexts[]{ graphicsContext };
		const rhi::SyncPoint drawn{ Device().GetQueue(rhi::CommandQueueType::Graphics).Submit(graphicsContexts) };
		Device().WaitCpu(drawn);

		const TestImage image{ ReadbackRgba8(target) };
		std::string first{};
		const uint32_t wrong{ CountMismatches(image, 1, [&](uint32_t x, uint32_t y) { return PatternTexel(x, y, kSize, kSize, 1.0f); }, first) };
		EXPECT_EQ(wrong, 0u) << "compute キューの書き込みが graphics キューに見えていない?最初の不一致 " << first;
		EXPECT_TRUE(MatchesGolden(image, "compute_queue_to_render_queue.png"));

		Device().DestroyPipeline(drawPso);
		Device().DestroyPipeline(writePso);
		Device().DestroyTexture(target);
		Device().DestroyTexture(shared);
	}

	// バッファ → テクスチャ → バッファの往復を 16 回、1 つのコマンドリストで。往復ごとに前の dispatch の結果へ依存する。
	// 終了時 バッファ = 32、テクスチャ = 31。
	// 注(agfx からの縮小): agfx はバッファを structured view で持ち、「バッファ用 UAV バリア」と「テクスチャ用 UAV バリア」を
	// 交互に使って片方の入口だけ壊れていても検出する。Zen はバッファを RAW view(RWByteAddressBuffer)で持ち、バリアは
	// グローバルの Barrier(UavCompute, UavCompute) 1 種なので、検査はその 1 種による直列化に縮む。
	TEST_F(GoldenComputeTest, UavBarriers)
	{
		constexpr uint32_t kSize{ 4 };
		constexpr uint32_t kRoundTrips{ 16 };
		constexpr uint32_t kZero{ 0 };
		const rhi::BufferHandle buffer{ CreateSeededBuffer(&kZero, sizeof(kZero), rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			u8"ComputeGoldenUavBarrierBuffer") };
		const rhi::TextureHandle texture{ CreateComputeTexture(kSize, kSize, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R32G32B32A32_Float,
			rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::CopySource, u8"ComputeGoldenUavBarrierTexture") };
		const rhi::PipelineHandle toTexturePso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenTextureFromBuffer),
			.debugName = u8"ComputeGoldenTextureFromBufferPSO" }) };
		const rhi::PipelineHandle toBufferPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenBufferFromTexture),
			.debugName = u8"ComputeGoldenBufferFromTexturePSO" }) };
		const ComputeGoldenBufferPush push{ .rwBuffer = Device().GetUavIndex(buffer), .rwTexture = Device().GetUavIndex(texture),
			.width = kSize, .height = kSize };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				for (uint32_t i{ 0 }; i < kRoundTrips; ++i)
				{
					ctx.SetPipeline(toTexturePso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(1);
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);
					ctx.SetPipeline(toBufferPso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(1);
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);
				}
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
				ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const std::vector<uint32_t> words{ AsWords(ReadbackBuffer(buffer, sizeof(uint32_t))) };
		ASSERT_EQ(words.size(), 1u);
		EXPECT_EQ(words[0], 2 * kRoundTrips) << "往復のどこかでバリアが効かず、前の値を読んでいる";
		const TestImageF image{ ReadbackFloat4(texture) };
		ASSERT_EQ(image.rgba.size(), static_cast<size_t>(kSize) * kSize * 4);
		EXPECT_EQ(image.rgba[0], static_cast<float>(2 * kRoundTrips - 1));
		EXPECT_TRUE(MatchesGoldenHdr(image, "uav_barriers.hdr"));

		Device().DestroyPipeline(toBufferPso);
		Device().DestroyPipeline(toTexturePso);
		Device().DestroyTexture(texture);
		Device().DestroyBuffer(buffer);
	}

	// RGBA32F へ 1 を超える値(R = 1 + 8x/63、G = 1 + 8y/63、B = チェッカーで 9 / 1)を書く。UNORM なら飽和して golden と合わない。
	TEST_F(GoldenComputeTest, WriteHdrTexture)
	{
		constexpr uint32_t kSize{ 64 };
		const rhi::TextureHandle texture{ CreateComputeTexture(kSize, kSize, 1, rhi::TextureDimension::Texture2D, rhi::TextureFormat::R32G32B32A32_Float,
			rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource, u8"ComputeGoldenWriteHdr") };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenWriteHdr),
			.debugName = u8"ComputeGoldenWriteHdrPSO" }) };
		const ComputeGoldenTexturePush push{ .destination = Device().GetUavIndex(texture), .width = kSize, .height = kSize };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute });
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(kSize / 8, kSize / 8);
				ctx.TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImageF image{ ReadbackFloat4(texture) };
		ASSERT_EQ(image.rgba.size(), static_cast<size_t>(kSize) * kSize * 4);
		// golden(RGBE で量子化済み)より先に、浮動小数のまま式と比べる。
		uint32_t wrong{ 0 };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const float* p{ image.PixelAt(x, y) };
				const float r{ 1.0f + 8.0f * (static_cast<float>(x) / static_cast<float>(kSize - 1)) };
				const float g{ 1.0f + 8.0f * (static_cast<float>(y) / static_cast<float>(kSize - 1)) };
				const float b{ CheckerOn(x, y) ? 9.0f : 1.0f };
				const bool ok{ std::fabs(p[0] - r) <= 1.0e-5f && std::fabs(p[1] - g) <= 1.0e-5f && std::fabs(p[2] - b) <= 1.0e-5f && p[3] == 1.0f };
				wrong += ok ? 0u : 1u;
			}
		}
		EXPECT_EQ(wrong, 0u) << "(0,0) = (" << image.rgba[0] << "," << image.rgba[1] << "," << image.rgba[2] << "," << image.rgba[3] << ")";
		EXPECT_TRUE(MatchesGoldenHdr(image, "write_hdr_texture.hdr"));

		Device().DestroyPipeline(pso);
		Device().DestroyTexture(texture);
	}
}
// @thirdparty End - agfx
