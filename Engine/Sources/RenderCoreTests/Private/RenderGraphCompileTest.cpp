#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Misc/Path.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <ZnCore/Strings/String.h>
#include <ZnJson/JsonDocument.h>

#include <cstddef>
#include <ios>
#include <memory>
#include <ostream>
#include <ZnCore/Containers/Span.h>
#include <utility>
#include <vector>

namespace zen
{
	// GoogleTest は char8_t を ostream へ流せない(C++20 で operator<< が削除された)ため、
	// EXPECT_EQ 失敗時に String を生バイト列ではなく読める文字列として表示できるようにする。
	// 無名名前空間に置き、ADL(連想名前空間 zen)で拾わせつつTU内に閉じる(他テストとのODR衝突回避)。
	namespace
	{
		void PrintTo(const String& value, std::ostream* os)
		{
			os->write(AsChar(value.data()), static_cast<std::streamsize>(value.size()));
		}
	}
}

namespace zen::test
{
	namespace
	{
		class RenderGraphTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI device is not available.";
				}
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] RenderGraphResourcePool& Pool() { return *_pool; }

			[[nodiscard]] static rhi::TextureDesc ColorDesc()
			{
				rhi::TextureDesc desc{};
				desc.width = 64;
				desc.height = 64;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopySource;
				return desc;
			}

			[[nodiscard]] static rhi::BufferDesc BufferDesc()
			{
				return rhi::BufferDesc
				{
					.sizeInBytes = 256,
					.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource,
					.memory = rhi::MemoryAccess::GpuOnly,
					.debugName = u8"RenderGraphTestBuffer"
				};
			}

			[[nodiscard]] static rhi::TextureHandle ImportedTextureHandle(uint32_t index)
			{
				return rhi::TextureHandle{ .index = index, .generation = 1 };
			}

			[[nodiscard]] static rhi::BufferHandle ImportedBufferHandle(uint32_t index)
			{
				return rhi::BufferHandle{ .index = index, .generation = 1 };
			}

			[[nodiscard]] String Export(RenderGraph& graph, const char8_t* fileName)
			{
				IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
				const Path outputDirectory{ PathOps::Combine(Paths::SavedDirectory(), u8"RenderCoreTests") };
				EXPECT_TRUE(files.MakeDirectoryTree(outputDirectory));
				const Path path{ PathOps::Combine(outputDirectory, fileName) };
				EXPECT_TRUE(graph.ExportJson(path.c_str()));

				std::unique_ptr<IFileHandle> file{ files.OpenRead(path) };
				EXPECT_TRUE(file != nullptr);
				if (!file)
				{
					return {};
				}

				const int64_t fileSize{ file->Size() };
				EXPECT_GT(fileSize, 0);
				std::vector<std::byte> bytes(static_cast<size_t>(fileSize));
				EXPECT_TRUE(file->ReadExactly(zen::Span<std::byte>{ bytes.data(), bytes.size() }));
				return String{ AsUtf8(reinterpret_cast<const char*>(bytes.data()), bytes.size()) };
			}

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
		};

		struct PassDump final
		{
			String id{};
			String name{};
			String queue{};
			bool culled{ false };
			String batch{};
		};

		struct TextureBarrierDump final
		{
			String before{};
			String after{};
		};

		struct BarrierDump final
		{
			String scope{};
			String batch{};
			std::vector<TextureBarrierDump> textures{};
		};

		struct BatchDump final
		{
			String id{};
			String queue{};
			std::vector<String> passes{};
			std::vector<String> waitsOn{};
		};

		struct GraphDump final
		{
			std::vector<PassDump> passes{};
			std::vector<BarrierDump> barriers{};
			std::vector<BatchDump> batches{};
		};

		[[nodiscard]] String ReadString(const JsonValue& object, StringView name)
		{
			const JsonValue value{ object.Find(name) };
			EXPECT_TRUE(value.IsValid()) << AsChar(name.data());
			if (!value.IsString())
			{
				return {};
			}
			return String{ value.AsString() };
		}

		[[nodiscard]] bool ReadBool(const JsonValue& object, StringView name)
		{
			const JsonValue value{ object.Find(name) };
			EXPECT_TRUE(value.IsValid()) << AsChar(name.data());
			if (!value.IsBool())
			{
				return false;
			}
			return value.AsBool();
		}

		[[nodiscard]] std::vector<String> ReadStringArray(const JsonValue& object, StringView name)
		{
			std::vector<String> values{};
			const JsonValue array{ object.Find(name) };
			EXPECT_TRUE(array.IsValid()) << AsChar(name.data());
			if (!array.IsArray())
			{
				return values;
			}

			for (size_t i{ 0 }; i < array.Size(); ++i)
			{
				const JsonValue value{ array[i] };
				EXPECT_TRUE(value.IsString());
				if (value.IsString())
				{
					values.push_back(String{ value.AsString() });
				}
			}
			return values;
		}

		[[nodiscard]] GraphDump ParseGraphDump(const String& json)
		{
			JsonDocument document{};
			const bool ok{ document.Parse(json) };
			EXPECT_TRUE(ok) << AsChar(document.GetError().data());

			const JsonValue root{ document.Root() };
			EXPECT_TRUE(root.IsObject());

			GraphDump graph{};
			if (!root.IsObject())
			{
				return graph;
			}

			const JsonValue passes{ root.Find(u8"passes") };
			EXPECT_TRUE(passes.IsArray());
			for (size_t i{ 0 }; i < passes.Size(); ++i)
			{
				const JsonValue pass{ passes[i] };
				graph.passes.push_back(PassDump{
					.id = ReadString(pass, u8"id"),
					.name = ReadString(pass, u8"name"),
					.queue = ReadString(pass, u8"queue"),
					.culled = ReadBool(pass, u8"culled"),
					.batch = pass.HasMember(u8"batch") ? ReadString(pass, u8"batch") : String{},
				});
			}

			const JsonValue barriers{ root.Find(u8"barriers") };
			EXPECT_TRUE(barriers.IsArray());
			for (size_t i{ 0 }; i < barriers.Size(); ++i)
			{
				const JsonValue barrier{ barriers[i] };
				BarrierDump parsed{
					.scope = ReadString(barrier, u8"scope"),
					.batch = barrier.HasMember(u8"batch") ? ReadString(barrier, u8"batch") : String{},
				};

				const JsonValue textures{ barrier.Find(u8"textures") };
				EXPECT_TRUE(textures.IsValid());
				for (size_t t{ 0 }; t < textures.Size(); ++t)
				{
					const JsonValue texture{ textures[t] };
					parsed.textures.push_back(TextureBarrierDump{
						.before = ReadString(texture, u8"before"),
						.after = ReadString(texture, u8"after"),
					});
				}
				graph.barriers.push_back(std::move(parsed));
			}

			const JsonValue queueSyncs{ root.Find(u8"queueSyncs") };
			EXPECT_TRUE(queueSyncs.IsObject());
			if (queueSyncs.IsObject())
			{
				const JsonValue batches{ queueSyncs.Find(u8"batches") };
				EXPECT_TRUE(batches.IsArray());
				for (size_t i{ 0 }; i < batches.Size(); ++i)
				{
					const JsonValue batch{ batches[i] };
					graph.batches.push_back(BatchDump{
						.id = ReadString(batch, u8"id"),
						.queue = ReadString(batch, u8"queue"),
						.passes = ReadStringArray(batch, u8"passes"),
						.waitsOn = ReadStringArray(batch, u8"waitsOn"),
					});
				}
			}

			return graph;
		}

		[[nodiscard]] const PassDump* FindPass(const GraphDump& graph, StringView name)
		{
			for (const PassDump& pass : graph.passes)
			{
				if (pass.name == name)
				{
					return &pass;
				}
			}
			return nullptr;
		}

		[[nodiscard]] const BarrierDump* FindBarrier(const GraphDump& graph, StringView scope, StringView batch = {})
		{
			for (const BarrierDump& barrier : graph.barriers)
			{
				if (barrier.scope == scope && barrier.batch == batch)
				{
					return &barrier;
				}
			}
			return nullptr;
		}

		[[nodiscard]] const BatchDump* FindBatch(const GraphDump& graph, StringView id)
		{
			for (const BatchDump& batch : graph.batches)
			{
				if (batch.id == id)
				{
					return &batch;
				}
			}
			return nullptr;
		}
	}

	TEST_F(RenderGraphTest, CompileCullsUnusedTransientWritePass)
	{
		RenderGraph graph{ Device(), Pool() };
		const RGBufferHandle scratch{ graph.CreateBuffer(u8"UnusedScratch", BufferDesc()) };

		graph.AddComputePass<int>(
			u8"UnusedWrite",
			[&](ComputePassBuilder& builder, int& data)
			{
				data = 1;
				(void)builder.Write(scratch, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"cull_unused.json")) };

		const PassDump* const pass{ FindPass(dump, u8"UnusedWrite") };
		ASSERT_NE(pass, nullptr);
		EXPECT_TRUE(pass->culled);
		EXPECT_TRUE(pass->batch.empty());
		EXPECT_TRUE(dump.batches.empty());
	}

	TEST_F(RenderGraphTest, ImportedBackBufferWritesPresentEpilogueBarrier)
	{
		RenderGraph graph{ Device(), Pool() };
		const RGTextureHandle backBuffer{ graph.ImportTexture(
			u8"BackBuffer",
			ImportedTextureHandle(42),
			ColorDesc(),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Present) };

		graph.AddRasterPass<int>(
			u8"DrawBackBuffer",
			[&](RasterPassBuilder& builder, int& data)
			{
				data = 7;
				(void)builder.UseColorTarget(graph.CreateRTV(backBuffer), rhi::RenderTargetAction::Clear_Store);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"present_epilogue.json")) };

		const PassDump* const pass{ FindPass(dump, u8"DrawBackBuffer") };
		ASSERT_NE(pass, nullptr);
		EXPECT_FALSE(pass->culled);
		EXPECT_EQ(pass->batch, u8"batch0");

		const BarrierDump* const epilogue{ FindBarrier(dump, u8"epilogue") };
		ASSERT_NE(epilogue, nullptr);
		ASSERT_EQ(epilogue->textures.size(), 1);
		EXPECT_EQ(epilogue->textures[0].before, u8"Rtv");
		EXPECT_EQ(epilogue->textures[0].after, u8"Present");
	}

	TEST_F(RenderGraphTest, AsyncComputeReadAfterGraphicsWriteAddsQueueWait)
	{
		RenderGraph graph{ Device(), Pool() };
		RGTextureHandle texture{ graph.ImportTexture(
			u8"SharedTexture",
			ImportedTextureHandle(43),
			ColorDesc(),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::Undefined) };
		const RGBufferHandle output{ graph.ImportBuffer(
			u8"ComputeOutput",
			ImportedBufferHandle(44),
			BufferDesc(),
			rhi::PipelineAccess::Undefined,
			rhi::PipelineAccess::UavCompute) };

		graph.AddRasterPass<int>(
			u8"GraphicsWrite",
			[&](RasterPassBuilder& builder, int& data)
			{
				data = 1;
				texture = builder.UseColorTarget(graph.CreateRTV(texture), rhi::RenderTargetAction::Clear_Store);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.AddAsyncComputePass<int>(
			u8"ComputeRead",
			[&](ComputePassBuilder& builder, int& data)
			{
				data = 2;
				(void)builder.Read(graph.CreateSRV(texture));
				(void)builder.Write(output, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"async_compute_wait.json")) };

		const PassDump* const graphicsPass{ FindPass(dump, u8"GraphicsWrite") };
		ASSERT_NE(graphicsPass, nullptr);
		EXPECT_FALSE(graphicsPass->culled);
		EXPECT_EQ(graphicsPass->queue, u8"Graphics");
		EXPECT_EQ(graphicsPass->batch, u8"batch0");

		const PassDump* const computePass{ FindPass(dump, u8"ComputeRead") };
		ASSERT_NE(computePass, nullptr);
		EXPECT_FALSE(computePass->culled);
		EXPECT_EQ(computePass->queue, u8"Compute");
		EXPECT_EQ(computePass->batch, u8"batch1");

		const BatchDump* const graphicsBatch{ FindBatch(dump, u8"batch0") };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->queue, u8"Graphics");
		EXPECT_EQ(graphicsBatch->passes, std::vector<String>{ u8"P0" });
		EXPECT_TRUE(graphicsBatch->waitsOn.empty());

		const BatchDump* const computeBatch{ FindBatch(dump, u8"batch1") };
		ASSERT_NE(computeBatch, nullptr);
		EXPECT_EQ(computeBatch->queue, u8"Compute");
		EXPECT_EQ(computeBatch->passes, std::vector<String>{ u8"P1" });
		EXPECT_EQ(computeBatch->waitsOn, std::vector<String>{ u8"batch0" });

		const BarrierDump* const handoff{ FindBarrier(dump, u8"handoff", u8"batch0") };
		ASSERT_NE(handoff, nullptr);
		ASSERT_EQ(handoff->textures.size(), 1);
		EXPECT_EQ(handoff->textures[0].before, u8"Rtv");
		EXPECT_EQ(handoff->textures[0].after, u8"SrvCompute");
	}

	// **エイリアスのクロスキュー同期**: async compute が最後に使ったトランジェント A のメモリを、
	// 後続の graphics トランジェント B がエイリアスするとき、graphics バッチは compute バッチへの
	// wait edge を持たなければならない(バリアはキュー内順序のみ。edge なしだと並走 compute が A を
	// 使用中のメモリへ B が書く)。A/B に**リソース依存は無い**ので、従来はこの edge が出なかった穴。
	TEST_F(RenderGraphTest, AliasAcrossQueuesAddsWaitEdge)
	{
		RenderGraph graph{ Device(), Pool() };
		const RGBufferHandle sink{ graph.ImportBuffer(u8"Sink", ImportedBufferHandle(50), BufferDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };

		// A: compute が生成して読む(寿命は batch1 で終わる)。
		RGTextureHandle a{ graph.CreateTexture(u8"AliasA", ColorDesc()) };
		graph.AddAsyncComputePass<int>(u8"ComputeWriteA",
			[&](ComputePassBuilder& builder, int& data)
			{
				data = 1;
				(void)builder.Write(graph.CreateUAV(a));
				(void)builder.Write(sink, rhi::PipelineAccess::UavCompute); // 出力を持たせてカリング回避
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		// B: graphics が後で生成(A と無関係)。A のメモリにエイリアスされる。
		RGTextureHandle b{ graph.CreateTexture(u8"AliasB", ColorDesc()) };
		graph.AddRasterPass<int>(u8"GraphicsWriteB",
			[&](RasterPassBuilder& builder, int& data)
			{
				data = 2;
				b = builder.UseColorTarget(graph.CreateRTV(b), rhi::RenderTargetAction::Clear_Store);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"alias_cross_queue_wait.json")) };

		const PassDump* const computePass{ FindPass(dump, u8"ComputeWriteA") };
		const PassDump* const graphicsPass{ FindPass(dump, u8"GraphicsWriteB") };
		ASSERT_NE(computePass, nullptr);
		ASSERT_NE(graphicsPass, nullptr);
		EXPECT_FALSE(computePass->culled);
		EXPECT_FALSE(graphicsPass->culled);
		EXPECT_NE(computePass->batch, graphicsPass->batch);

		const BatchDump* const graphicsBatch{ FindBatch(dump, graphicsPass->batch.c_str()) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->queue, u8"Graphics");
		// 本題: B のバッチが A の compute バッチを待つ(エイリアス由来の edge)。
		EXPECT_EQ(graphicsBatch->waitsOn, std::vector<String>{ computePass->batch })
			<< "エイリアス先(graphics)がエイリアス元(async compute)のバッチを待っていない";
	}

	TEST_F(RenderGraphTest, CompileOnlyGraphReturnsTransientBuffersOnDestruction)
	{
		EXPECT_EQ(Pool().DebugInUseBufferCount(), 0u);
		{
			RenderGraph graph{ Device(), Pool() };
			const RGBufferHandle scratch{ graph.CreateBuffer(u8"CompileOnlyScratch", BufferDesc()) };

			graph.AddComputePass<int>(
				u8"KeepTransientAlive",
				[&](ComputePassBuilder& builder, int& data)
				{
					data = 1;
					(void)builder.Write(scratch, rhi::PipelineAccess::UavCompute);
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

			graph.Compile();
			EXPECT_EQ(Pool().DebugInUseBufferCount(), 1u);
		}
		EXPECT_EQ(Pool().DebugInUseBufferCount(), 0u);
	}
}
