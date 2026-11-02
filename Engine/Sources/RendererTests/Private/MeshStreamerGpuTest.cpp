#include <ZnRenderer/MeshStreamer.h>
#include <ZnMeshCook/MeshStreamingLayout.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnAsset/AssetFile.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphDebugSnapshot.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZenTesting/TempDirectory.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

// メッシュのページストリーミングの GPU 側(Docs/Design/MeshStreaming.md §5〜§7)。実デバイスで MeshStreamer を動かす。
// フィードバック(GPU の読み戻し)は SubmitFeedback に同じ形で渡す(本番の読み戻しもこの入口を通る)。
namespace zen::test
{
	namespace
	{
		RenderMeshData MakeGrid(const uint32_t cells)
		{
			RenderMeshData mesh{};
			for (uint32_t z = 0; z <= cells; ++z)
			{
				for (uint32_t x = 0; x <= cells; ++x)
				{
					StaticMeshVertex v{};
					v.position[0] = static_cast<float>(x);
					v.position[1] = 2.0f * std::sin(static_cast<float>(x) * 0.5f) * std::cos(static_cast<float>(z) * 0.5f);
					v.position[2] = static_cast<float>(z);
					v.normal[1] = 1.0f;
					mesh.vertices.push_back(v);
				}
			}
			for (uint32_t z = 0; z < cells; ++z)
			{
				for (uint32_t x = 0; x < cells; ++x)
				{
					const uint32_t i00{ z * (cells + 1) + x }, i10{ i00 + 1 }, i01{ i00 + cells + 1 }, i11{ i01 + 1 };
					mesh.indices.insert(mesh.indices.end(), { i00, i01, i10, i10, i01, i11 });
				}
			}
			mesh.subMeshes.push_back(StaticMeshSubMesh{ .firstIndex = 0, .indexCount = static_cast<uint32_t>(mesh.indices.size()), .materialSlot = 0 });
			mesh.boundsMin = Vector3f{ 0.0f, -2.0f, 0.0f };
			mesh.boundsMax = Vector3f{ static_cast<float>(cells), 2.0f, static_cast<float>(cells) };
			return mesh;
		}

		/** メモリ上のページ本体を返す読み出し元。corruptPage のページは頂点参照を範囲外に壊して返す。 */
		class MemoryPageSource final : public IMeshPageSource
		{
		public:
			explicit MemoryPageSource(std::vector<std::byte> pages) : _pages{ std::move(pages) } {}

			void Request(const uint32_t page, const uint64_t offsetBytes, const uint32_t sizeBytes) override
			{
				std::vector<std::byte> bytes(_pages.begin() + static_cast<std::ptrdiff_t>(offsetBytes),
					_pages.begin() + static_cast<std::ptrdiff_t>(offsetBytes + sizeBytes));
				if (page == corruptPage)
				{
					const uint32_t bad{ 0xFFFFFFu };
					std::memcpy(bytes.data(), &bad, sizeof(bad)); // 先頭の頂点参照をページの頂点数の外へ
				}
				_pending[page] = std::move(bytes);
				++requests;
			}
			Poll TryTake(const uint32_t page, std::vector<std::byte>& out) override
			{
				const auto it{ _pending.find(page) };
				if (it == _pending.end())
				{
					return Poll::Failed;
				}
				out = std::move(it->second);
				_pending.erase(it);
				return Poll::Ready;
			}
			void Cancel(const uint32_t page) override { _pending.erase(page); }

			uint32_t corruptPage{ 0xFFFFFFFFu };
			uint32_t requests{ 0 };

		private:
			std::vector<std::byte> _pages{};
			std::map<uint32_t, std::vector<std::byte>> _pending{};
		};

		class MeshStreamerGpuTest : public ::testing::Test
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
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				MeshStreamer::Config config{};
				config.rootPoolBytes = 1ull << 20;
				config.pagePoolBytes = 8ull * MeshStreamer::kSlotBytes;
				config.pageTableCapacity = 4096;
				config.requestCapacity = 256;
				_streamer = std::make_unique<MeshStreamer>(*_device, config);
				ASSERT_TRUE(_streamer->IsAvailable());

				// ページ化メッシュを書いて読む(本番と同じ読み手の検証を通す)。
				RenderMeshData mesh{ MakeGrid(128) };
				BuildMeshlets(mesh);
				MeshWriteOptions options{};
				options.enableStreaming = true;
				options.streamingRootBudgetBytes = 8u * 1024u;
				_file = _scratch / "paged.znasset";
				ASSERT_TRUE(WriteMeshAssetFile(_file.u8string().c_str(), Guid::Generate(), mesh, options));
				ASSERT_TRUE(ReadMeshAssetFile(_file.u8string().c_str(), _mesh));
				ASSERT_TRUE(_mesh.view.streaming.paged);
				ASSERT_TRUE(ReadAssetBulkChunk(_file.u8string().c_str(), _mesh.pageChunk, _pageData));
			}

			void TearDown() override
			{
				if (!_device) return;
				_device->WaitIdle();
				_streamer.reset();
				_pool.reset();
				_device.reset();
			}

			[[nodiscard]] MeshStreamingRegistration Register(std::shared_ptr<MemoryPageSource>& outSource)
			{
				outSource = std::make_shared<MemoryPageSource>(_pageData);
				MeshStreamingRegistration registration{};
				std::string error;
				EXPECT_TRUE(_streamer->Register(_mesh.view, outSource, registration, &error)) << error;
				return registration;
			}

			[[nodiscard]] static const RenderGraphDebugSnapshot::Pass* FindPass(const RenderGraphDebugSnapshot& snap, const char* name)
			{
				for (const RenderGraphDebugSnapshot::Pass& pass : snap.passes)
				{
					if (std::strcmp(reinterpret_cast<const char*>(pass.name.data()), name) == 0)
					{
						return &pass;
					}
				}
				return nullptr;
			}

			void AddDeclaredReader(RenderGraph& graph)
			{
				struct ReaderData final { RGBufferReadAccess pool{}; };
				graph.AddComputePass<ReaderData>(u8"DeclaredReader",
					[&](ComputePassBuilder& builder, ReaderData& data)
					{
						data.pool = builder.Read(_streamer->PoolHandle(graph), rhi::PipelineAccess::SrvCompute);
						builder.SideEffect();
					},
					[](const RenderGraphRegistry&, const ReaderData&, rhi::CommandContext&) {});
			}

			const zen::test::TempDirectory _scratch{ "ZenMeshStreamerGpuTest" };
			std::filesystem::path _file{};
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<MeshStreamer> _streamer{};
			LoadedRenderMesh _mesh{};
			std::vector<std::byte> _pageData{};
		};
	}

	// 階層カリングの木(Docs/Design/MeshletHierarchyCull.md §2.1)は根ブロックと同じ割り当ての、根の直後に置かれる。
	// 登録が返す位置(メッシュレット SRV からの相対)を読むと、cook の木と一致する。
	TEST_F(MeshStreamerGpuTest, HierarchyIsUploadedRightAfterTheRootBlock)
	{
		ASSERT_FALSE(_mesh.view.meshletHierarchy.empty()) << "前提: ページ化メッシュが木を持つ";
		std::shared_ptr<MemoryPageSource> source;
		const MeshStreamingRegistration registration{ Register(source) };
		ASSERT_NE(registration.hierarchyOffsetBytes, 0u) << "木の位置が登録に載っていない";
		const uint64_t bytes{ _mesh.view.meshletHierarchy.size() * sizeof(uint32_t) };
		const uint64_t poolOffset{ registration.rootOffsetBytes + _mesh.view.streaming.root.meshletViewOffset
			+ registration.hierarchyOffsetBytes };
		EXPECT_GE(registration.hierarchyOffsetBytes + _mesh.view.streaming.root.meshletViewOffset, _mesh.view.streaming.rootBlock.size())
			<< "木が根ブロックに重なっている";
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = bytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HierarchyReadback" }) };
		_streamer->BeginFrame();
		{
			RenderGraph graph{ *_device, *_pool };
			_streamer->AddUploadPasses(graph);
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HierarchyReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData final { RGBufferReadAccess pool{}; };
			graph.AddComputePass<CopyData>(u8"HierarchyCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.pool = builder.Read(_streamer->PoolHandle(graph), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, poolOffset, bytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.pool), poolOffset, bytes);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
		}
		EXPECT_EQ(0, std::memcmp(_device->GetMappedAddress(readback), _mesh.view.meshletHierarchy.data(), bytes))
			<< "プールの木が cook の木と違う";
		_device->DestroyBuffer(readback);
	}

	// クラスタの遮蔽の箱(RenderPipeline.md §2-1-h): ストリーマが根ブロックのストリーミングヘッダを実値に書き直しても、cook の bit1
	// (ヘッダの直後に箱がある)は残り、箱の区画は cook のままプールに載る(カリングのシェーダはこの bit で箱の有無を見る)。
	TEST_F(MeshStreamerGpuTest, ClusterBoxFlagAndSectionSurviveRootUpload)
	{
		const MeshStreamingView& streaming{ _mesh.view.streaming };
		ASSERT_EQ(streaming.clusterBoxes.size(), streaming.clusterCount) << "前提: ページ化メッシュが箱を持つ";
		std::shared_ptr<MemoryPageSource> source;
		const MeshStreamingRegistration registration{ Register(source) };
		const uint64_t bytes{ 16u + uint64_t{ streaming.clusterCount } * sizeof(MeshletOcclusionBox) };
		const uint64_t poolOffset{ registration.rootOffsetBytes + streaming.root.streamHeaderOffset };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = bytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ClusterBoxReadback" }) };
		_streamer->BeginFrame();
		{
			RenderGraph graph{ *_device, *_pool };
			_streamer->AddUploadPasses(graph);
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ClusterBoxReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = bytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			struct CopyData final { RGBufferReadAccess pool{}; };
			graph.AddComputePass<CopyData>(u8"ClusterBoxCopy",
				[&](ComputePassBuilder& builder, CopyData& data)
				{
					data.pool = builder.Read(_streamer->PoolHandle(graph), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, poolOffset, bytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
				{
					ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.pool), poolOffset, bytes);
				});
			graph.Compile();
			_device->WaitCpu(graph.Execute());
		}
		const auto* const words{ static_cast<const uint32_t*>(_device->GetMappedAddress(readback)) };
		EXPECT_EQ(words[3], kMeshStreamingHeaderFlagPaged | kMeshStreamingHeaderFlagClusterBoxes | kMeshStreamingHeaderFlagLeafMarker)
			<< "実行時のヘッダが箱か LOD0 識別の bit を落とした";
		EXPECT_EQ(0, std::memcmp(words + 4, streaming.clusterBoxes.data(), streaming.clusterCount * sizeof(MeshletOcclusionBox)))
			<< "プールの箱が cook の箱と違う";
		_device->DestroyBuffer(readback);
	}

	// 公開パス(§6.2): コピーがあるフレームは Upload → Publish、コピーが無いフレームでも Publish はカリングされずに残り、
	// 宣言した読み手の前でバリアが確定する(読み手自身は追加のバリアを要しない)。
	TEST_F(MeshStreamerGpuTest, PublishPassSurvivesCullingWithAndWithoutCopies)
	{
		std::shared_ptr<MemoryPageSource> source;
		(void)Register(source);
		for (uint32_t round = 0; round < 2; ++round)
		{
			_streamer->BeginFrame();
			RenderGraph graph{ *_device, *_pool };
			_streamer->AddUploadPasses(graph);
			_streamer->AddUploadPasses(graph); // 同じグラフに 2 回呼んでも 1 回分
			AddDeclaredReader(graph);
			graph.Compile();
			RenderGraphDebugSnapshot snap{};
			graph.BuildDebugSnapshot(snap);
			EXPECT_EQ(snap.validationErrors, 0u) << "round " << round;
			const RenderGraphDebugSnapshot::Pass* const upload{ FindPass(snap, "MeshStreamingUpload") };
			const RenderGraphDebugSnapshot::Pass* const publish{ FindPass(snap, "MeshStreamingPublish") };
			const RenderGraphDebugSnapshot::Pass* const reader{ FindPass(snap, "DeclaredReader") };
			ASSERT_NE(publish, nullptr) << "round " << round;
			ASSERT_NE(reader, nullptr);
			EXPECT_FALSE(publish->culled) << "round " << round << ": 読むだけの公開パスがカリングされた";
			EXPECT_TRUE(publish->hasSideEffect);
			EXPECT_EQ(reader->barrierCount, 0u) << "round " << round << ": 公開パスがバリアを確定していない";
			if (round == 0)
			{
				ASSERT_NE(upload, nullptr) << "登録した根ブロックのコピーが無い";
				EXPECT_FALSE(upload->culled);
				EXPECT_GE(publish->barrierCount, 1u);
			}
			else
			{
				EXPECT_EQ(upload, nullptr) << "コピーの無いフレームにコピーのパスを積んだ";
			}
			graph.Execute();
		}
	}

	// 登録番号を再利用したとき、前の登録の streamKey の要求(読み戻しの遅れで届く)は捨てる。
	TEST_F(MeshStreamerGpuTest, StaleStreamKeyAfterReRegistrationIsIgnored)
	{
		std::shared_ptr<MemoryPageSource> sourceA;
		const MeshStreamingRegistration a{ Register(sourceA) };
		const uint32_t keyA{ _streamer->StreamKeyOf(a.handle) };
		_streamer->Unregister(a.handle);
		std::shared_ptr<MemoryPageSource> sourceB;
		const MeshStreamingRegistration b{ Register(sourceB) };
		ASSERT_EQ(b.handle.index, a.handle.index) << "テストの前提: 番号を再利用する";
		const uint32_t keyB{ _streamer->StreamKeyOf(b.handle) };
		ASSERT_NE(keyA, keyB);

		const uint32_t lastPage{ static_cast<uint32_t>(_mesh.view.streaming.pages.size() - 1) };
		_streamer->BeginFrame();
		const MeshStreamingFeedbackRecord stale{ keyA, lastPage, 1.0f };
		_streamer->SubmitFeedback({}, Span<const MeshStreamingFeedbackRecord>{ &stale, 1 }, false, false, 1);
		_streamer->BeginFrame();
		EXPECT_EQ(sourceB->requests, 0u) << "古い streamKey の要求で読み込んだ";
		EXPECT_EQ(_streamer->GetStats().policy.wantedNotLoaded + _streamer->GetStats().policy.loading, 0u);

		const MeshStreamingFeedbackRecord current{ keyB, lastPage, 1.0f };
		_streamer->SubmitFeedback({}, Span<const MeshStreamingFeedbackRecord>{ &current, 1 }, false, false, 2);
		_streamer->BeginFrame();
		EXPECT_GT(sourceB->requests, 0u) << "今の streamKey の要求で読み込まない";
	}

	// 要求 → 読み込み → 導入(依存と一緒)→ 収束。VisBuffer を描かない(要求を出すビューが無い)状態でも収束の判定が止まらない。
	TEST_F(MeshStreamerGpuTest, RequestedPageAndDependenciesBecomeResidentAndSettle)
	{
		std::shared_ptr<MemoryPageSource> source;
		const MeshStreamingRegistration registration{ Register(source) };
		const uint32_t key{ _streamer->StreamKeyOf(registration.handle) };
		const uint32_t lastPage{ static_cast<uint32_t>(_mesh.view.streaming.pages.size() - 1) };
		_streamer->BeginFrame();
		const MeshStreamingFeedbackRecord request{ key, lastPage, 4.0f };
		_streamer->SubmitFeedback({}, Span<const MeshStreamingFeedbackRecord>{ &request, 1 }, false, false, 1);
		for (uint32_t frame = 0; frame < 4; ++frame)
		{
			_streamer->BeginFrame(); // 読み込みを出す → 取る → 導入
			RenderGraph graph{ *_device, *_pool };
			_streamer->AddUploadPasses(graph);
			graph.Compile();
			graph.Execute();
		}
		const MeshStreamingStats stats{ _streamer->GetStats() };
		const MeshStreamingPage& page{ _mesh.view.streaming.pages[lastPage] };
		EXPECT_GE(stats.policy.residentPages, 1u + page.dependencyCount) << "要求したページと依存が常駐していない";
		EXPECT_EQ(stats.loadFailures, 0u);
		EXPECT_TRUE(_streamer->IsSettled()) << "要求を出すビューが無いのに収束しない(レガシー描画だけの撮影が止まる)";
	}

	// 壊れたページ(頂点参照が範囲外)は常駐にしない(読み込みの失敗として数え、粗いまま描く)。
	TEST_F(MeshStreamerGpuTest, CorruptPageIsRejectedNotInstalled)
	{
		std::shared_ptr<MemoryPageSource> source;
		const MeshStreamingRegistration registration{ Register(source) };
		const uint32_t key{ _streamer->StreamKeyOf(registration.handle) };
		source->corruptPage = 0;
		_streamer->BeginFrame();
		const MeshStreamingFeedbackRecord request{ key, 0, 1.0f };
		_streamer->SubmitFeedback({}, Span<const MeshStreamingFeedbackRecord>{ &request, 1 }, false, false, 1);
		for (uint32_t frame = 0; frame < 4; ++frame)
		{
			_streamer->BeginFrame();
		}
		const MeshStreamingStats stats{ _streamer->GetStats() };
		EXPECT_EQ(stats.loadFailures, 1u);
		EXPECT_EQ(stats.policy.failedPages, 1u);
		EXPECT_EQ(stats.policy.residentPages, 0u);
	}

	// 転送予算(§6.2): 本番の順(BeginFrame → 同期点で根を登録 → AddUploadPasses)で、その根の量がページの予算から引かれる。
	TEST_F(MeshStreamerGpuTest, RootsRegisteredAfterBeginFrameAreChargedToThatFramesPageBudget)
	{
		ASSERT_TRUE(ConsoleRegistry::Get().ExecuteWithStatus(u8"r.MeshStreaming.MaxUploadMBPerFrame 1").succeeded);
		_streamer->BeginFrame();
		std::shared_ptr<MemoryPageSource> source;
		(void)Register(source); // BeginFrame の後(同期点)に登録
		RenderGraph graph{ *_device, *_pool };
		_streamer->AddUploadPasses(graph);
		const uint64_t budget{ 1ull << 20 };
		// 根ブロックと、根と一緒に送る階層カリングの木(MeshletHierarchyCull.md §2.1)。
		const uint64_t rootBytes{ _mesh.view.streaming.rootBlock.size() + _mesh.view.meshletHierarchy.size() * sizeof(uint32_t) };
		EXPECT_EQ(_streamer->GetStats().pageBudgetLastFrame, budget - rootBytes) << "根の量がそのフレームのページの予算から引かれていない";
		graph.Compile();
		graph.Execute();
		// 次のフレームは根の登録が無い = 予算まるごと。
		_streamer->BeginFrame();
		RenderGraph next{ *_device, *_pool };
		_streamer->AddUploadPasses(next);
		EXPECT_EQ(_streamer->GetStats().pageBudgetLastFrame, budget);
		next.Compile();
		next.Execute();
		ASSERT_TRUE(ConsoleRegistry::Get().ExecuteWithStatus(u8"r.MeshStreaming.MaxUploadMBPerFrame 16").succeeded);
	}

	// 公開パスの同期(§6.2): 宣言しない読み手だけ(レガシー描画)でも公開パスが全読み手のアクセス(SrvCompute | SrvNonPixel | SrvPixel)へ
	// 遷移を確定し、async compute の読み手(影のカリング)はコピー / 公開を含むバッチを待つ。
	TEST_F(MeshStreamerGpuTest, PublishBarrierCoversAllReadersAndAsyncReaderWaits)
	{
		std::shared_ptr<MemoryPageSource> source;
		(void)Register(source);
		_streamer->BeginFrame();
		RenderGraph graph{ *_device, *_pool };
		_streamer->AddUploadPasses(graph);
		{
			// async compute の読み手(読みを宣言する)。
			const RenderGraph::AsyncComputeScope async{ graph };
			struct ReaderData final { RGBufferReadAccess pool{}; };
			graph.AddComputePass<ReaderData>(u8"AsyncReader",
				[&](ComputePassBuilder& builder, ReaderData& data)
				{
					data.pool = builder.Read(_streamer->PoolHandle(graph), rhi::PipelineAccess::SrvCompute);
					builder.SideEffect();
				},
				[](const RenderGraphRegistry&, const ReaderData&, rhi::CommandContext&) {});
		}
		graph.Compile();
		RenderGraphDebugSnapshot snap{};
		graph.BuildDebugSnapshot(snap);
		EXPECT_EQ(snap.validationErrors, 0u);
		const RenderGraphDebugSnapshot::Pass* const upload{ FindPass(snap, "MeshStreamingUpload") };
		const RenderGraphDebugSnapshot::Pass* const publish{ FindPass(snap, "MeshStreamingPublish") };
		const RenderGraphDebugSnapshot::Pass* const reader{ FindPass(snap, "AsyncReader") };
		ASSERT_NE(upload, nullptr);
		ASSERT_NE(publish, nullptr);
		ASSERT_NE(reader, nullptr);
		EXPECT_FALSE(upload->asyncCompute);
		EXPECT_FALSE(publish->asyncCompute) << "公開パスは Graphics キュー";
		// 公開のバリア: コピー → 全読み手のアクセス。
		const uint32_t required{ static_cast<uint32_t>(rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel
			| rhi::PipelineAccess::SrvPixel) };
		EXPECT_NE(publish->globalBarrierBefore & static_cast<uint32_t>(rhi::PipelineAccess::CopyDst), 0u);
		EXPECT_EQ(publish->globalBarrierAfter & required, required) << "公開のバリアが全読み手のアクセスを含まない";
		// async の読み手は、公開パスのバッチ(またはそれより後の Graphics バッチ)を待つ。
		ASSERT_TRUE(reader->asyncCompute);
		ASSERT_LT(reader->batchIndex, snap.batches.size());
		bool waitsForPublish{ false };
		for (const uint16_t waited : snap.batches[reader->batchIndex].waitBatches)
		{
			waitsForPublish = waitsForPublish || (!snap.batches[waited].asyncCompute && waited >= publish->batchIndex);
		}
		EXPECT_TRUE(waitsForPublish) << "async compute の読み手がコピー / 公開を待たない";
		graph.Execute();
	}
}
