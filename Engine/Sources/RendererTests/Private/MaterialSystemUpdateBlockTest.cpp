#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// MaterialSystem::UpdateBlock(Dynamic Material Instance の値更新。DynamicMaterialInstance.md):
// 登録済みブロックをその場で書き換え、次の Flush が「書き換え位置〜末尾」を GPU へ写す(append-only の追記分と統合)。
namespace zen
{
	namespace
	{
		class MaterialSystemUpdateBlockTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
					.rootSignature = MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
			}
			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				if (_readback.IsValid()) { _device->DestroyBuffer(_readback); }
				_pool.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** Flush → 永続バッファの先頭 bytes を readback して返す。 */
			std::vector<std::byte> FlushAndRead(MaterialSystem& materials, const uint64_t bytes)
			{
				if (!_readback.IsValid())
				{
					_readback = _device->CreateBuffer({ .sizeInBytes = 4096, .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback, .debugName = u8"MaterialSystemReadback" });
				}
				RenderGraph graph{ *_device, *_pool };
				materials.Flush(graph);
				const RGBufferHandle source{ materials.TrackedHandle(graph) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"MaterialSystemReadback", _readback,
					rhi::BufferDesc{ .sizeInBytes = 4096, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct ReadbackData final
				{
					RGBufferReadAccess src{};
				};
				const rhi::BufferHandle readback{ _readback };
				graph.AddComputePass<ReadbackData>(u8"MaterialSystemReadbackCopy",
					[&](ComputePassBuilder& builder, ReadbackData& data)
					{
						data.src = builder.Read(source, rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, bytes](const RenderGraphRegistry& registry, const ReadbackData& data, rhi::CommandContext& ctx)
					{
						ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.src), 0, bytes);
					});
				graph.Compile();
				const rhi::SyncPoint syncPoint{ graph.Execute() };
				_device->WaitCpu(syncPoint);
				std::vector<std::byte> result(bytes);
				std::memcpy(result.data(), _device->GetMappedAddress(_readback), bytes);
				return result;
			}

			static std::vector<std::byte> Pattern(const uint8_t seed, const size_t size = 32)
			{
				std::vector<std::byte> block(size);
				for (size_t i = 0; i < size; ++i) { block[i] = static_cast<std::byte>(seed + i); }
				return block;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			rhi::BufferHandle _readback{};
		};
	}

	TEST_F(MaterialSystemUpdateBlockTest, UpdateBlockRewritesInPlaceAndFlushUploadsOnlyFromDirtyOffset)
	{
		MaterialSystem materials{ *_device };
		const std::vector<std::byte> a{ Pattern(0x10) };
		const std::vector<std::byte> b{ Pattern(0x50) };
		const uint32_t offsetA{ materials.RegisterBlock(Span<const std::byte>{ a.data(), a.size() }) };
		const uint32_t offsetB{ materials.RegisterBlock(Span<const std::byte>{ b.data(), b.size() }) };
		ASSERT_EQ(offsetA, 0u);
		ASSERT_EQ(offsetB, 32u);

		// 初回 Flush(全量)。
		std::vector<std::byte> gpu{ FlushAndRead(materials, 64) };
		EXPECT_EQ(std::memcmp(gpu.data(), a.data(), 32), 0);
		EXPECT_EQ(std::memcmp(gpu.data() + 32, b.data(), 32), 0);

		// 追記なしの Flush は no-op(差分ゼロ)。読み戻しは同じ。
		gpu = FlushAndRead(materials, 64);
		EXPECT_EQ(std::memcmp(gpu.data(), a.data(), 32), 0);

		// A をその場で書き換える → 次の Flush が A から末尾(B 込み)を写す。B は不変のまま。
		const std::vector<std::byte> a2{ Pattern(0x90) };
		EXPECT_TRUE(materials.UpdateBlock(offsetA, Span<const std::byte>{ a2.data(), a2.size() }));
		gpu = FlushAndRead(materials, 64);
		EXPECT_EQ(std::memcmp(gpu.data(), a2.data(), 32), 0);
		EXPECT_EQ(std::memcmp(gpu.data() + 32, b.data(), 32), 0);

		// 書き換え + 追記が同じフレームに重なっても両方届く(dirty 位置 = min)。
		const std::vector<std::byte> b2{ Pattern(0xC0) };
		const std::vector<std::byte> c{ Pattern(0x30) };
		EXPECT_TRUE(materials.UpdateBlock(offsetB, Span<const std::byte>{ b2.data(), b2.size() }));
		const uint32_t offsetC{ materials.RegisterBlock(Span<const std::byte>{ c.data(), c.size() }) };
		ASSERT_EQ(offsetC, 64u);
		gpu = FlushAndRead(materials, 96);
		EXPECT_EQ(std::memcmp(gpu.data(), a2.data(), 32), 0);
		EXPECT_EQ(std::memcmp(gpu.data() + 32, b2.data(), 32), 0);
		EXPECT_EQ(std::memcmp(gpu.data() + 64, c.data(), 32), 0);

		// 部分書き換え(ブロック内の 4B)も届く。
		const std::byte four[4]{ std::byte{ 1 }, std::byte{ 2 }, std::byte{ 3 }, std::byte{ 4 } };
		EXPECT_TRUE(materials.UpdateBlock(offsetB + 8, Span<const std::byte>{ four, 4 }));
		gpu = FlushAndRead(materials, 96);
		EXPECT_EQ(std::memcmp(gpu.data() + 40, four, 4), 0);
		EXPECT_EQ(std::memcmp(gpu.data() + 32, b2.data(), 8), 0);

		// 範囲外 / 空は拒否(何も変えない)。
		EXPECT_FALSE(materials.UpdateBlock(offsetC + 1, Span<const std::byte>{ c.data(), c.size() }));
		EXPECT_FALSE(materials.UpdateBlock(0, Span<const std::byte>{}));
		EXPECT_FALSE(materials.UpdateBlock(1000, Span<const std::byte>{ four, 4 }));
	}

	/** 返した枠(ReleaseBlock)は次の登録が使い(first fit・余りは空きに残る)、再利用した中身も Flush で GPU に届く。 */
	TEST_F(MaterialSystemUpdateBlockTest, ReleasedBlockIsReusedAndUploaded)
	{
		MaterialSystem materials{ *_device };
		const std::vector<std::byte> a{ Pattern(0x10, 48) };
		const std::vector<std::byte> b{ Pattern(0x50) };
		const uint32_t offsetA{ materials.RegisterBlock(Span<const std::byte>{ a.data(), a.size() }) };
		const uint32_t offsetB{ materials.RegisterBlock(Span<const std::byte>{ b.data(), b.size() }) };
		ASSERT_EQ(offsetA, 0u);
		ASSERT_EQ(offsetB, 48u);
		(void)FlushAndRead(materials, 80);

		materials.ReleaseBlock(offsetA, 48);
		EXPECT_EQ(materials.FreeBytes(), 48u);
		const std::vector<std::byte> c{ Pattern(0x90) }; // 32B = A の枠の先頭へ。余り 16B は空きに残る
		const uint32_t offsetC{ materials.RegisterBlock(Span<const std::byte>{ c.data(), c.size() }) };
		EXPECT_EQ(offsetC, 0u) << "返した枠を使っていない";
		EXPECT_EQ(materials.FreeBytes(), 16u);
		const std::vector<std::byte> d{ Pattern(0x30) }; // 32B は余り(16B)に入らない = 末尾へ
		const uint32_t offsetD{ materials.RegisterBlock(Span<const std::byte>{ d.data(), d.size() }) };
		EXPECT_EQ(offsetD, 80u);

		const std::vector<std::byte> gpu{ FlushAndRead(materials, 112) };
		EXPECT_EQ(std::memcmp(gpu.data(), c.data(), 32), 0) << "再利用した枠の中身が GPU に届いていない";
		EXPECT_EQ(std::memcmp(gpu.data() + 48, b.data(), 32), 0) << "隣のブロックを壊した";
		EXPECT_EQ(std::memcmp(gpu.data() + 80, d.data(), 32), 0);
	}
}
