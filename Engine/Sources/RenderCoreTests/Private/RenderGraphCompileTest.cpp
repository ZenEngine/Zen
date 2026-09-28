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
#include <algorithm>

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
			String pass{}; // scope == "pass" のときの所属パス id(P0..)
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
					.pass = barrier.HasMember(u8"pass") ? ReadString(barrier, u8"pass") : String{},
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

	// 同じ版の深度を「async compute の SRV 読み」と「グラフィックスの readOnly DSV」が読む場合: 和集合
	// (SrvCompute|DsvRead)の D3D12 レイアウトは DIRECT_QUEUE_GENERIC_READ(direct キュー専用)なので、compute キューの
	// 読み手は和集合のうち compute 互換部分(SrvCompute)へだけ遷移し、後続のグラフィックスの読み手が和集合全体へ
	// 遷移し直す(旧: compute キューが direct 専用レイアウトのまま読み、GPU-based validation で落ちた = SSAO async)。
	TEST_F(RenderGraphTest, AsyncComputeReadOfDepthExcludesDirectOnlyReadAccess)
	{
		RenderGraph graph{ Device(), Pool() };
		rhi::TextureDesc depthDesc{};
		depthDesc.width = 64;
		depthDesc.height = 64;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil | rhi::TextureUsage::ShaderResource;
		RGTextureHandle depth{ graph.ImportTexture(u8"SharedDepth", ImportedTextureHandle(60), depthDesc,
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
		RGTextureHandle color{ graph.ImportTexture(u8"SharedColor", ImportedTextureHandle(61), ColorDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
		const RGBufferHandle output{ graph.ImportBuffer(u8"ComputeOutput", ImportedBufferHandle(62), BufferDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };

		graph.AddRasterPass<int>(u8"DepthWrite",
			[&](RasterPassBuilder& builder, int& data)
			{
				data = 1;
				depth = builder.UseDepthTarget(graph.CreateDSV(depth), rhi::DepthStencilTargetAction::Clear_Store, 0.0f);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});
		graph.AddAsyncComputePass<int>(u8"ComputeReadDepth",
			[&](ComputePassBuilder& builder, int& data)
			{
				data = 2;
				(void)builder.Read(graph.CreateSRV(depth));
				(void)builder.Write(output, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});
		graph.AddRasterPass<int>(u8"ReadOnlyDepthTest",
			[&](RasterPassBuilder& builder, int& data)
			{
				data = 3;
				color = builder.UseColorTarget(graph.CreateRTV(color), rhi::RenderTargetAction::Clear_Store);
				(void)builder.UseDepthTarget(graph.CreateDSV(depth), rhi::DepthStencilTargetAction::Load_Store, 0.0f,
					/*readOnly*/ true);
			},
			[](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {});

		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"async_depth_read_subset.json")) };

		// バッチ: 書き(graphics) → async 読み(compute) → readOnly DSV(graphics)。
		const PassDump* const writePass{ FindPass(dump, u8"DepthWrite") };
		const PassDump* const computePass{ FindPass(dump, u8"ComputeReadDepth") };
		const PassDump* const dsvPass{ FindPass(dump, u8"ReadOnlyDepthTest") };
		ASSERT_NE(writePass, nullptr);
		ASSERT_NE(computePass, nullptr);
		ASSERT_NE(dsvPass, nullptr);
		EXPECT_EQ(writePass->queue, u8"Graphics");
		EXPECT_EQ(computePass->queue, u8"Compute");
		EXPECT_EQ(dsvPass->queue, u8"Graphics");
		ASSERT_NE(writePass->batch, computePass->batch);
		ASSERT_NE(computePass->batch, dsvPass->batch);

		// 同期 1: compute の読みは、DsvWrite → SrvCompute のハンドオフ遷移(書きのバッチ末尾)の完了を待つ。
		const BatchDump* const computeBatch{ FindBatch(dump, computePass->batch) };
		ASSERT_NE(computeBatch, nullptr);
		EXPECT_NE(std::find(computeBatch->waitsOn.begin(), computeBatch->waitsOn.end(), writePass->batch), computeBatch->waitsOn.end())
			<< "compute バッチがハンドオフ元のグラフィックスバッチを待たない";
		// 同期 2: グラフィックス側で和集合(direct 専用レイアウト)へ戻す遷移は、compute の読みの完了を待ってから。
		const BatchDump* const dsvBatch{ FindBatch(dump, dsvPass->batch) };
		ASSERT_NE(dsvBatch, nullptr);
		EXPECT_NE(std::find(dsvBatch->waitsOn.begin(), dsvBatch->waitsOn.end(), computePass->batch), dsvBatch->waitsOn.end())
			<< "compute が読んでいる間にグラフィックスがレイアウトを変え得る(待機なし)";

		const BarrierDump* const handoff{ FindBarrier(dump, u8"handoff", writePass->batch) };
		ASSERT_NE(handoff, nullptr);
		bool depthToCompute{ false };
		for (const TextureBarrierDump& barrier : handoff->textures)
		{
			depthToCompute = depthToCompute || (barrier.before == u8"DsvWrite" && barrier.after == u8"SrvCompute");
			EXPECT_NE(barrier.after, u8"SrvCompute|DsvRead") << "compute キューの読みが direct 専用の和集合へ遷移している";
		}
		EXPECT_TRUE(depthToCompute) << "compute キューの読み手は SrvCompute だけへ遷移する";

		// 遷移位置: 戻しの遷移は readOnly DSV を使うグラフィックスのパス自身に付く(compute キュー側で direct 専用
		// レイアウトへ遷移しない)。
		bool backToUnion{ false };
		for (const BarrierDump& barrier : dump.barriers)
		{
			if (barrier.scope != u8"pass" || barrier.pass != dsvPass->id)
			{
				continue;
			}
			for (const TextureBarrierDump& texture : barrier.textures)
			{
				backToUnion = backToUnion || (texture.before == u8"SrvCompute" && texture.after == u8"SrvCompute|DsvRead");
			}
		}
		EXPECT_TRUE(backToUnion) << "後続のグラフィックスの読み手が和集合へ遷移し直す";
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

	// 割り当ての無いフレームが FramesUntilHeapRelease 続いたヒープは破棄され、空いたスロットは次の新規ヒープが再利用する。
	// 割り当てが生きている間は何フレーム経っても破棄しない。
	TEST_F(RenderGraphTest, PoolReleasesIdleHeapsAndReusesSlot)
	{
		constexpr uint32_t releaseFrames{ RenderGraphResourcePool::FramesUntilHeapRelease };

		// 生きている割り当てがあるヒープは残る。
		const RenderGraphResourcePool::TransientTexture held{ Pool().AcquireTexture(ColorDesc(), u8"PoolHeapHeld") };
		ASSERT_TRUE(held.handle.IsValid());
		EXPECT_EQ(Pool().DebugLiveHeapCount(), 1u);
		for (uint32_t frame{ 0 }; frame < releaseFrames + 4; ++frame)
		{
			Pool().EndFrame();
		}
		EXPECT_EQ(Pool().DebugLiveHeapCount(), 1u) << "割り当てが生きているヒープを破棄した";

		// 解放後、releaseFrames - 1 フレームまでは残り、releaseFrames フレーム目で破棄される。
		Pool().ReleaseTexture(held.allocationId, rhi::PipelineAccess::Rtv);
		for (uint32_t frame{ 0 }; frame + 1 < releaseFrames; ++frame)
		{
			Pool().EndFrame();
		}
		EXPECT_EQ(Pool().DebugLiveHeapCount(), 1u);
		Pool().EndFrame();
		EXPECT_EQ(Pool().DebugLiveHeapCount(), 0u);
		EXPECT_EQ(Pool().DebugHeapCount(), 1u) << "破棄したヒープのスロットは空きとして残る";
		EXPECT_EQ(Pool().DebugHeapSizeInBytes(0), 0u);

		// 新しいヒープは空きスロット(index 0)を再利用し、先行アクセスの無い白紙のメモリとして渡される。
		const RenderGraphResourcePool::TransientTexture again{ Pool().AcquireTexture(ColorDesc(), u8"PoolHeapAgain") };
		ASSERT_TRUE(again.handle.IsValid());
		EXPECT_EQ(again.heapIndex, 0u);
		EXPECT_EQ(again.aliasingBefore, rhi::PipelineAccess::Undefined);
		EXPECT_EQ(Pool().DebugLiveHeapCount(), 1u);
		EXPECT_EQ(Pool().DebugHeapCount(), 1u);
		Pool().ReleaseTexture(again.allocationId, rhi::PipelineAccess::Rtv);

		// 使い続けている(毎フレーム取得・解放する)ヒープは破棄しない。
		for (uint32_t frame{ 0 }; frame < releaseFrames + 4; ++frame)
		{
			const RenderGraphResourcePool::TransientTexture perFrame{ Pool().AcquireTexture(ColorDesc(), u8"PoolHeapPerFrame") };
			Pool().ReleaseTexture(perFrame.allocationId, rhi::PipelineAccess::Rtv);
			Pool().EndFrame();
		}
		EXPECT_EQ(Pool().DebugLiveHeapCount(), 1u);
	}
}
