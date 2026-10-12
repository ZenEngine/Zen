#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphCopy.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h> // r.RenderGraph.WaitAtDependency を一時的に変える
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// RenderGraph の部分領域コピーパス(RenderGraphCopy.h)と GpuUploadManager の部分領域アップロードを
// 実 GPU で往復させて検証する(宣言 → Compile → Execute → readback)。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 8 };

		class RenderGraphCopyTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI device is not available.";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_uploads = std::make_unique<GpuUploadManager>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_uploads.reset();
				_pool.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					ADD_FAILURE() << AsChar(message.c_str());
				}
			}

			[[nodiscard]] rhi::Device& Device() { return *_device; }
			[[nodiscard]] RenderGraphResourcePool& Pool() { return *_pool; }
			[[nodiscard]] GpuUploadManager& Uploads() { return *_uploads; }

			/** 単色 RGBA8(ShaderResource|CopyDst|CopySrc)。GpuUploadManager の全域アップロード経由で塗る。 */
			[[nodiscard]] rhi::TextureHandle CreateSolid(const uint8_t rgba[4], const char8_t* name)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination | rhi::TextureUsage::CopySource;
				desc.debugName = name;
				const rhi::TextureHandle tex{ _device->CreateTexture(desc) };

				std::vector<std::byte> pixels(static_cast<size_t>(kSize) * kSize * 4);
				for (size_t i{ 0 }; i < pixels.size(); i += 4)
				{
					std::memcpy(pixels.data() + i, rgba, 4);
				}
				_uploads->UploadTexture(tex, 0, 0, pixels);
				_uploads->Flush();
				return tex;
			}

			/**
			* 全域をリードバックして RGBA 配列で返す。current が CopySrc 以外なら、コピーと同じコマンドリストで
			* CopySrc へ遷移する(遷移だけの独立提出は D3D12 警告 1356 = バリアだけの ExecuteCommandLists になる)。
			*/
			[[nodiscard]] std::vector<uint8_t> Readback(rhi::TextureHandle tex,
				rhi::PipelineAccess current = rhi::PipelineAccess::CopySrc)
			{
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(tex, 0) };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"CopyTestReadback" }) };
				rhi::CommandContext* ctx{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				if (current != rhi::PipelineAccess::CopySrc)
				{
					ctx->TextureLayoutBarrier({ .texture = tex, .before = current, .after = rhi::PipelineAccess::CopySrc });
				}
				ctx->CopyTextureToBuffer(readback, 0, tex, 0, 0);
				rhi::CommandContext* contexts[]{ ctx };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));

				std::vector<uint8_t> result(static_cast<size_t>(kSize) * kSize * 4);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					std::memcpy(result.data() + static_cast<size_t>(y) * kSize * 4, mapped + static_cast<size_t>(y) * layout.rowPitchInBytes, kSize * 4);
				}
				_device->DestroyBuffer(readback);
				return result;
			}

			static void ExpectPixel(const std::vector<uint8_t>& image, uint32_t x, uint32_t y, const uint8_t rgba[4])
			{
				const uint8_t* p{ image.data() + (static_cast<size_t>(y) * kSize + x) * 4 };
				EXPECT_EQ(p[0], rgba[0]) << "(" << x << "," << y << ")";
				EXPECT_EQ(p[1], rgba[1]) << "(" << x << "," << y << ")";
				EXPECT_EQ(p[2], rgba[2]) << "(" << x << "," << y << ")";
			}

		private:
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<GpuUploadManager> _uploads{};
		};

		const uint8_t kRed[4]{ 255, 0, 0, 255 };
		const uint8_t kBlue[4]{ 0, 0, 255, 255 };
		const uint8_t kGreen[4]{ 0, 255, 0, 255 };
	}

	// テクスチャ間の部分領域コピーをグラフのパスとして積む: 赤の (4,4)-(8,8) を青の (1,1) へ。
	// 末尾が async compute のグラフ(プロファイラなし)でも、エピローグ(import の最終状態への復帰)がバリアだけの独立提出に
	// ならない / なっても GPU を待たせない = D3D12 警告 1356(NON_OPTIMAL_BARRIER_ONLY_EXECUTE_COMMAND_LISTS)が出ない
	// (TearDown が警告も失敗にする)。復帰先は RenderGraph::Execute のレーン:
	//  - グラフィックスで最後に使った import → 最後のグラフィックスバッチの末尾
	//  - コンピュートで最後に使い、最終状態がコンピュートキューで合法 → 最後のコンピュートバッチの末尾
	//  - コンピュートで最後に使い、最終状態がピクセル用 → 合流後(フェンス待ちの後 = レイアウトだけ移す)
	// 復帰を確かめるため、宣言した最終状態から読み戻す(実際のレイアウトが違えば GPU 検証が失敗にする)。内容も比べる。
	TEST_F(RenderGraphCopyTest, AsyncComputeTailEpilogueRestoresFinalStatesWithoutBarrierOnlySubmit)
	{
		const rhi::TextureHandle graphicsSrc{ CreateSolid(kRed, u8"RgEpilogueGraphicsSrc") };
		const rhi::TextureHandle graphicsDst{ CreateSolid(kBlue, u8"RgEpilogueGraphicsDst") };
		const rhi::TextureHandle computeSrc{ CreateSolid(kGreen, u8"RgEpilogueComputeSrc") };
		const rhi::TextureHandle computeDst{ CreateSolid(kBlue, u8"RgEpilogueComputeDst") };
		const rhi::TextureHandle pixelDst{ CreateSolid(kBlue, u8"RgEpiloguePixelDst") };

		{
			RenderGraph graph{ Device(), Pool() };
			const auto import = [&](const char8_t* name, const rhi::TextureHandle texture, const rhi::PipelineAccess final)
			{
				return graph.ImportTexture(name, texture, Device().GetTextureDesc(texture), rhi::PipelineAccess::SrvPixel, final);
			};
			const RGTextureHandle gSrc{ import(u8"GraphicsSrc", graphicsSrc, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle gDst{ import(u8"GraphicsDst", graphicsDst, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle cSrc{ import(u8"ComputeSrc", computeSrc, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle cDst{ import(u8"ComputeDst", computeDst, rhi::PipelineAccess::SrvCompute) };
			const RGTextureHandle pDst{ import(u8"PixelDst", pixelDst, rhi::PipelineAccess::SrvPixel) };
			const rhi::TextureCopyRegion whole{ .width = kSize, .height = kSize };
			AddCopyTextureRegionPass(graph, u8"GraphicsCopy", gDst, rhi::TextureCopyRegion{}, gSrc, whole);
			{
				const RenderGraph::AsyncComputeScope async{ graph };
				AddCopyTextureRegionPass(graph, u8"AsyncCopy", cDst, rhi::TextureCopyRegion{}, cSrc, whole);
				AddCopyTextureRegionPass(graph, u8"AsyncCopyToPixelResource", pDst, rhi::TextureCopyRegion{}, cSrc, whole);
			}
			graph.Compile();
			EXPECT_EQ(graph.ValidationErrorCount(), 0u);
			Device().WaitCpu(graph.Execute());
		}

		ExpectPixel(Readback(graphicsDst, rhi::PipelineAccess::SrvPixel), 3, 3, kRed);
		ExpectPixel(Readback(computeDst, rhi::PipelineAccess::SrvCompute), 3, 3, kGreen);
		ExpectPixel(Readback(pixelDst, rhi::PipelineAccess::SrvPixel), 3, 3, kGreen);
		(void)Readback(graphicsSrc, rhi::PipelineAccess::SrvPixel);
		(void)Readback(computeSrc, rhi::PipelineAccess::SrvCompute);

		Device().DestroyTexture(graphicsSrc);
		Device().DestroyTexture(graphicsDst);
		Device().DestroyTexture(computeSrc);
		Device().DestroyTexture(computeDst);
		Device().DestroyTexture(pixelDst);
	}

	// 末尾が async compute のグラフでも、Execute() が返す SyncPoint はコンピュートの完了を含む(呼び出し側の WaitCpu が
	// 「グラフ全体の完了」を意味する契約)。追加の提出なしに、待った直後の readback バッファの中身を読む。
	TEST_F(RenderGraphCopyTest, ExecuteSyncPointCoversAsyncComputeTail)
	{
		const rhi::TextureHandle source{ CreateSolid(kGreen, u8"RgSyncPointSrc") };
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(source, 0) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RgSyncPointReadback" }) };
		{
			RenderGraph graph{ Device(), Pool() };
			// コンピュートだけのグラフ = グラフィックス専用の状態からの引き渡し先が無いので、初期状態はコンピュートで扱える SRV
			// (レイアウトは SrvPixel と同じ SHADER_RESOURCE)。
			const RGTextureHandle rgSource{ graph.ImportTexture(u8"Src", source, Device().GetTextureDesc(source),
				rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
			const RGBufferHandle rgReadback{ graph.ImportBuffer(u8"Readback", readback, Device().GetBufferDesc(readback),
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			{
				const RenderGraph::AsyncComputeScope async{ graph };
				AddCopyTextureToBufferRegionPass(graph, u8"AsyncReadback", rgReadback, 0, rgSource,
					rhi::TextureCopyRegion{ .width = kSize, .height = kSize });
			}
			graph.Compile();
			EXPECT_EQ(graph.ValidationErrorCount(), 0u);
			Device().WaitCpu(graph.Execute()); // ここで待つのはグラフが返した SyncPoint だけ
		}
		const uint8_t* mapped{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		ASSERT_NE(mapped, nullptr);
		const uint8_t* pixel{ mapped + static_cast<size_t>(3) * layout.rowPitchInBytes + 3u * 4u };
		EXPECT_EQ(pixel[0], kGreen[0]);
		EXPECT_EQ(pixel[1], kGreen[1]) << "SyncPoint がコンピュートの完了を含まない(コピーが終わる前に読んだ)";
		EXPECT_EQ(pixel[2], kGreen[2]);
		Device().DestroyBuffer(readback);
		Device().DestroyTexture(source);
	}

	// 転送先は部分書き込み(ReadWrite)なので、インポート時の内容(青)が領域外に残る。
	TEST_F(RenderGraphCopyTest, CopyTextureRegionPassKeepsUntouchedPixels)
	{
		const rhi::TextureHandle src{ CreateSolid(kRed, u8"RgCopySrc") };
		const rhi::TextureHandle dst{ CreateSolid(kBlue, u8"RgCopyDst") };

		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle rgSrc{ graph.ImportTexture(u8"Src", src, Device().GetTextureDesc(src),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle rgDst{ graph.ImportTexture(u8"Dst", dst, Device().GetTextureDesc(dst),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::CopySrc) };
			AddCopyTextureRegionPass(graph, u8"RegionCopy",
				rgDst, rhi::TextureCopyRegion{ .x = 1, .y = 1 },
				rgSrc, rhi::TextureCopyRegion{ .x = 4, .y = 4, .width = 4, .height = 4 });
			graph.Compile();
			EXPECT_EQ(graph.ValidationErrorCount(), 0u);
			Device().WaitCpu(graph.Execute());
		}

		const std::vector<uint8_t> image{ Readback(dst) };
		ExpectPixel(image, 0, 0, kBlue);
		ExpectPixel(image, 1, 1, kRed);
		ExpectPixel(image, 4, 4, kRed);
		ExpectPixel(image, 5, 5, kBlue);
		ExpectPixel(image, 7, 7, kBlue);
		ExpectPixel(image, 1, 5, kBlue);

		Device().DestroyTexture(src);
		Device().DestroyTexture(dst);
	}

	// グラフ内バッファ(staging)→ テクスチャ部分領域、と テクスチャ部分領域 → バッファの往復。
	TEST_F(RenderGraphCopyTest, BufferTextureRegionRoundTrip)
	{
		const rhi::TextureHandle tex{ CreateSolid(kBlue, u8"RgRegionTex") };

		// 2x2 の緑を (6,6) に置くステージング(Upload バッファ)。
		const rhi::TextureCopyRegion region{ .x = 6, .y = 6, .width = 2, .height = 2 };
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(tex, region) };
		const rhi::BufferHandle staging{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"RgRegionStaging" }) };
		uint8_t* mapped{ static_cast<uint8_t*>(Device().GetMappedAddress(staging)) };
		for (uint32_t y{ 0 }; y < 2; ++y)
		{
			for (uint32_t x{ 0 }; x < 2; ++x)
			{
				std::memcpy(mapped + y * layout.rowPitchInBytes + x * 4, kGreen, 4);
			}
		}
		// 部分リードバック先(readback バッファ)。(5,5)-(8,8) の 3x3。
		const rhi::TextureCopyRegion readRegion{ .x = 5, .y = 5, .width = 3, .height = 3 };
		const rhi::TextureUploadLayout readLayout{ Device().GetTextureUploadLayout(tex, readRegion) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = readLayout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RgRegionReadback" }) };

		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle rgTex{ graph.ImportTexture(u8"Tex", tex, Device().GetTextureDesc(tex),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGBufferHandle rgStaging{ graph.ImportBuffer(u8"Staging", staging, Device().GetBufferDesc(staging),
				rhi::PipelineAccess::CopySrc, rhi::PipelineAccess::Undefined) };
			const RGBufferHandle rgReadback{ graph.ImportBuffer(u8"Readback", readback, Device().GetBufferDesc(readback),
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::Undefined) };
			AddCopyBufferToTextureRegionPass(graph, u8"UploadRegion", rgTex, region, rgStaging, 0);
			AddCopyTextureToBufferRegionPass(graph, u8"ReadbackRegion", rgReadback, 0, rgTex, readRegion);
			graph.Compile();
			EXPECT_EQ(graph.ValidationErrorCount(), 0u);
			Device().WaitCpu(graph.Execute());
		}

		const uint8_t* result{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		const auto pixel = [&](uint32_t x, uint32_t y) { return result + y * readLayout.rowPitchInBytes + x * 4; };
		EXPECT_EQ(pixel(0, 0)[2], 255u); // (5,5) 青
		EXPECT_EQ(pixel(1, 1)[1], 255u); // (6,6) 緑
		EXPECT_EQ(pixel(2, 2)[1], 255u); // (7,7) 緑
		EXPECT_EQ(pixel(0, 2)[2], 255u); // (5,7) 青

		Device().DestroyBuffer(staging);
		Device().DestroyBuffer(readback);
		Device().DestroyTexture(tex);
	}

	// GpuUploadManager::UploadTextureRegion: 既存テクスチャの一部だけを書き換え、他は残る。
	TEST_F(RenderGraphCopyTest, UploadManagerRegionUpdatePreservesContent)
	{
		const rhi::TextureHandle tex{ CreateSolid(kBlue, u8"UploadRegionTex") };

		// 3x2 の赤を (2,3) へ(密な行 = 3*4 バイト × 2 行)。
		std::vector<std::byte> dense(3 * 2 * 4);
		for (size_t i{ 0 }; i < dense.size(); i += 4)
		{
			std::memcpy(dense.data() + i, kRed, 4);
		}
		Uploads().UploadTextureRegion(tex, rhi::TextureCopyRegion{ .x = 2, .y = 3, .width = 3, .height = 2 }, dense,
			rhi::PipelineAccess::SrvPixel);
		Uploads().Flush();

		// アップロードの最終状態 SrvPixel から読む(CopySrc への遷移は Readback がコピーと同じリストで行う)。
		const std::vector<uint8_t> image{ Readback(tex, rhi::PipelineAccess::SrvPixel) };
		ExpectPixel(image, 2, 3, kRed);
		ExpectPixel(image, 4, 4, kRed);
		ExpectPixel(image, 1, 3, kBlue);
		ExpectPixel(image, 5, 3, kBlue);
		ExpectPixel(image, 2, 2, kBlue);
		ExpectPixel(image, 2, 5, kBlue);

		Uploads().RetireCompleted();
		Device().DestroyTexture(tex);
	}

	// ロード時に増えた staging ページは、Free のまま kIdleRetiresBeforeRelease 回続くと下限枚数まで破棄される。
	TEST_F(RenderGraphCopyTest, UploadManagerReleasesIdlePagesDownToMinimum)
	{
		constexpr uint64_t kBytes{ 3ull * 1024 * 1024 }; // 4 MB ページに 1 個ずつしか入らない
		constexpr int32_t kBufferCount{ 5 };
		std::vector<rhi::BufferHandle> buffers{};
		const std::vector<std::byte> data(kBytes, std::byte{ 0x5A });
		for (int32_t index{ 0 }; index < kBufferCount; ++index)
		{
			buffers.push_back(Device().CreateBuffer(rhi::BufferDesc{
				.sizeInBytes = kBytes, .usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
				.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"UploadPageTrim" }));
			Uploads().UploadBuffer(buffers.back(), 0, data);
		}
		Uploads().Flush();
		EXPECT_EQ(Uploads().DebugPageCount(), static_cast<uint32_t>(kBufferCount));

		Device().WaitIdle();
		Uploads().RetireCompleted(); // InFlight → Free
		for (uint32_t call{ 0 }; call + 1 < GpuUploadManager::kIdleRetiresBeforeRelease; ++call)
		{
			Uploads().RetireCompleted();
		}
		EXPECT_EQ(Uploads().DebugPageCount(), static_cast<uint32_t>(kBufferCount)) << "待ち回数の前に破棄した";
		Uploads().RetireCompleted();
		EXPECT_EQ(Uploads().DebugPageCount(), GpuUploadManager::kMinPooledPages);

		// 破棄後もアップロードは続けられる(空きスロットを再利用して新しいページを作る)。
		Uploads().UploadBuffer(buffers.front(), 0, data);
		Uploads().Flush();
		Device().WaitIdle();
		Uploads().RetireCompleted();

		for (const rhi::BufferHandle buffer : buffers)
		{
			Device().DestroyBuffer(buffer);
		}
	}

	namespace
	{
		/** r.RenderGraph.WaitAtDependency をテストの間だけ変える(終了時に値と優先度を戻す)。 */
		class ScopedWaitAtDependencyCvar final
		{
		public:
			explicit ScopedWaitAtDependencyCvar(const char8_t* value)
				: _cvar{ ConsoleRegistry::Get().FindCVar(u8"r.RenderGraph.WaitAtDependency") }
			{
				EXPECT_NE(_cvar, nullptr) << "r.RenderGraph.WaitAtDependency が登録されていない";
				if (_cvar != nullptr)
				{
					_saved = _cvar->CaptureState();
					EXPECT_TRUE(_cvar->SetFromString(value, CVarSetBy::Console));
				}
			}
			~ScopedWaitAtDependencyCvar()
			{
				if (_cvar != nullptr)
				{
					(void)_cvar->RestoreState(_saved);
				}
			}
			ScopedWaitAtDependencyCvar(const ScopedWaitAtDependencyCvar&) = delete;
			ScopedWaitAtDependencyCvar& operator=(const ScopedWaitAtDependencyCvar&) = delete;
		private:
			ICVar* _cvar{ nullptr };
			CVarState _saved{};
		};

		/** 提出列の期待値(バッチの提出・待ちだけ。エピローグ・合流の batchIndex = 0xFFFF は除く)。 */
		struct ExpectedExecuteEvent final
		{
			RenderGraph::ExecuteEvent::Kind kind{ RenderGraph::ExecuteEvent::Kind::Submit };
			uint16_t batchIndex{ 0 };
			uint16_t firstPassOffset{ 0 }; // Submit のみ
			uint16_t passCount{ 0 };       // Submit のみ
			uint16_t waitBatch{ 0xFFFF };  // WaitGpu のみ
		};

		[[nodiscard]] ExpectedExecuteEvent ExpectSubmit(const uint16_t batchIndex, const uint16_t firstPassOffset, const uint16_t passCount)
		{
			return ExpectedExecuteEvent{ .kind = RenderGraph::ExecuteEvent::Kind::Submit, .batchIndex = batchIndex,
				.firstPassOffset = firstPassOffset, .passCount = passCount };
		}

		[[nodiscard]] ExpectedExecuteEvent ExpectWaitGpu(const uint16_t batchIndex, const uint16_t waitBatch)
		{
			return ExpectedExecuteEvent{ .kind = RenderGraph::ExecuteEvent::Kind::WaitGpu, .batchIndex = batchIndex, .waitBatch = waitBatch };
		}

		[[nodiscard]] std::string DescribeExecuteEvent(const RenderGraph::ExecuteEvent& event)
		{
			return event.kind == RenderGraph::ExecuteEvent::Kind::Submit
				? "Submit(batch " + std::to_string(event.batchIndex) + ", passes [" + std::to_string(event.firstPassOffset) + ", +"
					+ std::to_string(event.passCount) + "))"
				: "WaitGpu(batch " + std::to_string(event.batchIndex) + " <- batch " + std::to_string(event.waitBatch) + ")";
		}

		/** バッチの提出・待ちの列が期待どおりか(順序も見る)。 */
		void ExpectBatchExecuteEvents(const RenderGraph& graph, const std::vector<ExpectedExecuteEvent>& expected, const char* label)
		{
			std::vector<RenderGraph::ExecuteEvent> actual{};
			std::string actualText{};
			for (const RenderGraph::ExecuteEvent& event : graph.DebugExecuteEvents())
			{
				if (event.batchIndex == 0xFFFF)
				{
					continue; // エピローグ・合流
				}
				actual.push_back(event);
				actualText += "  " + DescribeExecuteEvent(event) + "\n";
			}
			ASSERT_EQ(actual.size(), expected.size()) << label << ": 提出列が違う:\n" << actualText;
			for (size_t i{ 0 }; i < expected.size(); ++i)
			{
				EXPECT_EQ(actual[i].kind, expected[i].kind) << label << " [" << i << "]:\n" << actualText;
				EXPECT_EQ(actual[i].batchIndex, expected[i].batchIndex) << label << " [" << i << "]:\n" << actualText;
				if (expected[i].kind == RenderGraph::ExecuteEvent::Kind::Submit)
				{
					EXPECT_EQ(actual[i].firstPassOffset, expected[i].firstPassOffset) << label << " [" << i << "]:\n" << actualText;
					EXPECT_EQ(actual[i].passCount, expected[i].passCount) << label << " [" << i << "]:\n" << actualText;
				}
				else
				{
					EXPECT_EQ(actual[i].waitBatch, expected[i].waitBatch) << label << " [" << i << "]:\n" << actualText;
				}
			}
		}
	}

	// 待ち点で提出が分かれる(Docs/Design/RenderGraphQueueWaitPoints.md §2.3)ことを、実機の提出・待ちの列(DebugExecuteEvents)で確かめる:
	//   graphics A(gSrc → gDst)→ async compute C(gDst → cDst)→ graphics B(bSrc → bDst。独立)→ graphics D(cDst → pDst)。
	//   CVar 1: batch2 = {B, D} は B を先に Submit → batch1(C)を WaitGpu → D を Submit(B は C と並走できる)。
	//   CVar 0: batch2 は先頭で待ってから {B, D} を 1 回で Submit(従来)。
	// どちらも内容(pDst = 赤・bDst = 緑)は同じ。Execute を「全部先頭で待つ」に戻す退行は CVar 1 の列(Submit → WaitGpu → Submit)で落ちる。
	// 待ちを落とす退行は WaitGpu の件数で落ちる(内容は小さなコピーなのでタイミング次第で通ってしまう = 列で見る)。
	TEST_F(RenderGraphCopyTest, WaitPointSplitsSubmissionBeforeFirstDependentPass)
	{
		for (const bool waitAtDependencyOn : { true, false })
		{
			const char* const label{ waitAtDependencyOn ? "WaitAtDependency 1" : "WaitAtDependency 0" };
			const ScopedWaitAtDependencyCvar waitAtDependency{ waitAtDependencyOn ? u8"1" : u8"0" };
			const rhi::TextureHandle gSrc{ CreateSolid(kRed, u8"RgWaitPointGraphicsSrc") };
			const rhi::TextureHandle gDst{ CreateSolid(kBlue, u8"RgWaitPointGraphicsDst") };
			const rhi::TextureHandle cDst{ CreateSolid(kBlue, u8"RgWaitPointComputeDst") };
			const rhi::TextureHandle bSrc{ CreateSolid(kGreen, u8"RgWaitPointIndependentSrc") };
			const rhi::TextureHandle bDst{ CreateSolid(kBlue, u8"RgWaitPointIndependentDst") };
			const rhi::TextureHandle pDst{ CreateSolid(kBlue, u8"RgWaitPointFinalDst") };
			{
				RenderGraph graph{ Device(), Pool() };
				const auto import = [&](const char8_t* name, const rhi::TextureHandle texture,
					const rhi::PipelineAccess initial, const rhi::PipelineAccess final)
				{
					return graph.ImportTexture(name, texture, Device().GetTextureDesc(texture), initial, final);
				};
				const RGTextureHandle rgGSrc{ import(u8"GraphicsSrc", gSrc, rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				// gDst は最後にコンピュート(C の CopySrc)が使う = 最終状態はコンピュートキューで扱えるもの。
				const RGTextureHandle rgGDst{ import(u8"GraphicsDst", gDst, rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvCompute) };
				// cDst は最初にコンピュート(C の CopyDst)が使う = 初期状態はコンピュートキューで扱えるもの。最後は graphics D。
				const RGTextureHandle rgCDst{ import(u8"ComputeDst", cDst, rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvPixel) };
				const RGTextureHandle rgBSrc{ import(u8"IndependentSrc", bSrc, rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				const RGTextureHandle rgBDst{ import(u8"IndependentDst", bDst, rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				const RGTextureHandle rgPDst{ import(u8"FinalDst", pDst, rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				const rhi::TextureCopyRegion whole{ .width = kSize, .height = kSize };
				AddCopyTextureRegionPass(graph, u8"A_GraphicsCopy", rgGDst, rhi::TextureCopyRegion{}, rgGSrc, whole);
				{
					const RenderGraph::AsyncComputeScope async{ graph };
					AddCopyTextureRegionPass(graph, u8"C_AsyncCopyFromGraphics", rgCDst, rhi::TextureCopyRegion{}, rgGDst, whole);
				}
				AddCopyTextureRegionPass(graph, u8"B_IndependentCopy", rgBDst, rhi::TextureCopyRegion{}, rgBSrc, whole);
				AddCopyTextureRegionPass(graph, u8"D_CopyFromCompute", rgPDst, rhi::TextureCopyRegion{}, rgCDst, whole);
				graph.Compile();
				EXPECT_EQ(graph.ValidationErrorCount(), 0u);
				Device().WaitCpu(graph.Execute());

				// batch0 = {A}(graphics)/ batch1 = {C}(compute。先頭で batch0 を待つ)/ batch2 = {B, D}(graphics)。
				if (waitAtDependencyOn)
				{
					ExpectBatchExecuteEvents(graph, {
						ExpectSubmit(0, 0, 1),
						ExpectWaitGpu(1, 0), ExpectSubmit(1, 0, 1),
						ExpectSubmit(2, 0, 1), ExpectWaitGpu(2, 1), ExpectSubmit(2, 1, 1) }, label);
				}
				else
				{
					ExpectBatchExecuteEvents(graph, {
						ExpectSubmit(0, 0, 1),
						ExpectWaitGpu(1, 0), ExpectSubmit(1, 0, 1),
						ExpectWaitGpu(2, 1), ExpectSubmit(2, 0, 2) }, label);
				}
			}

			ExpectPixel(Readback(pDst, rhi::PipelineAccess::SrvPixel), 3, 3, kRed);
			ExpectPixel(Readback(bDst, rhi::PipelineAccess::SrvPixel), 3, 3, kGreen);
			(void)Readback(gDst, rhi::PipelineAccess::SrvCompute);
			(void)Readback(cDst, rhi::PipelineAccess::SrvPixel);
			(void)Readback(gSrc, rhi::PipelineAccess::SrvPixel);
			(void)Readback(bSrc, rhi::PipelineAccess::SrvPixel);

			Device().DestroyTexture(gSrc);
			Device().DestroyTexture(gDst);
			Device().DestroyTexture(cDst);
			Device().DestroyTexture(bSrc);
			Device().DestroyTexture(bDst);
			Device().DestroyTexture(pDst);
		}
	}

	// 先頭にグラフィックスバッチが無いグラフ(コンピュートだけ)は、グラフィックスキューの最後の提出(= 前のグラフの末尾)を先頭で待つ
	// (前のフレームがまだ読んでいる資源をコンピュートが上書きしない。RenderGraphQueueWaitPoints.md §2.1)。CreateSolid のアップロードが
	// グラフィックスキューへ提出済みなので待つ相手がある。待ちは提出列の先頭に WaitGpu(batch0 ← 外 = 0xFFFF)として現れる。
	// この待ちを落とす退行は提出列(WaitGpu が無い)で落ちる。
	TEST_F(RenderGraphCopyTest, ComputeFirstGraphWaitsForPreviousGraphicsSubmission)
	{
		const rhi::TextureHandle source{ CreateSolid(kGreen, u8"RgPreviousGraphicsSrc") };
		const rhi::TextureUploadLayout layout{ Device().GetTextureUploadLayout(source, 0) };
		const rhi::BufferHandle readback{ Device().CreateBuffer({ .sizeInBytes = layout.totalBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"RgPreviousGraphicsReadback" }) };
		{
			RenderGraph graph{ Device(), Pool() };
			const RGTextureHandle rgSource{ graph.ImportTexture(u8"Src", source, Device().GetTextureDesc(source),
				rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
			const RGBufferHandle rgReadback{ graph.ImportBuffer(u8"Readback", readback, Device().GetBufferDesc(readback),
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			{
				const RenderGraph::AsyncComputeScope async{ graph };
				AddCopyTextureToBufferRegionPass(graph, u8"AsyncReadback", rgReadback, 0, rgSource,
					rhi::TextureCopyRegion{ .width = kSize, .height = kSize });
			}
			graph.Compile();
			EXPECT_EQ(graph.ValidationErrorCount(), 0u);
			Device().WaitCpu(graph.Execute());
			ExpectBatchExecuteEvents(graph, { ExpectWaitGpu(0, 0xFFFF), ExpectSubmit(0, 0, 1) }, "compute first");
		}
		const uint8_t* mapped{ static_cast<const uint8_t*>(Device().GetMappedAddress(readback)) };
		ASSERT_NE(mapped, nullptr);
		const uint8_t* pixel{ mapped + static_cast<size_t>(3) * layout.rowPitchInBytes + 3u * 4u };
		EXPECT_EQ(pixel[1], kGreen[1]);
		Device().DestroyBuffer(readback);
		Device().DestroyTexture(source);
	}
}
