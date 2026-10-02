#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/Rhi.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

// @thirdparty Begin - agfx
// バッファ view のテスト(同じバッファの RAW 書き込み view と RAW 読み取り view の往復、定数バッファの読み)は agfx の
// src/agfx/agfx_tests/tests/test_buffer_view.cpp / test_buffer_view_constant.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		// ComputeGoldenBuffer.slang の cbuffer ComputeGoldenBufferPush と一致。
		struct BufferViewGoldenPush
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
		static_assert(sizeof(BufferViewGoldenPush) == 32);

		// ComputeGoldenBuffer.slang の ComputeGoldenParameters と一致(float4 は 16 バイト境界)。
		struct BufferViewGoldenParameters
		{
			uint32_t elementCount{ 0 };
			uint32_t seed{ 0 };
			uint32_t multiplier{ 0 };
			uint32_t bias{ 0 };
			float vector[4]{};
		};
		static_assert(sizeof(BufferViewGoldenParameters) == 32);
		static_assert(offsetof(BufferViewGoldenParameters, vector) == 16);

		[[nodiscard]] std::vector<uint32_t> BytesToWords(const std::vector<std::byte>& bytes)
		{
			std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
			std::memcpy(words.data(), bytes.data(), words.size() * sizeof(uint32_t));
			return words;
		}
	}

	class GoldenBufferViewTest : public GoldenRhiTest
	{
	};

	// 1 つのバッファに RAW 書き込み view(UAV)と RAW 読み取り view(SRV)。前半を UAV で書き、グローバルの UAV バリアの後、
	// 前半を SRV から Load4 で読んで 4 語の XOR を後半へ書く(同じバッファの別範囲)。
	TEST_F(GoldenBufferViewTest, ByteAddress)
	{
		constexpr uint32_t kCount{ 64 };
		constexpr uint64_t kBytes{ kCount * 2 * sizeof(uint32_t) };
		const rhi::BufferHandle buffer{ Device().CreateBuffer({
			.sizeInBytes = kBytes,
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"BufferViewGoldenByteAddress" }) };
		const uint32_t writeView{ Device().GetUavIndex(buffer) };
		const uint32_t readView{ Device().GetSrvIndex(buffer) };
		ASSERT_NE(writeView, rhi::InvalidBindlessIndex);
		ASSERT_NE(readView, rhi::InvalidBindlessIndex);
		const rhi::PipelineHandle writePso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenByteAddressWrite),
			.debugName = u8"BufferViewGoldenWritePSO" }) };
		const rhi::PipelineHandle readPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenByteAddressReadback),
			.debugName = u8"BufferViewGoldenReadbackPSO" }) };
		const BufferViewGoldenPush push{ .rwBuffer = writeView, .readBuffer = readView, .elementCount = kCount };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(writePso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute | rhi::PipelineAccess::SrvCompute);
				ctx.SetPipeline(readPso);
				ctx.SetPushConstants(push);
				ctx.Dispatch(1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(buffer, kBytes) };
		const std::vector<uint32_t> words{ BytesToWords(bytes) };
		ASSERT_EQ(words.size(), static_cast<size_t>(kCount * 2));
		uint32_t wrong{ 0 };
		for (uint32_t i{ 0 }; i < kCount; ++i)
		{
			wrong += (words[i] != 0xA5000000u + 3u * i + 7u) ? 1u : 0u;
			const uint32_t k{ i % (kCount / 4) };
			const uint32_t x{ words[4 * k] ^ words[4 * k + 1] ^ words[4 * k + 2] ^ words[4 * k + 3] };
			wrong += (words[kCount + i] != x) ? 1u : 0u;
		}
		EXPECT_EQ(wrong, 0u) << "RAW の書き込み → 読み取り(Load4)の往復が崩れている";
		EXPECT_TRUE(MatchesGoldenBytes(zen::Span<const std::byte>{ bytes.data(), bytes.size() }, "buffer_view_byte_address.bin"));

		Device().DestroyPipeline(readPso);
		Device().DestroyPipeline(writePso);
		Device().DestroyBuffer(buffer);
	}

	// 定数構造体 {elementCount, seed, multiplier, bias, float4 vector} を読み、要素ごとに 2 語を書く。
	// word0 = seed + t*multiplier + bias、word1 = float4 の全成分と elementCount から決まる定数(0x01F4003D)。
	// 注(agfx からの置き換え): agfx は定数を bindless の CONSTANT view(CBV ディスクリプタ)で渡す。Zen には CBV ディスクリプタが
	// 無い(定数バッファはルート CBV だけ)ので、ルート CBV b1(SetRootConstantBuffer(0, va))で渡す。
	// したがってこれは CBV ディスクリプタの生成・参照の検査ではなく、ルート CBV の GPU VA と定数のレイアウトの検査になる。
	TEST_F(GoldenBufferViewTest, ConstantRootCbv)
	{
		constexpr uint32_t kCount{ 64 };
		constexpr uint64_t kBytes{ kCount * 2 * sizeof(uint32_t) };
		const BufferViewGoldenParameters parameters{ .elementCount = kCount, .seed = 0x1234u, .multiplier = 37u, .bias = 11u,
			.vector = { 1.25f, 2.5f, 3.75f, 5.0f } };
		const rhi::BufferHandle constants{ CreateUploadBuffer(&parameters, sizeof(parameters), rhi::BufferUsage::Constant, u8"BufferViewGoldenConstants") };
		const rhi::GpuVirtualAddress constantsAddress{ Device().GetGpuAddress(constants) };
		ASSERT_NE(constantsAddress, 0u);
		EXPECT_EQ(constantsAddress % 256, 0u) << "ルート CBV の GPU VA は 256 バイト整列であること";
		const rhi::BufferHandle output{ Device().CreateBuffer({
			.sizeInBytes = kBytes,
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc,
			.memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"BufferViewGoldenConstantOutput" }) };
		const rhi::PipelineHandle pso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsGoldenConstantBuffer),
			.debugName = u8"BufferViewGoldenConstantPSO" }) };
		const BufferViewGoldenPush push{ .rwBuffer = Device().GetUavIndex(output), .elementCount = kCount };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.SetPipeline(pso);
				ctx.SetPushConstants(push);
				ctx.SetRootConstantBuffer(0, constantsAddress); // b1
				ctx.Dispatch(1);
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(output, kBytes) };
		const std::vector<uint32_t> words{ BytesToWords(bytes) };
		ASSERT_EQ(words.size(), static_cast<size_t>(kCount * 2));
		uint32_t wrong{ 0 };
		for (uint32_t t{ 0 }; t < kCount; ++t)
		{
			wrong += (words[2 * t] != 0x1234u + 37u * t + 11u) ? 1u : 0u;
			wrong += (words[2 * t + 1] != 0x01F4003Du) ? 1u : 0u;
		}
		EXPECT_EQ(wrong, 0u) << "定数の読む位置・型がずれている(先頭 = " << words[0] << ", " << words[1] << ")";
		EXPECT_TRUE(MatchesGoldenBytes(zen::Span<const std::byte>{ bytes.data(), bytes.size() }, "buffer_view_constant.bin"));

		Device().DestroyPipeline(pso);
		Device().DestroyBuffer(output);
		Device().DestroyBuffer(constants);
	}
}
// @thirdparty End - agfx
