#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnCore/Misc/Path.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/BuildConfig.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <ZnCore/Strings/String.h>
#include <ZnJson/JsonDocument.h>

#include <cstddef>
#include <memory>
#include <ZnCore/Containers/Span.h>
#include <utility>
#include <vector>

// RenderGraph のサブリソース追跡(mip/slice 範囲の依存・カリング・バリア・検証)のテスト。
// 方式は RenderGraphCompileTest と同じ「Compile → ExportJson → パース → 構造を検証」。
namespace zen::test
{
	namespace
	{
		class RenderGraphSubresourceTest : public ::testing::Test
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

			/** 4 mip の UAV/SRV テクスチャ(mip チェーン downsample の形)。 */
			[[nodiscard]] static rhi::TextureDesc MippedDesc()
			{
				rhi::TextureDesc desc{};
				desc.width = 64;
				desc.height = 64;
				desc.format = rhi::TextureFormat::R16_Float;
				desc.numMipLevels = 4;
				desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				return desc;
			}

			/** 2 slice(array)の UAV/SRV テクスチャ。 */
			[[nodiscard]] static rhi::TextureDesc ArrayDesc()
			{
				rhi::TextureDesc desc{ MippedDesc() };
				desc.numMipLevels = 1;
				desc.depthOrArraySize = 2;
				return desc;
			}

			[[nodiscard]] static rhi::TextureHandle ImportedTextureHandle(uint32_t index)
			{
				return rhi::TextureHandle{ .index = index, .generation = 1 };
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

		struct SubresourceRangeDump final
		{
			bool wholeResource{ true }; // subresources フィールド無し = 全サブリソース
			int baseMip{ 0 };
			int mipCount{ 0 };
			int firstSlice{ 0 };
			int sliceCount{ 0 };
		};

		struct TextureBarrierDump final
		{
			String before{};
			String after{};
			SubresourceRangeDump range{};
		};

		struct PassInfoDump final
		{
			String id{};
			String name{};
			bool culled{ false };
		};

		struct SubresourceGraphDump final
		{
			std::vector<PassInfoDump> passes{};
			/** scope("pass"/"epilogue"/"handoff")→ pass id → texture barriers。 */
			struct BarrierEntry final
			{
				String scope{};
				String passId{};
				std::vector<TextureBarrierDump> textures{};
			};
			std::vector<BarrierEntry> barriers{};
		};

		[[nodiscard]] String ReadStr(const JsonValue& object, StringView name)
		{
			const JsonValue value{ object.Find(name) };
			return value.IsString() ? String{ value.AsString() } : String{};
		}

		[[nodiscard]] int ReadInt(const JsonValue& object, StringView name)
		{
			const JsonValue value{ object.Find(name) };
			return value.IsNumber() ? static_cast<int>(value.AsInt64()) : 0;
		}

		[[nodiscard]] SubresourceGraphDump Parse(const String& json)
		{
			JsonDocument document{};
			const bool ok{ document.Parse(json) };
			EXPECT_TRUE(ok) << AsChar(document.GetError().data());
			SubresourceGraphDump dump{};
			const JsonValue root{ document.Root() };
			if (!root.IsObject())
			{
				return dump;
			}

			const JsonValue passes{ root.Find(u8"passes") };
			for (size_t i{ 0 }; passes.IsArray() && i < passes.Size(); ++i)
			{
				const JsonValue pass{ passes[i] };
				const JsonValue culled{ pass.Find(u8"culled") };
				dump.passes.push_back(PassInfoDump{
					.id = ReadStr(pass, u8"id"),
					.name = ReadStr(pass, u8"name"),
					.culled = culled.IsBool() && culled.AsBool(),
				});
			}

			const JsonValue barriers{ root.Find(u8"barriers") };
			for (size_t i{ 0 }; barriers.IsArray() && i < barriers.Size(); ++i)
			{
				const JsonValue barrier{ barriers[i] };
				SubresourceGraphDump::BarrierEntry entry{};
				entry.scope = ReadStr(barrier, u8"scope");
				entry.passId = barrier.HasMember(u8"pass") ? ReadStr(barrier, u8"pass") : String{};
				const JsonValue textures{ barrier.Find(u8"textures") };
				for (size_t t{ 0 }; textures.IsArray() && t < textures.Size(); ++t)
				{
					const JsonValue texture{ textures[t] };
					TextureBarrierDump parsed{};
					parsed.before = ReadStr(texture, u8"before");
					parsed.after = ReadStr(texture, u8"after");
					const JsonValue range{ texture.Find(u8"subresources") };
					if (range.IsObject())
					{
						parsed.range.wholeResource = false;
						parsed.range.baseMip = ReadInt(range, u8"baseMip");
						parsed.range.mipCount = ReadInt(range, u8"mipCount");
						parsed.range.firstSlice = ReadInt(range, u8"firstSlice");
						parsed.range.sliceCount = ReadInt(range, u8"sliceCount");
					}
					entry.textures.push_back(std::move(parsed));
				}
				dump.barriers.push_back(std::move(entry));
			}
			return dump;
		}

		[[nodiscard]] const PassInfoDump* FindPass(const SubresourceGraphDump& dump, StringView name)
		{
			for (const PassInfoDump& pass : dump.passes)
			{
				if (pass.name == name)
				{
					return &pass;
				}
			}
			return nullptr;
		}

		[[nodiscard]] std::vector<const TextureBarrierDump*> BarriersOfPass(const SubresourceGraphDump& dump, StringView passName)
		{
			std::vector<const TextureBarrierDump*> result{};
			const PassInfoDump* pass{ FindPass(dump, passName) };
			if (!pass)
			{
				return result;
			}
			for (const auto& entry : dump.barriers)
			{
				if (entry.scope == StringView{ u8"pass" } && entry.passId == pass->id)
				{
					for (const TextureBarrierDump& texture : entry.textures)
					{
						result.push_back(&texture);
					}
				}
			}
			return result;
		}

		/** 何もしない execute(構造テストなので GPU 作業は不要。Execute は呼ばない)。 */
		const auto kNoopExecute{ [](const RenderGraphRegistry&, const int&, rhi::CommandContext&) {} };

		//------------------------------------------------------------------
		// 依存・カリング(サブリソース範囲の重なりで判定される)
		//------------------------------------------------------------------

		TEST_F(RenderGraphSubresourceTest, WriteMip0ThenReadMip0CreatesDependency)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };

			graph.AddComputePass<int>(u8"WriterMip0",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"ReaderMip0",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mip(0)));
					builder.SideEffect();
				}, kNoopExecute);

			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_dep_mip0_mip0.json")) };
			ASSERT_NE(FindPass(dump, u8"WriterMip0"), nullptr);
			EXPECT_FALSE(FindPass(dump, u8"WriterMip0")->culled); // mip0 の読者がいる → 生存
			EXPECT_EQ(graph.ValidationErrorCount(), 0u);
		}

		TEST_F(RenderGraphSubresourceTest, WriteMip0ThenReadMip1IsIndependentAndCulled)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };

			graph.AddComputePass<int>(u8"WriterMip0",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"ReaderMip1",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mip(1)));
					builder.SideEffect();
				}, kNoopExecute);

			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_dep_mip0_mip1.json")) };
			ASSERT_NE(FindPass(dump, u8"WriterMip0"), nullptr);
			// mip1 の読者は mip0 の書き込みに依存しない → 書き込みパスはカリングされる。
			EXPECT_TRUE(FindPass(dump, u8"WriterMip0")->culled);
		}

		TEST_F(RenderGraphSubresourceTest, SliceWriteThenSliceReadRespectsOverlap)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Array", ArrayDesc()) };

			graph.AddComputePass<int>(u8"WriterSlice0",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::MipSlice(0, 0)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"ReaderSlice1",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Slice(1)));
					builder.SideEffect();
				}, kNoopExecute);

			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_dep_slice.json")) };
			// slice0 書き込みは slice1 の読者に不要 → カリング。
			EXPECT_TRUE(FindPass(dump, u8"WriterSlice0")->culled);
		}

		TEST_F(RenderGraphSubresourceTest, WholeSliceWriteThenSingleSliceReadDepends)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Array", ArrayDesc()) };

			graph.AddComputePass<int>(u8"WriterAllSlices",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture)); // 既定 = mip0 全 slice
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"ReaderSlice1",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Slice(1)));
					builder.SideEffect();
				}, kNoopExecute);

			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_dep_all_slice.json")) };
			EXPECT_FALSE(FindPass(dump, u8"WriterAllSlices")->culled); // 全 slice 書き込み ⊃ slice1 → 依存
		}

		TEST_F(RenderGraphSubresourceTest, OverlappingMipRangesCreateDependency)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };

			graph.AddComputePass<int>(u8"WriterMip1",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(1)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"ReaderMips01",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mips(0, 2)));
					builder.SideEffect();
				}, kNoopExecute);

			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_dep_overlap.json")) };
			EXPECT_FALSE(FindPass(dump, u8"WriterMip1")->culled); // mips[0,2) ∩ mip1 ≠ ∅ → 依存
		}

		//------------------------------------------------------------------
		// 同一パス内の mip チェーン(downsample の形)とバリア範囲
		//------------------------------------------------------------------

		TEST_F(RenderGraphSubresourceTest, SamePassMipReadWriteIsValidAndEmitsRangedBarrier)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"MipChain", MippedDesc()) };

			graph.AddComputePass<int>(u8"WriterMip0",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
				}, kNoopExecute);
			// downsample: mip0 を SRV で読みつつ mip1 を UAV で書く(重なりが無いので合法)。
			graph.AddComputePass<int>(u8"Downsample",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mip(0)));
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(1)));
					builder.SideEffect();
				}, kNoopExecute);

			graph.Compile();
			EXPECT_EQ(graph.ValidationErrorCount(), 0u); // 非重複の同一パス read/write は合法

			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_same_pass_mip.json")) };
			// Downsample には「mip0 のみ」の UAV→SRV 遷移(範囲付きテクスチャバリア)が出る。
			// mip1 の UAV→UAV はレイアウト同一なのでグローバルバリアに畳まれ、テクスチャバリアには出ない。
			const std::vector<const TextureBarrierDump*> barriers{ BarriersOfPass(dump, u8"Downsample") };
			ASSERT_EQ(barriers.size(), 1u);
			EXPECT_FALSE(barriers[0]->range.wholeResource);
			EXPECT_EQ(barriers[0]->range.baseMip, 0);
			EXPECT_EQ(barriers[0]->range.mipCount, 1);
			EXPECT_EQ(barriers[0]->before, String{ u8"UavCompute" });
			EXPECT_EQ(barriers[0]->after, String{ u8"SrvCompute" });
		}

		//------------------------------------------------------------------
		// 検証エラー(範囲外・同一パス内の衝突)
		//------------------------------------------------------------------

		TEST_F(RenderGraphSubresourceTest, InvalidMipRangeIsValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };

			(void)graph.CreateSRV(texture, RGTextureSubresourceRange::Mips(3, 2)); // 4 mip に対し [3,5) → 範囲外
			EXPECT_GE(graph.ValidationErrorCount(), 1u);

			const uint32_t before{ graph.ValidationErrorCount() };
			(void)graph.CreateUAV(texture, RGTextureSubresourceRange::Mips(0, 2)); // UAV は単一 mip 必須
			EXPECT_GT(graph.ValidationErrorCount(), before);
		}

		TEST_F(RenderGraphSubresourceTest, InvalidSliceRangeIsValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Array", ArrayDesc()) };

			(void)graph.CreateSRV(texture, RGTextureSubresourceRange::Slices(1, 2)); // 2 slice に対し [1,3) → 範囲外
			EXPECT_GE(graph.ValidationErrorCount(), 1u);
		}

		TEST_F(RenderGraphSubresourceTest, SamePassOverlappingReadWriteIsValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };

			graph.AddComputePass<int>(u8"Conflict",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mip(0)));
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0))); // 同一 mip → 衝突
					builder.SideEffect();
				}, kNoopExecute);

			EXPECT_GE(graph.ValidationErrorCount(), 1u);
		}

		TEST_F(RenderGraphSubresourceTest, SamePassOverlappingUavWritesAreValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };

			graph.AddComputePass<int>(u8"DoubleWrite",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
					builder.SideEffect();
				}, kNoopExecute);

			EXPECT_GE(graph.ValidationErrorCount(), 1u);
		}

		//------------------------------------------------------------------
		// インポートの initial/final(サブリソース単位のエピローグ)
		//------------------------------------------------------------------

		TEST_F(RenderGraphSubresourceTest, ImportedFinalAccessRestoredPerMip)
		{
			RenderGraph graph{ Device(), Pool() };
			rhi::TextureDesc desc{ MippedDesc() };
			// 定常状態 SrvCompute のインポートテクスチャの mip1 だけを書き換える。
			const RGTextureHandle texture{ graph.ImportTexture(u8"PersistentMipped", ImportedTextureHandle(101), desc,
				rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };

			graph.AddComputePass<int>(u8"WriteMip1",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(1)));
				}, kNoopExecute);

			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"sub_import_final.json")) };

			// エピローグに「mip1 のみ」を UavCompute → SrvCompute へ戻す範囲付きバリアが出る
			// (他の mip は SrvCompute のまま=遷移不要)。
			const SubresourceGraphDump::BarrierEntry* epilogue{ nullptr };
			for (const auto& entry : dump.barriers)
			{
				if (entry.scope == StringView{ u8"epilogue" })
				{
					epilogue = &entry;
				}
			}
			ASSERT_NE(epilogue, nullptr);
			ASSERT_EQ(epilogue->textures.size(), 1u);
			EXPECT_FALSE(epilogue->textures[0].range.wholeResource);
			EXPECT_EQ(epilogue->textures[0].range.baseMip, 1);
			EXPECT_EQ(epilogue->textures[0].range.mipCount, 1);
			EXPECT_EQ(epilogue->textures[0].before, String{ u8"UavCompute" });
			EXPECT_EQ(epilogue->textures[0].after, String{ u8"SrvCompute" });
		}
		//------------------------------------------------------------------
		// P1: buffer の同一パス hazard 検証
		//------------------------------------------------------------------

		[[nodiscard]] rhi::BufferDesc UavBufferDesc(const char8_t* name)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = 256;
			desc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			desc.debugName = name;
			return desc;
		}

		// アクセストークンの有効 = 添字と生成元グラフの世代の両方が入っている(builder.Read/Write が作ったもの)。
		// 添字だけの手作りトークンは無効(registry 解決の世代照合まで素通りさせない)。
		TEST_F(RenderGraphSubresourceTest, BufferAccessTokenNeedsIndexAndGeneration)
		{
			EXPECT_FALSE(RGBufferReadAccess{}.IsValid());
			EXPECT_FALSE((RGBufferReadAccess{ .bufferIndex = 0 }.IsValid()));
			EXPECT_FALSE((RGBufferWriteAccess{ .bufferIndex = 0 }.IsValid()));
			EXPECT_FALSE((RGBufferReadAccess{ .graphGeneration = 1 }.IsValid()));

			RenderGraph graph{ Device(), Pool() };
			const RGBufferHandle buffer{ graph.CreateBuffer(u8"TokenBuf", UavBufferDesc(u8"TokenBuf")) };
			RGBufferReadAccess read{};
			RGBufferWriteAccess write{};
			graph.AddComputePass<int>(u8"TokenWrite",
				[&](ComputePassBuilder& builder, int&)
				{
					write = builder.Write(buffer, rhi::PipelineAccess::UavCompute);
					builder.SideEffect();
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"TokenRead",
				[&](ComputePassBuilder& builder, int&)
				{
					read = builder.Read(buffer, rhi::PipelineAccess::SrvCompute);
					builder.SideEffect();
				}, kNoopExecute);
			EXPECT_TRUE(write.IsValid());
			EXPECT_TRUE(read.IsValid());
			EXPECT_EQ(read.bufferIndex, 0u); // 添字 0 は有効(無効は 0xFFFF)
			EXPECT_NE(read.graphGeneration, RGBufferReadAccess::InvalidGeneration);
			EXPECT_EQ(read.graphGeneration, write.graphGeneration);
		}

		TEST_F(RenderGraphSubresourceTest, BufferReadWriteSamePassIsValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGBufferHandle buffer{ graph.CreateBuffer(u8"HazardBuf", UavBufferDesc(u8"HazardBuf")) };
			graph.AddComputePass<int>(u8"BufRW",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(buffer, rhi::PipelineAccess::SrvCompute);
					(void)builder.Write(buffer, rhi::PipelineAccess::UavCompute); // 同一 buffer を SRV+UAV = 危険
					builder.SideEffect();
				}, kNoopExecute);
			EXPECT_GE(graph.ValidationErrorCount(), 1u);
		}

		TEST_F(RenderGraphSubresourceTest, BufferDoubleWriteSamePassIsValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGBufferHandle buffer{ graph.CreateBuffer(u8"HazardBuf2", UavBufferDesc(u8"HazardBuf2")) };
			graph.AddComputePass<int>(u8"BufWW",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(buffer, rhi::PipelineAccess::UavCompute);
					(void)builder.Write(buffer, rhi::PipelineAccess::UavCompute); // 多重 write
					builder.SideEffect();
				}, kNoopExecute);
			EXPECT_GE(graph.ValidationErrorCount(), 1u);
		}

		// 出力ゼロパス = 必ずカリングされ実行されない(readback コピーで Write(imported) を宣言し忘れて
		// 結果が無言で全ゼロになる実バグの検出)。read のみ + SideEffect 無しを宣言時点で警告する。
		TEST_F(RenderGraphSubresourceTest, PassWithoutAnyOutputIsValidationError)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGBufferHandle buffer{ graph.CreateBuffer(u8"NoOutSrc", UavBufferDesc(u8"NoOutSrc")) };
			graph.AddComputePass<int>(u8"Producer",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(buffer, rhi::PipelineAccess::UavCompute);
					builder.SideEffect();
				}, kNoopExecute);
			const uint32_t before{ graph.ValidationErrorCount() };
			EXPECT_EQ(before, 0u);
			graph.AddComputePass<int>(u8"ReadOnlyNoSideEffect",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(buffer, rhi::PipelineAccess::SrvCompute); // Write/SideEffect 宣言忘れ
				}, kNoopExecute);
			EXPECT_GT(graph.ValidationErrorCount(), before);

			// SideEffect を宣言すれば合法(readback コピー等の正しい形)。
			const uint32_t after{ graph.ValidationErrorCount() };
			graph.AddComputePass<int>(u8"ReadOnlyWithSideEffect",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(buffer, rhi::PipelineAccess::SrvCompute);
					builder.SideEffect();
				}, kNoopExecute);
			EXPECT_EQ(graph.ValidationErrorCount(), after);
		}

		//------------------------------------------------------------------
		// P2c: write intent(Modify / Overwrite)によるカリング
		//------------------------------------------------------------------

		TEST_F(RenderGraphSubresourceTest, OverwriteCullsFullyCoveredProducer)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };
			graph.AddComputePass<int>(u8"DeadWriter",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"Overwriter",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
					builder.SideEffect();
				}, kNoopExecute);
			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"overwrite_cull.json")) };
			// mip0 を完全上書き・DeadWriter の版に他の読者が無い → DeadWriter はカリングされる。
			EXPECT_TRUE(FindPass(dump, u8"DeadWriter")->culled);
		}

		TEST_F(RenderGraphSubresourceTest, ReadWriteKeepsProducer)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };
			graph.AddComputePass<int>(u8"Writer",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"Rmw",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.ReadWrite(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0))); // ReadWrite=RMW → 旧生産者を保持
					builder.SideEffect();
				}, kNoopExecute);
			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"modify_keep.json")) };
			EXPECT_FALSE(FindPass(dump, u8"Writer")->culled); // ReadWrite は旧内容依存 → 保持
		}

		TEST_F(RenderGraphSubresourceTest, OverwriteKeepsProducerWithOtherReader)
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle texture{ graph.CreateTexture(u8"Mipped", MippedDesc()) };
			graph.AddComputePass<int>(u8"Writer",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"Reader",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Read(graph.CreateSRV(texture, RGTextureSubresourceRange::Mip(0)));
					builder.SideEffect();
				}, kNoopExecute);
			graph.AddComputePass<int>(u8"Overwriter",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture, RGTextureSubresourceRange::Mip(0)));
					builder.SideEffect();
				}, kNoopExecute);
			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"overwrite_reader.json")) };
			// Overwrite は自分の依存だけ張らない。Reader が版を保持しているので Writer は生存。
			EXPECT_FALSE(FindPass(dump, u8"Writer")->culled);
		}

		TEST_F(RenderGraphSubresourceTest, ClearColorTargetCullsDeadProducer)
		{
			RenderGraph graph{ Device(), Pool() };
			rhi::TextureDesc desc{};
			desc.width = 64;
			desc.height = 64;
			desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
			desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			const RGTextureHandle texture{ graph.CreateTexture(u8"ColorRt", desc) };
			graph.AddComputePass<int>(u8"DeadWriter",
				[&](ComputePassBuilder& builder, int&)
				{
					(void)builder.Write(graph.CreateUAV(texture));
				}, kNoopExecute);
			graph.AddRasterPass<int>(u8"ClearPass",
				[&](RasterPassBuilder& builder, int&)
				{
					// Clear_Store は旧内容を読まない → 自動的に Overwrite 意図。
					(void)builder.UseColorTarget(graph.CreateRTV(texture), rhi::RenderTargetAction::Clear_Store);
					builder.SideEffect();
				}, kNoopExecute);
			graph.Compile();
			const SubresourceGraphDump dump{ Parse(Export(graph, u8"clear_cull.json")) };
			EXPECT_TRUE(FindPass(dump, u8"DeadWriter")->culled); // Clear が上書き → 先行 UAV writer 不要
		}

		//------------------------------------------------------------------
		// buffer 宣言済みアクセストークン: 種別ズレ / 別グラフ stale の検出
		//------------------------------------------------------------------
#if ZEN_ENABLE_ASSERT
		// アサーションを致命化せず回数だけ数えるスコープハンドラ(検出の実証用)。
		struct ScopedAssertCounter final
		{
			int count{ 0 };
			AssertionHandler previous{};
			static inline ScopedAssertCounter* s_active{ nullptr };
			ScopedAssertCounter()
			{
				s_active = this;
				previous = SetAssertionHandler([](const AssertionFailure&) noexcept -> AssertionAction
					{
						if (s_active != nullptr) { ++s_active->count; }
						return AssertionAction::Continue; // 致命化せず継続(テスト側で安全に続行できる状況で使う)
					});
			}
			~ScopedAssertCounter()
			{
				(void)SetAssertionHandler(previous);
				s_active = nullptr;
			}
		};

		// 種別ズレ(read トークンを UAV 解決 / write トークンを SRV 解決)は **コンパイル時**に弾かれる:
		// GetSrvIndex は RGBufferReadAccess、GetUavIndex は RGBufferWriteAccess しか受けないので、
		//   registry.GetSrvIndex(builder.Write(...))  // ← RGBufferWriteAccess を渡すと compile error
		// となりランタイムテスト不能(= 型で保証されている)。ここでは世代 stale の検出のみ実証する。

		TEST_F(RenderGraphSubresourceTest, BufferTokenStaleGenerationDetected)
		{
			const rhi::BufferHandle real{ Device().CreateBuffer(UavBufferDesc(u8"GenBuf")) };
			RGBufferWriteAccess tokenFromA{};
			{
				RenderGraph graphA{ Device(), Pool() };
				const RGBufferHandle buf{ graphA.ImportBuffer(u8"GenBuf", real, Device().GetBufferDesc(real),
					rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute) };
				graphA.AddComputePass<int>(u8"W",
					[&](ComputePassBuilder& builder, int&)
					{
						tokenFromA = builder.Write(buf, rhi::PipelineAccess::UavCompute);
					}, kNoopExecute);
			}
			// 別グラフ(別世代)で同じ実体を import。bufferIndex は有効だが世代が違う。
			RenderGraph graphB{ Device(), Pool() };
			(void)graphB.ImportBuffer(u8"GenBuf", real, Device().GetBufferDesc(real),
				rhi::PipelineAccess::Undefined, rhi::PipelineAccess::UavCompute);

			ScopedAssertCounter counter;
			const RenderGraphRegistry registry{ graphB };
			(void)registry.GetBuffer(tokenFromA); // A 世代のトークンを B で解決 → 世代 assert
			EXPECT_GT(counter.count, 0);

			Device().DestroyBuffer(real);
		}
#endif // ZEN_ENABLE_ASSERT

	}
}
