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
#include <ZnCore/Console/Console.h>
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
			String split{}; // "none" / "begin" / "end"
		};

		struct BarrierDump final
		{
			String scope{};
			String batch{};
			String pass{}; // scope == "pass" のときの所属パス id(P0..)
			std::vector<TextureBarrierDump> textures{};
		};

		/** 待ち点(queueSyncs.batches[].waitPoints[])。beforePass のパスの直前で waitBatch の完了を待つ。 */
		struct WaitPointDump final
		{
			String waitBatch{};
			String beforePass{};
			String reason{};
		};

		struct BatchDump final
		{
			String id{};
			String queue{};
			std::vector<String> passes{};
			std::vector<String> waitsOn{};
			std::vector<WaitPointDump> waitPoints{};
			bool waitsPreviousGraphics{ false }; // 先頭にグラフィックスが無いグラフのコンピュートバッチ(前のグラフの末尾を先頭で待つ)
		};

		/** トランジェントテクスチャの配置(aliases[])。 */
		struct AliasDump final
		{
			String resource{};
			int64_t heap{ 0 };
			int64_t offset{ 0 };
			int64_t size{ 0 };
		};

		struct ResourceDump final
		{
			String id{};   // T0.. / B0..
			String name{};
		};

		struct GraphDump final
		{
			std::vector<PassDump> passes{};
			std::vector<ResourceDump> resources{};
			std::vector<BarrierDump> barriers{};
			std::vector<BatchDump> batches{};
			std::vector<AliasDump> aliases{};
			bool waitAtDependency{ true }; // queueSyncs.waitAtDependency(コンパイル時の r.RenderGraph.WaitAtDependency)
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

			const JsonValue resources{ root.Find(u8"resources") };
			EXPECT_TRUE(resources.IsArray());
			for (size_t i{ 0 }; i < resources.Size(); ++i)
			{
				const JsonValue resource{ resources[i] };
				graph.resources.push_back(ResourceDump{
					.id = ReadString(resource, u8"id"),
					.name = ReadString(resource, u8"name"),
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
						.split = ReadString(texture, u8"split"),
					});
				}
				graph.barriers.push_back(std::move(parsed));
			}

			const JsonValue aliases{ root.Find(u8"aliases") };
			EXPECT_TRUE(aliases.IsArray());
			for (size_t i{ 0 }; i < aliases.Size(); ++i)
			{
				const JsonValue alias{ aliases[i] };
				graph.aliases.push_back(AliasDump{
					.resource = ReadString(alias, u8"resource"),
					.heap = alias.Find(u8"heap").AsInt64(-1),
					.offset = alias.Find(u8"offset").AsInt64(-1),
					.size = alias.Find(u8"size").AsInt64(-1),
				});
			}

			const JsonValue queueSyncs{ root.Find(u8"queueSyncs") };
			EXPECT_TRUE(queueSyncs.IsObject());
			if (queueSyncs.IsObject())
			{
				graph.waitAtDependency = ReadBool(queueSyncs, u8"waitAtDependency");
				const JsonValue batches{ queueSyncs.Find(u8"batches") };
				EXPECT_TRUE(batches.IsArray());
				for (size_t i{ 0 }; i < batches.Size(); ++i)
				{
					const JsonValue batch{ batches[i] };
					BatchDump parsed{
						.id = ReadString(batch, u8"id"),
						.queue = ReadString(batch, u8"queue"),
						.passes = ReadStringArray(batch, u8"passes"),
						.waitsOn = ReadStringArray(batch, u8"waitsOn"),
					};
					parsed.waitsPreviousGraphics = ReadBool(batch, u8"waitsPreviousGraphics");
					const JsonValue waitPoints{ batch.Find(u8"waitPoints") };
					EXPECT_TRUE(waitPoints.IsArray());
					for (size_t w{ 0 }; w < waitPoints.Size(); ++w)
					{
						const JsonValue waitPoint{ waitPoints[w] };
						parsed.waitPoints.push_back(WaitPointDump{
							.waitBatch = ReadString(waitPoint, u8"waitBatch"),
							.beforePass = ReadString(waitPoint, u8"beforePass"),
							.reason = ReadString(waitPoint, u8"reason"),
						});
					}
					graph.batches.push_back(std::move(parsed));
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

		/** 資源名 → 資源 id(T0.. / B0..)。同名があれば最初のもの。 */
		[[nodiscard]] String FindResourceId(const GraphDump& graph, StringView name)
		{
			for (const ResourceDump& resource : graph.resources)
			{
				if (resource.name == name)
				{
					return resource.id;
				}
			}
			return {};
		}

		[[nodiscard]] const AliasDump* FindAlias(const GraphDump& graph, StringView resource)
		{
			for (const AliasDump& alias : graph.aliases)
			{
				if (alias.resource == resource)
				{
					return &alias;
				}
			}
			return nullptr;
		}

		/** scope == "pass" で pass id が一致するバリア一覧(Rtv→SrvPixel 等のテクスチャ遷移の split 種別を見る)。 */
		[[nodiscard]] std::vector<TextureBarrierDump> PassTextureBarriers(const GraphDump& graph, StringView passId)
		{
			std::vector<TextureBarrierDump> result{};
			for (const BarrierDump& barrier : graph.barriers)
			{
				if (barrier.scope == u8"pass" && barrier.pass == passId)
				{
					result.insert(result.end(), barrier.textures.begin(), barrier.textures.end());
				}
			}
			return result;
		}

		[[nodiscard]] bool HasTextureBarrier(const std::vector<TextureBarrierDump>& barriers, StringView before, StringView after, StringView split)
		{
			for (const TextureBarrierDump& barrier : barriers)
			{
				if (barrier.before == before && barrier.after == after && barrier.split == split)
				{
					return true;
				}
			}
			return false;
		}

		/** r.RenderGraph.WaitAtDependency をテストの間だけ変える(終了時に値と優先度を戻す)。 */
		class ScopedWaitAtDependency final
		{
		public:
			explicit ScopedWaitAtDependency(const char8_t* value)
				: _cvar{ ConsoleRegistry::Get().FindCVar(u8"r.RenderGraph.WaitAtDependency") }
			{
				EXPECT_NE(_cvar, nullptr) << "r.RenderGraph.WaitAtDependency が登録されていない";
				if (_cvar != nullptr)
				{
					_saved = _cvar->CaptureState();
					EXPECT_TRUE(_cvar->SetFromString(value, CVarSetBy::Console));
				}
			}
			~ScopedWaitAtDependency()
			{
				if (_cvar != nullptr)
				{
					(void)_cvar->RestoreState(_saved);
				}
			}
			ScopedWaitAtDependency(const ScopedWaitAtDependency&) = delete;
			ScopedWaitAtDependency& operator=(const ScopedWaitAtDependency&) = delete;
		private:
			ICVar* _cvar{ nullptr };
			CVarState _saved{};
		};

		/**
		* 待ち点のテスト用グラフ: graphics A(X を書く)→ async compute C(X を読み Y を書く)→ graphics B(独立)→ graphics D(Y を読む)。
		* 全部 import 資源(エイリアス edge を混ぜない)。期待: batch2 = {B, D} が batch1 = {C} を D の直前で待つ。
		*/
		void BuildFirstDependentGraph(RenderGraph& graph, const rhi::TextureDesc& colorDesc, const rhi::BufferDesc& bufferDesc)
		{
			RGTextureHandle x{ graph.ImportTexture(u8"X", rhi::TextureHandle{ .index = 70, .generation = 1 }, colorDesc,
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			RGTextureHandle z{ graph.ImportTexture(u8"Z", rhi::TextureHandle{ .index = 71, .generation = 1 }, colorDesc,
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			RGTextureHandle w{ graph.ImportTexture(u8"W", rhi::TextureHandle{ .index = 72, .generation = 1 }, colorDesc,
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			const RGBufferHandle y{ graph.ImportBuffer(u8"Y", rhi::BufferHandle{ .index = 73, .generation = 1 }, bufferDesc,
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };

			graph.AddRasterPass<uint32_t>(u8"A_GraphicsWriteX",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 1;
					x = builder.UseColorTarget(graph.CreateRTV(x), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.AddAsyncComputePass<uint32_t>(u8"C_ComputeReadXWriteY",
				[&](ComputePassBuilder& builder, uint32_t& data)
				{
					data = 2;
					(void)builder.Read(graph.CreateSRV(x));
					(void)builder.Write(y, rhi::PipelineAccess::UavCompute);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.AddRasterPass<uint32_t>(u8"B_GraphicsIndependent",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 3;
					z = builder.UseColorTarget(graph.CreateRTV(z), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.AddRasterPass<uint32_t>(u8"D_GraphicsReadY",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 4;
					(void)builder.Read(y, rhi::PipelineAccess::SrvPixel);
					w = builder.UseColorTarget(graph.CreateRTV(w), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.Compile();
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

	// GPU メモリのダンプ / VRAM ビュー用の内訳(Docs/Design/GpuMemoryView.md): ヒープの大きさ・そのフレームのピーク・置いたテクスチャの
	// 論理サイズを分けて返す。寿命の重ならないテクスチャは同じメモリを使うので、ピークは論理サイズの合計より小さい。
	TEST_F(RenderGraphTest, PoolMemoryStatsSeparateHeapSizePeakAndLogicalSize)
	{
		rhi::TextureDesc big{ ColorDesc() };
		big.width = 1024;
		big.height = 1024; // 4 MB(64 KB の倍数 = ページ数がそのまま決まる)
		// フレーム 1: A と B が同時に生きる → A を返してから C(A の場所へ重なる)。同時に生きるのは最大 2 枚。
		const RenderGraphResourcePool::TransientTexture a{ Pool().AcquireTexture(big, u8"StatsA") };
		const RenderGraphResourcePool::TransientTexture b{ Pool().AcquireTexture(big, u8"StatsB") };
		Pool().ReleaseTexture(a.allocationId, rhi::PipelineAccess::Rtv);
		const RenderGraphResourcePool::TransientTexture c{ Pool().AcquireTexture(big, u8"StatsC") };
		Pool().ReleaseTexture(b.allocationId, rhi::PipelineAccess::Rtv);
		Pool().ReleaseTexture(c.allocationId, rhi::PipelineAccess::Rtv);
		Pool().EndFrame();

		const RenderGraphResourcePool::MemoryStats stats{ Pool().CollectMemoryStats() };
		ASSERT_EQ(stats.heaps.size(), 1u);
		const uint64_t textureBytes{ a.sizeInBytes };
		ASSERT_GT(textureBytes, 0u);
		EXPECT_EQ(stats.heaps[0].sizeBytes, Pool().DebugHeapSizeInBytes(stats.heaps[0].heapIndex));
		EXPECT_EQ(stats.heaps[0].peakUsedBytes, textureBytes * 2) << "同時に生きていた 2 枚がピークになっていない";
		EXPECT_LE(stats.heaps[0].peakUsedBytes, stats.heaps[0].sizeBytes);
		EXPECT_EQ(stats.heaps[0].liveAllocations, 0u);

		// 論理リソースは取得 1 回 = 1 件(C が A の場所へ重なっても別の件・取得時の名前)。論理サイズの合計 = 3 枚 > ピーク。
		ASSERT_EQ(stats.textures.size(), 3u);
		const char8_t* const expectedNames[]{ u8"StatsA", u8"StatsB", u8"StatsC" };
		uint64_t logicalBytes{ 0 };
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			EXPECT_EQ(stats.textures[i].name, String{ expectedNames[i] });
			EXPECT_EQ(stats.textures[i].heapIndex, stats.heaps[0].heapIndex);
			EXPECT_EQ(stats.textures[i].sizeBytes, textureBytes);
			logicalBytes += stats.textures[i].sizeBytes;
		}
		EXPECT_EQ(stats.textures[2].offsetInBytes, stats.textures[0].offsetInBytes) << "C は A の場所へ重なるはず";
		EXPECT_EQ(logicalBytes, textureBytes * 3);
		EXPECT_GT(logicalBytes, stats.heaps[0].peakUsedBytes);

		// 見出しのキャッシュは C が A の見出しを共有する(2 件・名前は作ったときの A)。論理サイズの集計には使わない。
		EXPECT_EQ(stats.placedTextures.size(), 2u);
		for (const RenderGraphResourcePool::PlacedTextureMemoryStats& placed : stats.placedTextures)
		{
			EXPECT_EQ(placed.framesSinceUse, 1u) << "直近に終わったフレームで使った見出しは 1";
		}

		// 次のフレームに何も置かなければ、ピークは 0・取得の一覧は空になる(前のフレームの値を持ち越さない)。
		Pool().EndFrame();
		const RenderGraphResourcePool::MemoryStats idle{ Pool().CollectMemoryStats() };
		EXPECT_EQ(idle.heaps[0].peakUsedBytes, 0u);
		EXPECT_TRUE(idle.textures.empty());
		EXPECT_EQ(idle.placedTextures.size(), 2u) << "見出しは FramesUntilEviction まで残る";
	}

	//----------------------------------------------------------------------
	// キュー間の待ち点(Docs/Design/RenderGraphQueueWaitPoints.md)
	//----------------------------------------------------------------------

	// graphics A(X を書く)→ async compute C(X を読み Y を書く)→ graphics B(独立)→ graphics D(Y を読む)。
	// batch2 = {B, D} が batch1 = {C} を待つ位置は **D の直前**(B は C と無関係なので C と並走できる)。
	// 待ち点を 1 つ前のパス(B)に戻す実装では beforePass が B になって落ちる。
	TEST_F(RenderGraphTest, AsyncComputeWaitIsPlacedBeforeFirstDependentPass)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		RenderGraph graph{ Device(), Pool() };
		BuildFirstDependentGraph(graph, ColorDesc(), BufferDesc());
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"wait_point_first_dependent.json")) };
		EXPECT_TRUE(dump.waitAtDependency);

		const PassDump* const b{ FindPass(dump, u8"B_GraphicsIndependent") };
		const PassDump* const c{ FindPass(dump, u8"C_ComputeReadXWriteY") };
		const PassDump* const d{ FindPass(dump, u8"D_GraphicsReadY") };
		ASSERT_NE(b, nullptr);
		ASSERT_NE(c, nullptr);
		ASSERT_NE(d, nullptr);
		EXPECT_FALSE(b->culled);
		EXPECT_FALSE(c->culled);
		EXPECT_FALSE(d->culled);
		ASSERT_EQ(b->batch, d->batch) << "B と D は同じグラフィックスバッチ";
		ASSERT_NE(b->batch, c->batch);

		const BatchDump* const graphicsBatch{ FindBatch(dump, b->batch) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->passes, (std::vector<String>{ b->id, d->id }));
		EXPECT_EQ(graphicsBatch->waitsOn, std::vector<String>{ c->batch }) << "waitsOn は従来互換(待つバッチの集合)";
		ASSERT_EQ(graphicsBatch->waitPoints.size(), 1u) << "待つバッチ 1 つにつき待ち点は 1 つ";
		EXPECT_EQ(graphicsBatch->waitPoints[0].waitBatch, c->batch);
		EXPECT_EQ(graphicsBatch->waitPoints[0].beforePass, d->id) << "待ち点は依存する最初のパス(D)の直前。B の前では早すぎる";
		EXPECT_NE(graphicsBatch->waitPoints[0].beforePass, b->id);
		EXPECT_EQ(graphicsBatch->waitPoints[0].reason, FindResourceId(dump, u8"Y")) << "根拠 = D が読む Y";

		// compute 側: X の依存(+ handoff)で batch0 を C の直前(= バッチ先頭)で待つ。同じバッチへの 2 本目(handoff)は 1 件に畳まれる。
		const BatchDump* const computeBatch{ FindBatch(dump, c->batch) };
		ASSERT_NE(computeBatch, nullptr);
		ASSERT_EQ(computeBatch->waitPoints.size(), 1u);
		EXPECT_EQ(computeBatch->waitPoints[0].beforePass, c->id);
		EXPECT_EQ(computeBatch->waitPoints[0].reason, FindResourceId(dump, u8"X"));
	}

	// r.RenderGraph.WaitAtDependency 0 = 従来(バッチ先頭で全部待つ)。同じグラフで待ち点がバッチの先頭パス(B)へ戻る。
	TEST_F(RenderGraphTest, WaitAtDependencyOffWaitsAtBatchHead)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"0" };
		RenderGraph graph{ Device(), Pool() };
		BuildFirstDependentGraph(graph, ColorDesc(), BufferDesc());
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"wait_point_batch_head.json")) };
		EXPECT_FALSE(dump.waitAtDependency);

		const PassDump* const b{ FindPass(dump, u8"B_GraphicsIndependent") };
		const PassDump* const c{ FindPass(dump, u8"C_ComputeReadXWriteY") };
		ASSERT_NE(b, nullptr);
		ASSERT_NE(c, nullptr);
		const BatchDump* const graphicsBatch{ FindBatch(dump, b->batch) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->waitsOn, std::vector<String>{ c->batch });
		ASSERT_EQ(graphicsBatch->waitPoints.size(), 1u);
		EXPECT_EQ(graphicsBatch->waitPoints[0].waitBatch, c->batch);
		EXPECT_EQ(graphicsBatch->waitPoints[0].beforePass, b->id) << "CVar 0 では待ち点はバッチ先頭";
	}

	// コンピュートのバッチは CVar 1 でも**先頭**で待つ(RenderGraphQueueWaitPoints.md §2.1): graphics A(X を書く)→ async compute C0
	// (独立: 取り込んだ Q を書くだけ)→ async compute C1(X を読む)。待ち点を C1 の直前へ下げると C0 がこのグラフのどの
	// グラフィックスバッチとも同期せず、前のフレームのグラフィックスの末尾(プールの同じ資源をまだ読んでいる)と並走しうる。
	// 待ち点を C1 に下げる実装では beforePass が C1 になって落ちる。
	TEST_F(RenderGraphTest, AsyncComputeBatchWaitsAtHeadEvenIfFirstPassIsIndependent)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		RenderGraph graph{ Device(), Pool() };
		RGTextureHandle x{ graph.ImportTexture(u8"X", rhi::TextureHandle{ .index = 74, .generation = 1 }, ColorDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
		const RGBufferHandle q{ graph.ImportBuffer(u8"Q", rhi::BufferHandle{ .index = 75, .generation = 1 }, BufferDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
		const RGBufferHandle y{ graph.ImportBuffer(u8"Y", rhi::BufferHandle{ .index = 76, .generation = 1 }, BufferDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
		graph.AddRasterPass<uint32_t>(u8"A_GraphicsWriteX",
			[&](RasterPassBuilder& builder, uint32_t& data)
			{
				data = 1;
				x = builder.UseColorTarget(graph.CreateRTV(x), rhi::RenderTargetAction::Clear_Store);
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		graph.AddAsyncComputePass<uint32_t>(u8"C0_ComputeIndependent",
			[&](ComputePassBuilder& builder, uint32_t& data)
			{
				data = 2;
				(void)builder.Write(q, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		graph.AddAsyncComputePass<uint32_t>(u8"C1_ComputeReadX",
			[&](ComputePassBuilder& builder, uint32_t& data)
			{
				data = 3;
				(void)builder.Read(graph.CreateSRV(x));
				(void)builder.Write(y, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"wait_point_compute_head.json")) };
		EXPECT_TRUE(dump.waitAtDependency);

		const PassDump* const a{ FindPass(dump, u8"A_GraphicsWriteX") };
		const PassDump* const c0{ FindPass(dump, u8"C0_ComputeIndependent") };
		const PassDump* const c1{ FindPass(dump, u8"C1_ComputeReadX") };
		ASSERT_NE(a, nullptr);
		ASSERT_NE(c0, nullptr);
		ASSERT_NE(c1, nullptr);
		EXPECT_FALSE(c0->culled);
		EXPECT_FALSE(c1->culled);
		ASSERT_EQ(c0->batch, c1->batch) << "C0 と C1 は同じコンピュートバッチ";
		ASSERT_NE(a->batch, c0->batch);

		const BatchDump* const computeBatch{ FindBatch(dump, c0->batch) };
		ASSERT_NE(computeBatch, nullptr);
		EXPECT_EQ(computeBatch->queue, u8"Compute");
		EXPECT_EQ(computeBatch->passes, (std::vector<String>{ c0->id, c1->id }));
		EXPECT_EQ(computeBatch->waitsOn, std::vector<String>{ a->batch });
		ASSERT_EQ(computeBatch->waitPoints.size(), 1u);
		EXPECT_EQ(computeBatch->waitPoints[0].waitBatch, a->batch);
		EXPECT_EQ(computeBatch->waitPoints[0].beforePass, c0->id)
			<< "コンピュートのバッチは先頭(C0)で待つ。C1 まで下げると前のフレームのグラフィックスと競合する";
		EXPECT_NE(computeBatch->waitPoints[0].beforePass, c1->id);
		EXPECT_EQ(computeBatch->waitPoints[0].reason, FindResourceId(dump, u8"X")) << "根拠 = C1 が読む X";
	}

	namespace
	{
		[[nodiscard]] rhi::TextureDesc UavTextureDesc(const uint32_t size)
		{
			rhi::TextureDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			return desc;
		}

		[[nodiscard]] rhi::TextureDesc RenderTargetTextureDesc(const uint32_t size)
		{
			rhi::TextureDesc desc{};
			desc.width = size;
			desc.height = size;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
			return desc;
		}

		[[nodiscard]] bool PlacementsOverlap(const AliasDump& a, const AliasDump& b)
		{
			return a.heap == b.heap && a.offset < b.offset + b.size && b.offset < a.offset + a.size;
		}

		/**
		* エイリアスのテスト用グラフ: async compute C(トランジェント A と K を書く。A はここで寿命が終わる = 解放)→
		* graphics G2(トランジェント B を取得して書く)→ graphics G3(K を読む)。
		* K は A の直後に取られ G3 まで生きるので、A が解放した範囲は孤立した穴になる。B が穴に入る(A と同じ大きさ)か
		* 入らない(A より大きい)かで、G2 の直前にエイリアス由来の待ち点が立つかが決まる。G3 の K 読みは資源の依存 = G3 の直前の待ち点。
		*/
		void BuildAliasGraph(RenderGraph& graph, const rhi::TextureDesc& aDesc, const rhi::TextureDesc& bDesc,
			const rhi::TextureDesc& importedDesc, const rhi::BufferDesc& bufferDesc)
		{
			const RGBufferHandle sink{ graph.ImportBuffer(u8"Sink", rhi::BufferHandle{ .index = 80, .generation = 1 }, bufferDesc,
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
			RGTextureHandle a{ graph.CreateTexture(u8"AliasA", aDesc) };
			RGTextureHandle k{ graph.CreateTexture(u8"AliasK", aDesc) };
			graph.AddAsyncComputePass<uint32_t>(u8"C_ComputeWriteAK",
				[&](ComputePassBuilder& builder, uint32_t& data)
				{
					data = 1;
					(void)builder.Write(graph.CreateUAV(a)); // A が先に取られる(宣言順に Devirtualize)
					(void)builder.Write(graph.CreateUAV(k));
					(void)builder.Write(sink, rhi::PipelineAccess::UavCompute); // 出力を持たせてカリング回避
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			RGTextureHandle b{ graph.CreateTexture(u8"AliasB", bDesc) };
			graph.AddRasterPass<uint32_t>(u8"G2_GraphicsWriteB",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 2;
					b = builder.UseColorTarget(graph.CreateRTV(b), rhi::RenderTargetAction::Clear_Store);
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			RGTextureHandle z{ graph.ImportTexture(u8"Z", rhi::TextureHandle{ .index = 81, .generation = 1 }, importedDesc,
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			graph.AddRasterPass<uint32_t>(u8"G3_GraphicsReadK",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 3;
					(void)builder.Read(graph.CreateSRV(k));
					z = builder.UseColorTarget(graph.CreateRTV(z), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.Compile();
		}
	}

	// 同一ヒープ・**別範囲**のエイリアス: B は A が解放した穴に入らない(A より大きい)ので、エイリアス由来の待ち点は立たない。
	// 待ち点は K の読み(G3)だけ。ヒープ単位の解放追跡(旧)だと G2 の直前に立ってしまい、ここで落ちる。
	TEST_F(RenderGraphTest, AliasOfDifferentRangeInSameHeapDoesNotAddWaitPoint)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		RenderGraph graph{ Device(), Pool() };
		BuildAliasGraph(graph, UavTextureDesc(64), RenderTargetTextureDesc(256), ColorDesc(), BufferDesc());
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"alias_different_range.json")) };

		const PassDump* const c{ FindPass(dump, u8"C_ComputeWriteAK") };
		const PassDump* const g2{ FindPass(dump, u8"G2_GraphicsWriteB") };
		const PassDump* const g3{ FindPass(dump, u8"G3_GraphicsReadK") };
		ASSERT_NE(c, nullptr);
		ASSERT_NE(g2, nullptr);
		ASSERT_NE(g3, nullptr);
		ASSERT_EQ(g2->batch, g3->batch);
		ASSERT_NE(c->batch, g2->batch);

		// 前提の確認: A と B は同じヒープで範囲が重ならない(重なってしまったらこのテストの前提が崩れている = 別の失敗)。
		const AliasDump* const a{ FindAlias(dump, FindResourceId(dump, u8"AliasA")) };
		const AliasDump* const b{ FindAlias(dump, FindResourceId(dump, u8"AliasB")) };
		ASSERT_NE(a, nullptr);
		ASSERT_NE(b, nullptr);
		ASSERT_EQ(a->heap, b->heap) << "A と B が別ヒープに置かれた(前提が崩れている)";
		ASSERT_FALSE(PlacementsOverlap(*a, *b)) << "B が A の穴に入った(前提が崩れている)";

		const BatchDump* const graphicsBatch{ FindBatch(dump, g2->batch) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->waitsOn, std::vector<String>{ c->batch });
		ASSERT_EQ(graphicsBatch->waitPoints.size(), 1u);
		EXPECT_EQ(graphicsBatch->waitPoints[0].waitBatch, c->batch);
		EXPECT_EQ(graphicsBatch->waitPoints[0].beforePass, g3->id) << "別範囲の解放は待ち点を立てない(待つのは K を読む G3 の直前)";
		EXPECT_NE(graphicsBatch->waitPoints[0].beforePass, g2->id);
		EXPECT_EQ(graphicsBatch->waitPoints[0].reason, FindResourceId(dump, u8"AliasK"));
	}

	// **範囲が重なる**エイリアス: B は A が解放した穴に入る(同じ大きさ)ので、B を取得する G2 の直前に待ち点が立つ
	// (compute がまだ A を使っているかもしれないメモリへ graphics が書く前に待つ)。
	TEST_F(RenderGraphTest, AliasOfOverlappingRangeWaitsBeforeAcquiringPass)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		RenderGraph graph{ Device(), Pool() };
		BuildAliasGraph(graph, UavTextureDesc(64), RenderTargetTextureDesc(64), ColorDesc(), BufferDesc());
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"alias_overlapping_range.json")) };

		const PassDump* const c{ FindPass(dump, u8"C_ComputeWriteAK") };
		const PassDump* const g2{ FindPass(dump, u8"G2_GraphicsWriteB") };
		const PassDump* const g3{ FindPass(dump, u8"G3_GraphicsReadK") };
		ASSERT_NE(c, nullptr);
		ASSERT_NE(g2, nullptr);
		ASSERT_NE(g3, nullptr);
		ASSERT_EQ(g2->batch, g3->batch);

		const String bId{ FindResourceId(dump, u8"AliasB") };
		const AliasDump* const a{ FindAlias(dump, FindResourceId(dump, u8"AliasA")) };
		const AliasDump* const b{ FindAlias(dump, bId) };
		ASSERT_NE(a, nullptr);
		ASSERT_NE(b, nullptr);
		ASSERT_TRUE(PlacementsOverlap(*a, *b)) << "B が A の穴に入らなかった(前提が崩れている)";

		const BatchDump* const graphicsBatch{ FindBatch(dump, g2->batch) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->waitsOn, std::vector<String>{ c->batch });
		ASSERT_EQ(graphicsBatch->waitPoints.size(), 1u) << "同じバッチへの待ちは 1 件(G3 の K 読みは G2 の待ち点に畳まれる)";
		EXPECT_EQ(graphicsBatch->waitPoints[0].waitBatch, c->batch);
		EXPECT_EQ(graphicsBatch->waitPoints[0].beforePass, g2->id) << "重なる範囲の解放は取得パス(G2)の直前で待つ";
		EXPECT_TRUE(graphicsBatch->waitPoints[0].reason.StartsWith(String{ u8"alias " } + bId))
			<< "根拠はエイリアス(取得した B)。実際: " << AsChar(graphicsBatch->waitPoints[0].reason.c_str());
	}

	// 待ち点を跨ぐ split ペアは通常バリアへ降格する(待ち点で提出が分かれ、begin と end が別の ExecuteCommandLists に入るため)。
	// 本題: C1(compute: Y を書く)→ G2(X を Rtv で書く)→ G3(Y を読む = 待ち点)→ G4(X を SRV で読む)。
	// 対照: 待ち点が split の end より後(G5)なら split のまま = 降格の理由が待ち点であることの確認。
	// 境界: 待ち点 == end(G4 が Y も読む)は降格する(begin < 待ち点 ≤ end の「≤」)。待ち点 == begin(G2 が Y も読む)は
	// 降格しない(begin はそのパスの実行後に出るので同じ提出に収まる。「<」)。条件を < end / ≤ begin に壊すとここで落ちる。
	TEST_F(RenderGraphTest, SplitBarrierSpanningWaitPointIsDemoted)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		enum class WaitPointAt : uint8_t
		{
			Between,  // G3 の直前(begin < 待ち点 < end)
			AfterEnd, // G5 の直前(end < 待ち点)
			AtEnd,    // G4 の直前(待ち点 == end)
			AtBegin,  // G2 の直前(待ち点 == begin)
		};
		const auto buildGraph = [&](RenderGraph& graph, const WaitPointAt waitPointAt)
		{
			RGTextureHandle x{ graph.ImportTexture(u8"X", rhi::TextureHandle{ .index = 90, .generation = 1 }, ColorDesc(),
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			RGTextureHandle z{ graph.ImportTexture(u8"Z", rhi::TextureHandle{ .index = 91, .generation = 1 }, ColorDesc(),
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			const RGBufferHandle y{ graph.ImportBuffer(u8"Y", rhi::BufferHandle{ .index = 92, .generation = 1 }, BufferDesc(),
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
			graph.AddAsyncComputePass<uint32_t>(u8"C1_ComputeWriteY",
				[&](ComputePassBuilder& builder, uint32_t& data)
				{
					data = 1;
					(void)builder.Write(y, rhi::PipelineAccess::UavCompute);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.AddRasterPass<uint32_t>(u8"G2_WriteX",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 2;
					if (waitPointAt == WaitPointAt::AtBegin)
					{
						(void)builder.Read(y, rhi::PipelineAccess::SrvPixel); // 待ち点 == begin のパス
					}
					x = builder.UseColorTarget(graph.CreateRTV(x), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			// 間のパス: 本題では Y を読む(= 待ち点。バリアは出ない = 旧来の「間にバリアがある」規則では降格しない)、他では何もしない。
			graph.AddRasterPass<uint32_t>(u8"G3_Between",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 3;
					if (waitPointAt == WaitPointAt::Between)
					{
						(void)builder.Read(y, rhi::PipelineAccess::SrvPixel);
					}
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.AddRasterPass<uint32_t>(u8"G4_ReadX",
				[&](RasterPassBuilder& builder, uint32_t& data)
				{
					data = 4;
					if (waitPointAt == WaitPointAt::AtEnd)
					{
						(void)builder.Read(y, rhi::PipelineAccess::SrvPixel); // 待ち点 == end のパス
					}
					(void)builder.Read(graph.CreateSRV(x));
					z = builder.UseColorTarget(graph.CreateRTV(z), rhi::RenderTargetAction::Clear_Store);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			if (waitPointAt == WaitPointAt::AfterEnd)
			{
				graph.AddRasterPass<uint32_t>(u8"G5_ReadY",
					[&](RasterPassBuilder& builder, uint32_t& data)
					{
						data = 5;
						(void)builder.Read(y, rhi::PipelineAccess::SrvPixel);
						builder.SideEffect();
					},
					[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			}
			graph.Compile();
		};

		// 本題: 待ち点(G3 の直前)が split の begin(G2)と end(G4)の間 → 降格。
		{
			RenderGraph graph{ Device(), Pool() };
			buildGraph(graph, WaitPointAt::Between);
			const GraphDump dump{ ParseGraphDump(Export(graph, u8"split_across_wait_point.json")) };
			const PassDump* const g2{ FindPass(dump, u8"G2_WriteX") };
			const PassDump* const g3{ FindPass(dump, u8"G3_Between") };
			const PassDump* const g4{ FindPass(dump, u8"G4_ReadX") };
			ASSERT_NE(g2, nullptr);
			ASSERT_NE(g3, nullptr);
			ASSERT_NE(g4, nullptr);
			ASSERT_EQ(g2->batch, g4->batch);
			const BatchDump* const batch{ FindBatch(dump, g2->batch) };
			ASSERT_NE(batch, nullptr);
			ASSERT_EQ(batch->waitPoints.size(), 1u);
			EXPECT_EQ(batch->waitPoints[0].beforePass, g3->id);

			const std::vector<TextureBarrierDump> g2Barriers{ PassTextureBarriers(dump, g2->id) };
			const std::vector<TextureBarrierDump> g4Barriers{ PassTextureBarriers(dump, g4->id) };
			EXPECT_FALSE(HasTextureBarrier(g2Barriers, u8"Rtv", u8"SrvPixel", u8"begin")) << "待ち点を跨ぐ split の begin が残っている";
			EXPECT_FALSE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"end")) << "待ち点を跨ぐ split の end が残っている";
			EXPECT_TRUE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"none")) << "降格した通常バリアが end 側のパス(G4)に無い";
		}

		// 対照: 待ち点が end(G4)より後の G5 の直前 → split のまま。
		{
			RenderGraph graph{ Device(), Pool() };
			buildGraph(graph, WaitPointAt::AfterEnd);
			const GraphDump dump{ ParseGraphDump(Export(graph, u8"split_before_wait_point.json")) };
			const PassDump* const g2{ FindPass(dump, u8"G2_WriteX") };
			const PassDump* const g4{ FindPass(dump, u8"G4_ReadX") };
			const PassDump* const g5{ FindPass(dump, u8"G5_ReadY") };
			ASSERT_NE(g2, nullptr);
			ASSERT_NE(g4, nullptr);
			ASSERT_NE(g5, nullptr);
			const BatchDump* const batch{ FindBatch(dump, g2->batch) };
			ASSERT_NE(batch, nullptr);
			ASSERT_EQ(batch->waitPoints.size(), 1u);
			EXPECT_EQ(batch->waitPoints[0].beforePass, g5->id);

			const std::vector<TextureBarrierDump> g2Barriers{ PassTextureBarriers(dump, g2->id) };
			const std::vector<TextureBarrierDump> g4Barriers{ PassTextureBarriers(dump, g4->id) };
			EXPECT_TRUE(HasTextureBarrier(g2Barriers, u8"Rtv", u8"SrvPixel", u8"begin")) << "待ち点を跨がない split が降格された";
			EXPECT_TRUE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"end"));
			EXPECT_FALSE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"none"));
		}

		// 境界: 待ち点 == end(G4 の直前)→ 降格(begin の提出と end の提出が分かれる)。
		{
			RenderGraph graph{ Device(), Pool() };
			buildGraph(graph, WaitPointAt::AtEnd);
			const GraphDump dump{ ParseGraphDump(Export(graph, u8"split_wait_point_at_end.json")) };
			const PassDump* const g2{ FindPass(dump, u8"G2_WriteX") };
			const PassDump* const g4{ FindPass(dump, u8"G4_ReadX") };
			ASSERT_NE(g2, nullptr);
			ASSERT_NE(g4, nullptr);
			const BatchDump* const batch{ FindBatch(dump, g2->batch) };
			ASSERT_NE(batch, nullptr);
			ASSERT_EQ(batch->waitPoints.size(), 1u);
			EXPECT_EQ(batch->waitPoints[0].beforePass, g4->id);

			const std::vector<TextureBarrierDump> g2Barriers{ PassTextureBarriers(dump, g2->id) };
			const std::vector<TextureBarrierDump> g4Barriers{ PassTextureBarriers(dump, g4->id) };
			EXPECT_FALSE(HasTextureBarrier(g2Barriers, u8"Rtv", u8"SrvPixel", u8"begin")) << "待ち点 == end の split の begin が残っている";
			EXPECT_FALSE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"end")) << "待ち点 == end の split の end が残っている";
			EXPECT_TRUE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"none")) << "降格した通常バリアが end 側のパス(G4)に無い";
		}

		// 境界: 待ち点 == begin(G2 の直前 = バッチ先頭)→ split のまま(begin は G2 の実行後 = 待ちの後の提出に入る)。
		{
			RenderGraph graph{ Device(), Pool() };
			buildGraph(graph, WaitPointAt::AtBegin);
			const GraphDump dump{ ParseGraphDump(Export(graph, u8"split_wait_point_at_begin.json")) };
			const PassDump* const g2{ FindPass(dump, u8"G2_WriteX") };
			const PassDump* const g4{ FindPass(dump, u8"G4_ReadX") };
			ASSERT_NE(g2, nullptr);
			ASSERT_NE(g4, nullptr);
			const BatchDump* const batch{ FindBatch(dump, g2->batch) };
			ASSERT_NE(batch, nullptr);
			ASSERT_EQ(batch->waitPoints.size(), 1u);
			EXPECT_EQ(batch->waitPoints[0].beforePass, g2->id);

			const std::vector<TextureBarrierDump> g2Barriers{ PassTextureBarriers(dump, g2->id) };
			const std::vector<TextureBarrierDump> g4Barriers{ PassTextureBarriers(dump, g4->id) };
			EXPECT_TRUE(HasTextureBarrier(g2Barriers, u8"Rtv", u8"SrvPixel", u8"begin")) << "待ち点 == begin の split が降格された";
			EXPECT_TRUE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"end"));
			EXPECT_FALSE(HasTextureBarrier(g4Barriers, u8"Rtv", u8"SrvPixel", u8"none"));
		}
	}

	// 宣言された依存がグラフィックスに無いコンピュートのバッチも、直前のグラフィックスバッチを先頭で待つ(FrameOrder。
	// RenderGraphQueueWaitPoints.md §2.1): graphics キューのコンピュートパス G0(トランジェント A / K を UAV で書く。A はここで寿命が終わる =
	// 解放)→ async compute C1(A の穴に入らない大きい B を同じヒープの別範囲に取って書く = 範囲単位のエイリアス追跡では待ちは立たない)→
	// graphics G2(B と K を読む)。G0 が UAV(コンピュートキューで扱える状態)で書くのが肝: Rtv で書くとヒープの先行アクセスの和集合が
	// グラフィックス専用になり、B の discard 遷移が直前のグラフィックスバッチへの handoff(+ 待ち)になって穴が隠れる。
	// この待ちが無いと C1 はこのグラフのどのグラフィックスバッチとも同期せず、次のフレームの C1 が(毎フレーム同じ割り当ての)B を、
	// 前のフレームの G2 がまだ読んでいる間に書きうる(フレームの合流はグラフィックスがコンピュートを待つ向きだけ)。
	// ヒープ単位の解放追跡(旧)では A の解放が偶然この待ちを作っていた。待ちを足さない実装では computeBatch->waitPoints が空で落ちる。
	TEST_F(RenderGraphTest, AsyncComputeBatchWithoutGraphicsDependencyWaitsOnPrecedingGraphicsBatch)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		RenderGraph graph{ Device(), Pool() };
		const RGBufferHandle sink{ graph.ImportBuffer(u8"Sink", ImportedBufferHandle(82), BufferDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
		RGTextureHandle z{ graph.ImportTexture(u8"Z", ImportedTextureHandle(83), ColorDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::Undefined) };
		RGTextureHandle a{ graph.CreateTexture(u8"AnchorA", UavTextureDesc(64)) };
		RGTextureHandle k{ graph.CreateTexture(u8"AnchorK", UavTextureDesc(64)) };
		graph.AddComputePass<uint32_t>(u8"G0_GraphicsQueueComputeWriteAK", // 非 async = グラフィックスキュー
			[&](ComputePassBuilder& builder, uint32_t& data)
			{
				data = 1;
				(void)builder.Write(graph.CreateUAV(a)); // A が先に取られる(宣言順)
				(void)builder.Write(graph.CreateUAV(k));
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		RGTextureHandle b{ graph.CreateTexture(u8"AnchorB", UavTextureDesc(256)) };
		graph.AddAsyncComputePass<uint32_t>(u8"C1_ComputeWriteB",
			[&](ComputePassBuilder& builder, uint32_t& data)
			{
				data = 2;
				(void)builder.Write(graph.CreateUAV(b));
				(void)builder.Write(sink, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		graph.AddRasterPass<uint32_t>(u8"G2_GraphicsReadBK",
			[&](RasterPassBuilder& builder, uint32_t& data)
			{
				data = 3;
				(void)builder.Read(graph.CreateSRV(b));
				(void)builder.Read(graph.CreateSRV(k));
				z = builder.UseColorTarget(graph.CreateRTV(z), rhi::RenderTargetAction::Clear_Store);
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"wait_point_compute_frame_order.json")) };

		const PassDump* const g0{ FindPass(dump, u8"G0_GraphicsQueueComputeWriteAK") };
		const PassDump* const c1{ FindPass(dump, u8"C1_ComputeWriteB") };
		const PassDump* const g2{ FindPass(dump, u8"G2_GraphicsReadBK") };
		ASSERT_NE(g0, nullptr);
		ASSERT_NE(c1, nullptr);
		ASSERT_NE(g2, nullptr);
		EXPECT_FALSE(g0->culled);
		EXPECT_FALSE(c1->culled);
		EXPECT_FALSE(g2->culled);
		EXPECT_EQ(g0->queue, u8"Graphics") << "非 async のコンピュートパスはグラフィックスキュー";
		ASSERT_NE(g0->batch, c1->batch);
		ASSERT_NE(c1->batch, g2->batch);

		// 前提の確認: A と B は同じヒープで範囲が重ならない(重なったらエイリアス由来の待ちが立つ = このテストの前提が崩れている)。
		const AliasDump* const aliasA{ FindAlias(dump, FindResourceId(dump, u8"AnchorA")) };
		const AliasDump* const aliasB{ FindAlias(dump, FindResourceId(dump, u8"AnchorB")) };
		ASSERT_NE(aliasA, nullptr);
		ASSERT_NE(aliasB, nullptr);
		ASSERT_EQ(aliasA->heap, aliasB->heap) << "A と B が別ヒープに置かれた(前提が崩れている)";
		ASSERT_FALSE(PlacementsOverlap(*aliasA, *aliasB)) << "B が A の穴に入った(前提が崩れている)";

		const BatchDump* const computeBatch{ FindBatch(dump, c1->batch) };
		ASSERT_NE(computeBatch, nullptr);
		EXPECT_EQ(computeBatch->queue, u8"Compute");
		EXPECT_EQ(computeBatch->waitsOn, std::vector<String>{ g0->batch }) << "宣言された依存が無くても直前のグラフィックスバッチを待つ";
		ASSERT_EQ(computeBatch->waitPoints.size(), 1u) << "コンピュートのバッチに待ち点が無い(前のフレームのグラフィックスと並走する)";
		EXPECT_EQ(computeBatch->waitPoints[0].waitBatch, g0->batch);
		EXPECT_EQ(computeBatch->waitPoints[0].beforePass, c1->id) << "コンピュートの待ち点は先頭";
		EXPECT_EQ(computeBatch->waitPoints[0].reason, String{ u8"frame-order" }) << "根拠は宣言された依存ではなくフレームの順序";

		// グラフィックス側は従来どおり: B / K の依存で C1 のバッチを G2 の直前で待つ。
		const BatchDump* const graphicsBatch{ FindBatch(dump, g2->batch) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_EQ(graphicsBatch->waitsOn, std::vector<String>{ c1->batch });
		ASSERT_EQ(graphicsBatch->waitPoints.size(), 1u);
		EXPECT_EQ(graphicsBatch->waitPoints[0].beforePass, g2->id);
		EXPECT_EQ(graphicsBatch->waitPoints[0].reason, FindResourceId(dump, u8"AnchorB"));
	}

	// 解放範囲の一覧(プールの解放一覧)はグラフローカル: 前のグラフの解放が次のグラフの待ちを作らない(Compile 冒頭で空に戻る)。
	// グラフ 1: async compute C(トランジェント A を書く。寿命は C で終わる = compute batch0 として解放)。
	// グラフ 2(同じプール): async compute C'(独立)→ graphics G(A と同じ大きさの B を取る = A の範囲に置かれる)。
	// 前のグラフの解放 {compute, batch0} が残っていると、G のバッチが(無関係な)C' のバッチをエイリアス由来で待ってしまう。
	TEST_F(RenderGraphTest, ReleasedRangesDoNotCarryAcrossGraphs)
	{
		const ScopedWaitAtDependency waitAtDependency{ u8"1" };
		const AliasDump* aliasA{ nullptr };
		GraphDump firstDump{};
		{
			RenderGraph first{ Device(), Pool() };
			const RGBufferHandle sink{ first.ImportBuffer(u8"Sink", ImportedBufferHandle(84), BufferDesc(),
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
			RGTextureHandle a{ first.CreateTexture(u8"CarryA", UavTextureDesc(64)) };
			first.AddAsyncComputePass<uint32_t>(u8"C_ComputeWriteA",
				[&](ComputePassBuilder& builder, uint32_t& data)
				{
					data = 1;
					(void)builder.Write(first.CreateUAV(a));
					(void)builder.Write(sink, rhi::PipelineAccess::UavCompute);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			first.Compile();
			firstDump = ParseGraphDump(Export(first, u8"released_range_first_graph.json"));
			aliasA = FindAlias(firstDump, FindResourceId(firstDump, u8"CarryA"));
			ASSERT_NE(aliasA, nullptr);
		}

		RenderGraph graph{ Device(), Pool() };
		const RGBufferHandle sink{ graph.ImportBuffer(u8"Sink2", ImportedBufferHandle(85), BufferDesc(),
			rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
		graph.AddAsyncComputePass<uint32_t>(u8"C_ComputeIndependent",
			[&](ComputePassBuilder& builder, uint32_t& data)
			{
				data = 1;
				(void)builder.Write(sink, rhi::PipelineAccess::UavCompute);
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		RGTextureHandle b{ graph.CreateTexture(u8"CarryB", RenderTargetTextureDesc(64)) };
		graph.AddRasterPass<uint32_t>(u8"G_GraphicsWriteB",
			[&](RasterPassBuilder& builder, uint32_t& data)
			{
				data = 2;
				b = builder.UseColorTarget(graph.CreateRTV(b), rhi::RenderTargetAction::Clear_Store);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
		graph.Compile();
		const GraphDump dump{ ParseGraphDump(Export(graph, u8"released_range_second_graph.json")) };

		const PassDump* const c{ FindPass(dump, u8"C_ComputeIndependent") };
		const PassDump* const g{ FindPass(dump, u8"G_GraphicsWriteB") };
		ASSERT_NE(c, nullptr);
		ASSERT_NE(g, nullptr);
		EXPECT_FALSE(c->culled);
		EXPECT_FALSE(g->culled);
		ASSERT_NE(c->batch, g->batch);

		// 前提の確認: B は前のグラフの A と同じ範囲に置かれた(置かれなければ「残っていても待ちが立たない」= 検出できない)。
		const AliasDump* const aliasB{ FindAlias(dump, FindResourceId(dump, u8"CarryB")) };
		ASSERT_NE(aliasB, nullptr);
		ASSERT_TRUE(PlacementsOverlap(*aliasA, *aliasB)) << "B が前のグラフの A の範囲に置かれなかった(前提が崩れている)";

		const BatchDump* const graphicsBatch{ FindBatch(dump, g->batch) };
		ASSERT_NE(graphicsBatch, nullptr);
		EXPECT_TRUE(graphicsBatch->waitsOn.empty()) << "前のグラフの解放が残り、無関係なコンピュートバッチを待っている";
		EXPECT_TRUE(graphicsBatch->waitPoints.empty());
	}

	// 先頭にグラフィックスバッチが無い(コンピュートが batch0 の)グラフ: このグラフの中には順序を付ける相手が無いので、Execute が
	// グラフィックスキューの最後の提出(= 前のグラフの末尾)を先頭で待つ印(waitsPreviousGraphics)が付く(RenderGraphQueueWaitPoints.md §2.1)。
	// グラフィックスが先頭にあるグラフのコンピュートバッチには付かない(このグラフのグラフィックスバッチへの待ちで足りる)。
	TEST_F(RenderGraphTest, ComputeFirstBatchIsMarkedToWaitPreviousGraphics)
	{
		{
			RenderGraph graph{ Device(), Pool() };
			const RGBufferHandle sink{ graph.ImportBuffer(u8"Sink", ImportedBufferHandle(86), BufferDesc(),
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
			graph.AddAsyncComputePass<uint32_t>(u8"C_ComputeFirst",
				[&](ComputePassBuilder& builder, uint32_t& data)
				{
					data = 1;
					(void)builder.Write(sink, rhi::PipelineAccess::UavCompute);
				},
				[](const RenderGraphRegistry&, const uint32_t&, rhi::CommandContext&) {});
			graph.Compile();
			const GraphDump dump{ ParseGraphDump(Export(graph, u8"compute_first_waits_previous_graphics.json")) };
			const PassDump* const c{ FindPass(dump, u8"C_ComputeFirst") };
			ASSERT_NE(c, nullptr);
			EXPECT_FALSE(c->culled);
			const BatchDump* const batch{ FindBatch(dump, c->batch) };
			ASSERT_NE(batch, nullptr);
			EXPECT_EQ(batch->queue, u8"Compute");
			EXPECT_TRUE(batch->waitsOn.empty()) << "このグラフの中に待つ相手は無い";
			EXPECT_TRUE(batch->waitPoints.empty());
			EXPECT_TRUE(batch->waitsPreviousGraphics) << "コンピュートが先頭のグラフは前のグラフのグラフィックスの末尾を待つ印が要る";
		}
		{
			RenderGraph graph{ Device(), Pool() };
			BuildFirstDependentGraph(graph, ColorDesc(), BufferDesc());
			const GraphDump dump{ ParseGraphDump(Export(graph, u8"graphics_first_no_previous_graphics_wait.json")) };
			ASSERT_FALSE(dump.batches.empty());
			for (const BatchDump& batch : dump.batches)
			{
				EXPECT_FALSE(batch.waitsPreviousGraphics) << AsChar(batch.id.c_str()) << ": グラフィックスが先頭なら印は要らない";
			}
		}
	}
}
