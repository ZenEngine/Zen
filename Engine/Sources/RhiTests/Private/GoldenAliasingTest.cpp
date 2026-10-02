#include "GoldenTestCommon.h"
#include "../Shaders/Generated/GoldenShaders.h"
#include <ZnRhi/Rhi.h>
#include <cstddef>
#include <cstdint>
#include <vector>

// @thirdparty Begin - agfx
// メモリエイリアシングのテスト(1 枚分のヒープに 3 枚の一時テクスチャを時分割で置く / 出ていく側の長い書き込みと
// 入ってくる側の書き込みの順序)は agfx の src/agfx/agfx_tests/tests/test_aliasing.cpp と data/tests/golden を基に移植した。
// Copyright 2026 Amélie Heinrich
// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
namespace zen::test
{
	namespace
	{
		// Aliasing.slang の cbuffer AliasPushConstants と一致。
		struct AliasPush
		{
			uint32_t texture{ 0 };
			uint32_t buffer{ 0 };
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t pattern{ 0 };
			uint32_t iterations{ 0 };
		};
		static_assert(sizeof(AliasPush) == 24);

		constexpr uint32_t kTransientSize{ 4 };
		constexpr uint32_t kTransientCount{ 3 };

		constexpr uint32_t kHazardSize{ 64 };
		// agfx は 200000 回。Zen の検証は TDR(既定 2 秒)を避けたいので 1/10 にする(このテストは競合を確実に
		// 起こすものではなく、エイリアシングバリアが前の書き込みを待つことの粗い確認)。
		constexpr uint32_t kHazardIterations{ 20000 };
		constexpr float kHazardConstant{ 99.0f };

		[[nodiscard]] rhi::TextureCreateDesc FloatUavDesc(uint32_t size, rhi::TextureUsage extraUsage, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.format = rhi::TextureFormat::R32G32B32A32_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | extraUsage;
			desc.debugName = name;
			return desc;
		}
	}

	class GoldenAliasingTest : public GoldenRhiTest
	{
	};

	// 小さな 3 段のレンダーグラフ: 段ごとに一時テクスチャ(4x4 RGBA32F)へ模様を書き、永続のアキュムレータへ足す。
	// 3 枚とも 1 枚分しかないヒープのオフセット 0 に置く(ヒープが小さいこと自体が「3 枚が同じメモリを共有した」証拠)。
	// 段の切り替えは discard 付きのレイアウトバリア(エイリアシングの有効化)。
	TEST_F(GoldenAliasingTest, AliasHeapTransients)
	{
		const rhi::TextureCreateDesc desc{ FloatUavDesc(kTransientSize, rhi::TextureUsage::None, u8"AliasTransient") };
		const rhi::MemoryRequirements requirements{ Device().GetTextureMemoryRequirements(desc) };
		ASSERT_TRUE(requirements.sizeInBytes != 0 && requirements.alignment != 0) << "テクスチャの確保情報が 0";

		const uint64_t heapSize{ requirements.sizeInBytes };
		EXPECT_LT(heapSize, requirements.sizeInBytes * kTransientCount) << "ヒープが 3 枚を別々に置ける大きさになっている";
		const rhi::HeapHandle heap{ Device().CreateHeap(heapSize, rhi::ResidencyPriority::High, u8"AliasTransientHeap") };
		ASSERT_TRUE(heap.IsValid());

		rhi::TextureHandle textures[kTransientCount]{};
		for (uint32_t i{ 0 }; i < kTransientCount; ++i)
		{
			textures[i] = Device().CreateTexture(desc, heap, 0);
			ASSERT_TRUE(textures[i].IsValid()) << "一時テクスチャ " << i << " を配置できない";
		}

		constexpr uint32_t kTexelCount{ kTransientSize * kTransientSize };
		const uint32_t zeros[kTexelCount]{};
		const rhi::BufferHandle zeroUpload{ CreateUploadBuffer(zeros, sizeof(zeros), rhi::BufferUsage::CopySrc, u8"AliasAccumulatorZero") };
		const rhi::BufferHandle accumulator{ Device().CreateBuffer({ .sizeInBytes = sizeof(zeros),
			.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"AliasAccumulator" }) };

		const rhi::PipelineHandle patternPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAliasPattern), .debugName = u8"AliasPatternPSO" }) };
		const rhi::PipelineHandle accumulatePso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAliasAccumulate), .debugName = u8"AliasAccumulatePSO" }) };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(accumulator, 0, zeroUpload, 0, sizeof(zeros));
				ctx.Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::UavCompute);
				for (uint32_t phase{ 0 }; phase < kTransientCount; ++phase)
				{
					// 前の段(同じメモリの別テクスチャ)のアキュムレート読みと同期し、内容は引き継がない。
					ctx.TextureLayoutBarrier({ .texture = textures[phase],
						.before = phase == 0 ? rhi::PipelineAccess::Undefined : rhi::PipelineAccess::UavCompute,
						.after = rhi::PipelineAccess::UavCompute, .discard = true });

					const AliasPush push{ .texture = Device().GetUavIndex(textures[phase]), .buffer = Device().GetUavIndex(accumulator),
						.width = kTransientSize, .height = kTransientSize, .pattern = phase };
					ctx.SetPipeline(patternPso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(1, 1, 1);
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);

					ctx.SetPipeline(accumulatePso);
					ctx.SetPushConstants(push);
					ctx.Dispatch(1, 1, 1);
					// アキュムレータの読み書きを段の間で順序付ける(次の段の discard バリアの before でもある)。
					ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute);
				}
				ctx.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::CopySrc);
			});

		const std::vector<std::byte> bytes{ ReadbackBuffer(accumulator, sizeof(zeros)) };
		EXPECT_TRUE(MatchesGoldenBytes(bytes, "alias_heap_transients.bin"));

		Device().DestroyPipeline(accumulatePso);
		Device().DestroyPipeline(patternPso);
		Device().DestroyBuffer(accumulator);
		Device().DestroyBuffer(zeroUpload);
		for (const rhi::TextureHandle texture : textures)
		{
			Device().DestroyTexture(texture);
		}
		Device().DestroyHeap(heap);
	}

	// 同じオフセットの A / B: A へ長く書き続けた後、エイリアシングバリア(discard)で B へ切り替えて 99.0 を書く。
	// バリアが A の書き込みを待たなければ、遅れて着いた A の値が B に混ざる。golden なし(期待値は定数)。
	TEST_F(GoldenAliasingTest, AliasHazardOrdering)
	{
		// A / B は同じ記述(B のリードバックのため両方 CopySource 付き)。
		const rhi::TextureCreateDesc descA{ FloatUavDesc(kHazardSize, rhi::TextureUsage::CopySource, u8"AliasHazardA") };
		const rhi::TextureCreateDesc descB{ FloatUavDesc(kHazardSize, rhi::TextureUsage::CopySource, u8"AliasHazardB") };
		const rhi::MemoryRequirements reqA{ Device().GetTextureMemoryRequirements(descA) };
		const rhi::MemoryRequirements reqB{ Device().GetTextureMemoryRequirements(descB) };
		ASSERT_TRUE(reqA.sizeInBytes != 0 && reqB.sizeInBytes != 0);
		const uint64_t heapSize{ reqA.sizeInBytes > reqB.sizeInBytes ? reqA.sizeInBytes : reqB.sizeInBytes };
		const rhi::HeapHandle heap{ Device().CreateHeap(heapSize, rhi::ResidencyPriority::High, u8"AliasHazardHeap") };
		ASSERT_TRUE(heap.IsValid());
		const rhi::TextureHandle a{ Device().CreateTexture(descA, heap, 0) };
		const rhi::TextureHandle b{ Device().CreateTexture(descB, heap, 0) };
		ASSERT_TRUE(a.IsValid());
		ASSERT_TRUE(b.IsValid());

		const rhi::PipelineHandle longPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAliasLongWrite), .debugName = u8"AliasLongWritePSO" }) };
		const rhi::PipelineHandle patternPso{ Device().CreateComputePipeline({ .computeShader = AsBytes(shaders::g_CsAliasPattern), .debugName = u8"AliasHazardPatternPSO" }) };
		constexpr uint32_t kGroups{ (kHazardSize + 7) / 8 };

		SubmitAndWait(rhi::CommandQueueType::Graphics, [&](rhi::CommandContext& ctx)
			{
				ctx.TextureLayoutBarrier({ .texture = a, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::UavCompute, .discard = true });
				ctx.SetPipeline(longPso);
				ctx.SetPushConstants(AliasPush{ .texture = Device().GetUavIndex(a), .width = kHazardSize, .height = kHazardSize, .iterations = kHazardIterations });
				ctx.Dispatch(kGroups, kGroups, 1);

				// A の書き込みと同期して B を有効化する。
				ctx.TextureLayoutBarrier({ .texture = b, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::UavCompute, .discard = true });
				ctx.SetPipeline(patternPso);
				ctx.SetPushConstants(AliasPush{ .texture = Device().GetUavIndex(b), .width = kHazardSize, .height = kHazardSize, .pattern = 3 });
				ctx.Dispatch(kGroups, kGroups, 1);
				ctx.TextureLayoutBarrier({ .texture = b, .before = rhi::PipelineAccess::UavCompute, .after = rhi::PipelineAccess::CopySrc });
			});

		const TestImageF image{ ReadbackFloat4(b) };
		ASSERT_EQ(image.rgba.size(), static_cast<size_t>(kHazardSize) * kHazardSize * 4);
		for (uint32_t y{ 0 }; y < kHazardSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kHazardSize; ++x)
			{
				const float* p{ image.PixelAt(x, y) };
				ASSERT_TRUE(p[0] == kHazardConstant && p[1] == kHazardConstant && p[2] == kHazardConstant && p[3] == kHazardConstant)
					<< "(" << x << "," << y << ") = (" << p[0] << "," << p[1] << "," << p[2] << "," << p[3] << ") 期待 99";
			}
		}

		Device().DestroyPipeline(patternPso);
		Device().DestroyPipeline(longPso);
		Device().DestroyTexture(b);
		Device().DestroyTexture(a);
		Device().DestroyHeap(heap);
	}
}
// @thirdparty End - agfx
