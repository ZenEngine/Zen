#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <offsetAllocator.hpp>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

// テクスチャストリーミング(Docs/Design/VideoMemoryBudget.md §8): 予約テクスチャの mip を要求に応じて 1 段ずつ
// 読み込み、要求が途絶えたら遅延後に落とし、常駐下限 mip 表(シェーダのクランプ)を常駐と一致させる。
namespace zen
{
	namespace
	{
		constexpr uint32_t kSize{ 1024 };
		constexpr uint32_t kMips{ 11 };

		/** size² RGBA8・mips 段。各 mip の全画素を (mip, 0x11, 0x22, 0xFF) で埋める(どの mip を読んだか見分ける)。 */
		[[nodiscard]] std::vector<std::byte> MakeMipChain(const uint32_t topSize = kSize, const uint32_t mips = kMips)
		{
			std::vector<std::byte> pixels{};
			uint32_t size{ topSize };
			for (uint32_t mip{ 0 }; mip < mips; ++mip)
			{
				const size_t begin{ pixels.size() };
				pixels.resize(begin + static_cast<size_t>(size) * size * 4u);
				for (size_t offset{ begin }; offset < pixels.size(); offset += 4u)
				{
					pixels[offset + 0] = static_cast<std::byte>(mip);
					pixels[offset + 1] = std::byte{ 0x11 };
					pixels[offset + 2] = std::byte{ 0x22 };
					pixels[offset + 3] = std::byte{ 0xFF };
				}
				size = size > 1 ? size / 2 : 1;
			}
			return pixels;
		}

		class TextureStreamerTest : public ::testing::Test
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
				_uploads = std::make_unique<GpuUploadManager>(*_device);
				_streamer = std::make_unique<TextureStreamer>(*_device, *_uploads);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_streamer.reset();
				_uploads->Flush();
				_device->WaitIdle();
				_uploads.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ reinterpret_cast<const char*>(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** 描画フレーム 1 回ぶん(RenderSystem::BeginRenderFrame と同じ順: device → upload 回収 → 決定 → 描画前 Flush)。 */
			void Frame()
			{
				_device->BeginFrame();
				_uploads->RetireCompleted();
				_streamer->BeginFrame();
				_uploads->Flush();
				_device->EndFrame();
			}

			[[nodiscard]] TextureStreamer::Created Create(const std::vector<std::byte>& pixels, const uint32_t size, const uint32_t mips)
			{
				return _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = size, .height = size, .mipCount = mips,
					.format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = u8"StreamerTest" });
			}

			/** 常駐下限 mip 表の srv 番目のバイトを GPU から読み戻す。 */
			[[nodiscard]] uint8_t ReadMinMip(const uint32_t srv)
			{
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = rhi::BindlessResourceCapacity,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MinMipReadback" }) };
				rhi::CommandContext* const context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->Barrier(rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::CopySrc);
				context->CopyBuffer(readback, 0, _streamer->MinMipTableBuffer(), 0, rhi::BindlessResourceCapacity);
				rhi::CommandContext* contexts[]{ context };
				(void)_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts);
				_device->WaitIdle();
				const uint8_t value{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback))[srv] };
				_device->DestroyBuffer(readback);
				return value;
			}

			/** 表の値(ストリーミング中の印つき)。 */
			[[nodiscard]] static uint8_t Streamed(const uint32_t mip) { return static_cast<uint8_t>(mip | TextureStreamer::kMinMipStreamedFlag); }

			/** mip の先頭画素の R(= mip 番号で埋めてある)を読み戻す。 */
			[[nodiscard]] uint8_t ReadMipFirstTexel(const rhi::TextureHandle texture, const uint32_t mip)
			{
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mip) };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"MipReadback" }) };
				// 予約テクスチャは COMMON 固定(同時アクセス)= レイアウト遷移なしで読める。コピーキューの書き込みは
				// ストリーマが描画キューを待たせてから常駐に数えるので、ここでは待ち不要。
				rhi::CommandContext* const context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyTextureToBuffer(readback, 0, texture, mip, 0);
				rhi::CommandContext* contexts[]{ context };
				(void)_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts);
				_device->WaitIdle();
				const uint8_t value{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback))[0] };
				_device->DestroyBuffer(readback);
				return value;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<GpuUploadManager> _uploads{};
			std::unique_ptr<TextureStreamer> _streamer{};
		};
	}

	// 作った直後は mip tail だけが常駐し、要求すると粗い側から 1 フレーム 1 段ずつ読み込まれる。表は常駐と一致する。
	TEST_F(TextureStreamerTest, StreamsInOneMipPerFrameAndKeepsTableInSync)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const TextureStreamer::Created created{ Create(pixels, kSize, kMips) };
		ASSERT_TRUE(created.texture.IsValid());
		ASSERT_TRUE(_streamer->IsStreamed(created.srvIndex));
		const TextureStreamer::TextureState initial{ _streamer->GetTextureState(created.srvIndex) };
		EXPECT_EQ(initial.mipCount, kMips);
		EXPECT_EQ(initial.firstPackedMip, 4u); // RGBA8 のタイルは 128² → mip 0..3 が個別タイル
		EXPECT_EQ(initial.residentTopMip, initial.firstPackedMip);
		Frame();
		EXPECT_EQ(ReadMinMip(created.srvIndex), Streamed(initial.firstPackedMip));
		EXPECT_EQ(ReadMipFirstTexel(created.texture, initial.firstPackedMip), initial.firstPackedMip);

		// UV 1 単位 = 1024 px(= mip 0 相当)を毎フレーム要求する。コピーキューの完了を見てから常駐に数えるので
		// 1 段に 1 フレーム以上かかるが、1 フレームで 2 段以上は進まない(粗い側から 1 段ずつ)。
		uint32_t previous{ initial.firstPackedMip };
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kSize));
			Frame();
			const uint32_t current{ _streamer->GetTextureState(created.srvIndex).residentTopMip };
			EXPECT_LE(previous - current, 1u) << "1 フレームに 2 段以上進んだ";
			previous = current;
		}
		ASSERT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(ReadMinMip(created.srvIndex), Streamed(0));
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u) << "mip 0 の内容が読み込まれていない";
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 2), 2u);
		const TextureStreamer::Stats full{ _streamer->GetStats() };
		EXPECT_EQ(full.streamedTextures, 1u);
		EXPECT_GT(full.residentBytes, 4ull * 1024 * 1024); // mip 0 だけで 4 MB
		// タイルヒープの端数(確保済みで使っていない領域)はヒープ 1 個(4 MB)未満: mip は空きの断片へ分けて置かれる。
		EXPECT_LT(full.tileHeapBytes, full.residentBytes + 4ull * 1024 * 1024);

		// 要求が途絶えると、遅延(r.Streaming.DropDelayFrames)の後に 1 フレーム 1 段ずつ落ちて mip tail へ戻る。
		// 落とした mip のタイルは GPU 完了待ちを経て解放される。
		for (int32_t frame{ 0 }; frame < 200; ++frame)
		{
			Frame();
		}
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, initial.firstPackedMip);
		EXPECT_EQ(ReadMinMip(created.srvIndex), Streamed(initial.firstPackedMip));
		const TextureStreamer::Stats dropped{ _streamer->GetStats() };
		EXPECT_EQ(dropped.pendingReleases, 0u);
		EXPECT_LT(dropped.residentBytes, full.residentBytes);

		// 常駐要求(全 mip)= 見積もりの要求が無くても後のフレームで全 mip 常駐。
		const TextureResidencyRequest request{ _streamer->RequestResidency(created.srvIndex, 0) };
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetResidencyState(request) != TextureResidencyState::Ready; ++frame)
		{
			Frame();
		}
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u);
		_streamer->ReleaseResidency(request);

		// 解放: 表は 0 に戻り、タイルは GPU 完了後に返る。
		_streamer->Release(created.texture);
		EXPECT_FALSE(_streamer->IsStreamed(created.srvIndex));
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
		EXPECT_EQ(ReadMinMip(created.srvIndex), 0u);
		const TextureStreamer::Stats released{ _streamer->GetStats() };
		EXPECT_EQ(released.streamedTextures, 0u);
		EXPECT_EQ(released.residentBytes, 0u);
		EXPECT_EQ(released.pendingReleases, 0u);
	}

	namespace
	{
		/**
		* テスト用の mip 取り出し口: 要求から readyAfterCalls 回目の呼び出しで「読み終わった」ことにする。
		* failMip の mip は読めない(Failed)。
		*/
		class FakeMipSource final : public ITextureMipSource
		{
		public:
			explicit FakeMipSource(const std::vector<std::byte>& chain, const uint32_t readyAfterCalls, const uint32_t failMip = 0xFFFFFFFFu,
				const uint32_t size0 = kSize)
				: _chain{ chain }, _readyAfterCalls{ readyAfterCalls }, _failMip{ failMip }, _size0{ size0 } {}

			MipAcquireResult TryAcquireMip(const uint32_t mip, Span<const std::byte>& outData) override
			{
				++requests;
				if (mip == _failMip)
				{
					return MipAcquireResult::Failed;
				}
				if (++_calls[mip] < _readyAfterCalls)
				{
					return MipAcquireResult::Pending; // 読み込み中
				}
				size_t offset{ 0 };
				uint32_t size{ _size0 };
				for (uint32_t index{ 0 }; index < mip; ++index)
				{
					offset += static_cast<size_t>(size) * size * 4u;
					size = size > 1u ? size / 2u : 1u;
				}
				outData = Span<const std::byte>{ _chain.data() + offset, static_cast<size_t>(size) * size * 4u };
				++acquired;
				return MipAcquireResult::Ready;
			}
			void ReleaseMip(uint32_t) override { ++released; }

			uint32_t requests{ 0 };
			uint32_t acquired{ 0 };
			uint32_t released{ 0 };

		private:
			const std::vector<std::byte>& _chain;
			uint32_t _readyAfterCalls{ 1 };
			uint32_t _failMip{ 0xFFFFFFFFu };
			uint32_t _size0{ kSize };
			uint32_t _calls[kMips]{};
		};
	}

	// mip の取り出し口がある = CPU には mip tail だけを持ち、細かい mip は取り出し口が読み終わってから転送する。
	// 取り出したデータはコピーを積んだら返す。
	TEST_F(TextureStreamerTest, UsesMipSourceAndWaitsUntilReadCompletes)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 3) };
		const TextureStreamer::Created created{ _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize,
			.height = kSize, .mipCount = kMips, .format = rhi::TextureFormat::R8G8B8A8_Unorm,
			.pixels = pixels, .debugName = u8"StreamerSourceTest", .mipSource = source }) };
		ASSERT_TRUE(created.texture.IsValid());
		Frame();
		EXPECT_EQ(source->requests, 0u) << "要求が無いのに読んだ";

		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kSize));
			Frame();
		}
		ASSERT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u) << "取り出し口の mip 0 が転送されていない";
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 1), 1u);
		EXPECT_EQ(source->acquired, 4u); // mip 3, 2, 1, 0(mip tail は CPU から)
		EXPECT_EQ(source->released, source->acquired) << "取り出したデータを返していない";
		EXPECT_GT(source->requests, source->acquired) << "読み込み中(false)を待たずに進んだ";
		_streamer->Release(created.texture);
	}

	namespace
	{
		/** CVar を一時的に変える(テスト終了で戻す)。 */
		class ScopedConsole final
		{
		public:
			ScopedConsole(const char8_t* set, const char8_t* restore) : _restore{ restore }
			{
				(void)ConsoleRegistry::Get().Execute(StringView{ set });
			}
			~ScopedConsole() { (void)ConsoleRegistry::Get().Execute(StringView{ _restore }); }
		private:
			const char8_t* _restore{ nullptr };
		};
	}

	// 落とした直後の再要求(レビュー P1): 追い出し待ち(表は上げ済み・アンマップ前)の mip は、そのタイルのまま戻す。
	// 新しいタイルへ再マップしない = 古い表で読みうる実行中の描画とマップの差し替えが競合しない。
	TEST_F(TextureStreamerTest, ReRequestRightAfterDropRestoresPendingTilesWithoutRemap)
	{
		const ScopedConsole dropNow{ u8"r.Streaming.DropDelayFrames 0", u8"r.Streaming.DropDelayFrames 90" };
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const TextureStreamer::Created created{ Create(pixels, kSize, kMips) };
		ASSERT_TRUE(created.texture.IsValid());
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kSize));
			Frame();
		}
		ASSERT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		const TextureStreamer::Stats full{ _streamer->GetStats() };

		// 1 フレーム要求しない → mip 0 が落ちる(表は上がり、タイルは追い出し待ち)。
		Frame();
		ASSERT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 1u);
		EXPECT_EQ(_streamer->GetStats().pendingReleases, 1u);
		EXPECT_EQ(ReadMinMip(created.srvIndex), Streamed(1));

		// すぐに再要求 → 同じフレームで戻る(転送なし・新しいタイルなし・追い出し待ちは消える)。
		_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kSize));
		Frame();
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		const TextureStreamer::Stats restored{ _streamer->GetStats() };
		EXPECT_EQ(restored.pendingReleases, 0u);
		EXPECT_EQ(restored.mipsStreamedInLastFrame, 0u) << "追い出し待ちを戻さずに再転送した";
		EXPECT_EQ(restored.residentBytes, full.residentBytes);
		EXPECT_EQ(restored.tileHeapBytes, full.tileHeapBytes) << "新しいタイルを確保した(= 再マップした)";
		EXPECT_EQ(ReadMinMip(created.srvIndex), Streamed(0));
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u) << "戻したタイルの中身が壊れている";
		_streamer->Release(created.texture);
	}

	namespace
	{
		[[nodiscard]] TextureStreamer::Created CreateWithSource(TextureStreamer& streamer, const std::vector<std::byte>& pixels,
			const std::shared_ptr<ITextureMipSource>& source, const uint32_t firstMip, const char8_t* name)
		{
			size_t skipped{ 0 };
			uint32_t size{ kSize };
			for (uint32_t mip{ 0 }; mip < firstMip; ++mip)
			{
				skipped += static_cast<size_t>(size) * size * 4u;
				size /= 2u;
			}
			return streamer.TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize, .mipCount = kMips,
				.format = rhi::TextureFormat::R8G8B8A8_Unorm,
				.pixels = Span<const std::byte>{ pixels.data() + skipped, pixels.size() - skipped },
				.firstMip = firstMip, .debugName = name, .mipSource = source });
		}

		/** mip 0..3(個別タイル)のタイルのバイト数(1024² RGBA8: 4 MB + 1 MB + 256 KB + 64 KB)。 */
		constexpr uint64_t kFullRequestBytes{ (4096ull + 1024ull + 256ull + 64ull) * 1024ull };
	}

	// 常駐要求(再設計 段階 2): 非同期(出した直後は Pending)、揃ったフレームで Ready、変化は 1 回だけ届く。
	// 受け入れた要求の mip は、予算超過(プールを後から絞った)でも見積もりの要求が無くても落とさない。
	// 要求を返すと通常の管理へ戻り、予算超過なら落ちる。同期の読み込みはしない。
	TEST_F(TextureStreamerTest, ResidencyRequestIsAsyncAndProtectedWhileHeld)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 2) };
		const TextureStreamer::Created created{ CreateWithSource(*_streamer, pixels, source, 1, u8"StreamerRequestTest") };
		ASSERT_TRUE(created.texture.IsValid());

		const TextureResidencyRequest request{ _streamer->RequestResidency(created.srvIndex, 0) };
		ASSERT_TRUE(request.IsValid());
		EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Pending) << "非同期のはずが即座に揃った";
		EXPECT_EQ(_streamer->GetStats().committedBytes, kFullRequestBytes) << "受け入れた要求が守るタイルを数えていない";
		uint32_t changes{ 0 };
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetResidencyState(request) == TextureResidencyState::Pending; ++frame)
		{
			Frame();
			changes += static_cast<uint32_t>(_streamer->TakeResidencyChanges().size());
		}
		ASSERT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Ready);
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u);

		// 予算を後から絞る(予算超過の状態)+ 見積もりの要求なし: 受け入れ済みの要求の mip は落とさない。
		{
			const ScopedConsole tinyPool{ u8"r.Streaming.PoolSizeMB 0.01", u8"r.Streaming.PoolSizeMB 0" };
			const ScopedConsole dropNow{ u8"r.Streaming.DropDelayFrames 0", u8"r.Streaming.DropDelayFrames 90" };
			for (int32_t frame{ 0 }; frame < 8; ++frame)
			{
				Frame();
				changes += static_cast<uint32_t>(_streamer->TakeResidencyChanges().size());
			}
			EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u) << "受け入れ済みの要求の mip を落とした";
			EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Ready);

			// 返すと通常の管理へ戻る = 予算超過なので落ちていく。
			_streamer->ReleaseResidency(request);
			EXPECT_EQ(_streamer->GetStats().committedBytes, 0u);
			for (int32_t frame{ 0 }; frame < 8; ++frame)
			{
				Frame();
			}
			EXPECT_GT(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u) << "返した後も落ちない";
		}
		EXPECT_EQ(changes, 1u) << "状態変化の通知は Pending → Ready の 1 回";
		EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Failed) << "返した要求は無効";
		_streamer->Release(created.texture);
	}

	// 受け入れ判定(再設計 段階 2): 予算に入らない要求は即座に明示的に失敗し(OverBudget)、受け入れ済みの要求は
	// 押しのけない。入る範囲の要求(粗い mip まで)は受け入れる。ストリーミング対象外は即座に Ready。
	TEST_F(TextureStreamerTest, ResidencyRequestOverBudgetFailsExplicitlyWithoutEvictingAccepted)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const TextureStreamer::Created first{ Create(pixels, kSize, kMips) };
		const TextureStreamer::Created second{ Create(pixels, kSize, kMips) };
		ASSERT_TRUE(first.texture.IsValid() && second.texture.IsValid());
		// 予算 = mip tail 2 枚 + 全 mip 1 枚ぶんと少し(全 mip 2 枚は入らない)。
		const uint64_t tailBytes{ _streamer->GetStats().residentBytes };
		const double poolMB{ static_cast<double>(tailBytes + kFullRequestBytes + 512ull * 1024ull) / (1024.0 * 1024.0) };
		const std::string command{ "r.Streaming.PoolSizeMB " + std::to_string(poolMB) };
		const ScopedConsole pool{ reinterpret_cast<const char8_t*>(command.c_str()), u8"r.Streaming.PoolSizeMB 0" };

		const TextureResidencyRequest accepted{ _streamer->RequestResidency(first.srvIndex, 0) };
		EXPECT_EQ(_streamer->GetResidencyState(accepted), TextureResidencyState::Pending);
		const TextureResidencyRequest rejected{ _streamer->RequestResidency(second.srvIndex, 0) };
		EXPECT_EQ(_streamer->GetResidencyState(rejected), TextureResidencyState::Failed);
		EXPECT_EQ(_streamer->GetResidencyFailure(rejected), TextureResidencyFailure::OverBudget);
		EXPECT_EQ(_streamer->GetResidencyState(accepted), TextureResidencyState::Pending) << "後から来た要求が受け入れ済みを押しのけた";
		// 粗い mip(mip 2 = 256 KB)までなら残りの予算に入る。
		const TextureResidencyRequest coarse{ _streamer->RequestResidency(second.srvIndex, 2) };
		EXPECT_EQ(_streamer->GetResidencyState(coarse), TextureResidencyState::Pending);

		for (int32_t frame{ 0 }; frame < 64 && (_streamer->GetResidencyState(accepted) != TextureResidencyState::Ready
			|| _streamer->GetResidencyState(coarse) != TextureResidencyState::Ready); ++frame)
		{
			Frame();
		}
		EXPECT_EQ(_streamer->GetResidencyState(accepted), TextureResidencyState::Ready);
		EXPECT_EQ(_streamer->GetResidencyState(coarse), TextureResidencyState::Ready);
		EXPECT_EQ(_streamer->GetTextureState(first.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(_streamer->GetTextureState(second.srvIndex).residentTopMip, 2u);

		// ストリーミング対象外(通常テクスチャ)は即座に Ready、無効な SRV は失敗。
		const TextureResidencyRequest plain{ _streamer->RequestResidency(12345u, 0) };
		EXPECT_EQ(_streamer->GetResidencyState(plain), TextureResidencyState::Ready);
		const TextureResidencyRequest invalid{ _streamer->RequestResidency(rhi::InvalidBindlessIndex, 0) };
		EXPECT_EQ(_streamer->GetResidencyFailure(invalid), TextureResidencyFailure::InvalidTexture);

		for (const TextureResidencyRequest request : { accepted, rejected, coarse, plain, invalid })
		{
			_streamer->ReleaseResidency(request);
		}
		EXPECT_EQ(_streamer->GetStats().residencyRequests, 0u);
		_streamer->Release(first.texture);
		_streamer->Release(second.texture);
	}

	// 読み出しの失敗(再設計 段階 2): 揃わないと分かった要求は明示的に失敗(ReadFailed)し、変化が届く。
	// テクスチャは読めた mip までで使い続けられる。揃う前にテクスチャが破棄された要求も失敗(TextureReleased)。
	TEST_F(TextureStreamerTest, ResidencyRequestFailsExplicitlyOnReadErrorAndRelease)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 1, /*failMip*/ 1) };
		const TextureStreamer::Created created{ CreateWithSource(*_streamer, pixels, source, 1, u8"StreamerReadFailTest") };
		ASSERT_TRUE(created.texture.IsValid());
		const TextureResidencyRequest request{ _streamer->RequestResidency(created.srvIndex, 0) };
		std::vector<TextureResidencyRequest> changes{};
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetResidencyState(request) == TextureResidencyState::Pending; ++frame)
		{
			Frame();
			for (const TextureResidencyRequest changed : _streamer->TakeResidencyChanges())
			{
				changes.push_back(changed);
			}
		}
		EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Failed);
		EXPECT_EQ(_streamer->GetResidencyFailure(request), TextureResidencyFailure::ReadFailed);
		ASSERT_EQ(changes.size(), 1u);
		EXPECT_EQ(changes[0], request);
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 2u) << "読めた mip までは使える";
		EXPECT_EQ(_streamer->GetStats().committedBytes, 0u) << "失敗した要求がタイルを守り続けている";
		// 読めないと分かった mip の要求は受け入れ時に失敗する。
		const TextureResidencyRequest again{ _streamer->RequestResidency(created.srvIndex, 0) };
		EXPECT_EQ(_streamer->GetResidencyFailure(again), TextureResidencyFailure::ReadFailed);
		_streamer->ReleaseResidency(request);
		_streamer->ReleaseResidency(again);

		// 揃う前の破棄。
		const std::shared_ptr<FakeMipSource> slow{ std::make_shared<FakeMipSource>(pixels, 1000) };
		const TextureStreamer::Created other{ CreateWithSource(*_streamer, pixels, slow, 1, u8"StreamerReleaseTest") };
		const TextureResidencyRequest pending{ _streamer->RequestResidency(other.srvIndex, 0) };
		EXPECT_EQ(_streamer->GetResidencyState(pending), TextureResidencyState::Pending);
		(void)_streamer->TakeResidencyChanges();
		_streamer->Release(other.texture);
		EXPECT_EQ(_streamer->GetResidencyFailure(pending), TextureResidencyFailure::TextureReleased);
		EXPECT_EQ(_streamer->TakeResidencyChanges().size(), 1u);
		_streamer->ReleaseResidency(pending);
		_streamer->Release(created.texture);
	}

	// 既定テクスチャ(マテリアルのテクスチャ欄の代わり。MaterialDefaultTextures.md): 構築時に 3 枚とも作られ、SRV は有効で別々。
	// 一度も描かずに破棄しても転送要求が残らない(残ると GpuUploadManager の破棄で Expects 失敗 = このテストが落ちる)。
	TEST_F(TextureStreamerTest, DefaultTexturesExistAndDestroyWithoutDrawing)
	{
		GpuUploadManager uploads{ *_device };
		{
			RenderTextureSystem textures{ *_device, uploads };
			const uint32_t gray{ textures.GetDefaultTextureSrv(RenderTextureSystem::DefaultTexture::Gray) };
			const uint32_t normal{ textures.GetDefaultTextureSrv(RenderTextureSystem::DefaultTexture::FlatNormal) };
			const uint32_t magenta{ textures.GetDefaultTextureSrv(RenderTextureSystem::DefaultTexture::Magenta) };
			EXPECT_NE(gray, rhi::InvalidBindlessIndex);
			EXPECT_NE(normal, rhi::InvalidBindlessIndex);
			EXPECT_NE(magenta, rhi::InvalidBindlessIndex);
			EXPECT_NE(gray, normal);
			EXPECT_NE(gray, magenta);
			EXPECT_NE(normal, magenta);
		}
	}

	// 結線層の流れ(RenderTextureSystem): Resolve は SRV をすぐ返し、全 mip が要る利用は AttachResidency で要求を結び付けて
	// 状態が Ready になるまで使わない。変化は CollectResidencyChangesSince で届く。Invalidate で要求も返る。
	TEST_F(TextureStreamerTest, AttachedResidencyReportsChangeAndIsReleasedWithTexture)
	{
		RenderTextureSystem textures{ *_device, *_uploads };
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const size_t mip0Bytes{ static_cast<size_t>(kSize) * kSize * 4u };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 2) };
		RenderTextureSystem::Desc desc{};
		desc.width = kSize;
		desc.height = kSize;
		desc.mipCount = kMips;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.pixels = Span<const std::byte>{ pixels.data() + mip0Bytes, pixels.size() - mip0Bytes };
		desc.firstMip = 1;
		desc.mipSource = source;
		const RenderAssetKey key{ Guid{ 0x77, 0x88 }, 1 };

		const uint32_t srv{ textures.Resolve(key, desc) };
		ASSERT_NE(srv, rhi::InvalidBindlessIndex);
		const TextureResidencyRequest request{ textures.AttachResidency(srv, 0) };
		EXPECT_EQ(textures.GetResidencyState(request), TextureResidencyState::Pending);
		EXPECT_EQ(textures.AttachResidency(srv, 0), request) << "同じ要求を二重に出した";
		EXPECT_EQ(textures.AttachResidency(srv, 3), request) << "粗い要求は既存で足りる";

		for (int32_t frame{ 0 }; frame < 64 && textures.GetResidencyState(request) != TextureResidencyState::Ready; ++frame)
		{
			_device->BeginFrame();
			_uploads->RetireCompleted();
			textures.BeginFrame();
			_uploads->Flush();
			_device->EndFrame();
		}
		ASSERT_EQ(textures.GetResidencyState(request), TextureResidencyState::Ready);
		std::vector<Guid> ids{};
		const uint64_t sequence{ textures.CollectResidencyChangesSince(0, ids) };
		ASSERT_EQ(ids.size(), 1u);
		EXPECT_EQ(ids[0], key.id);
		std::vector<Guid> none{};
		EXPECT_EQ(textures.CollectResidencyChangesSince(sequence, none), sequence);
		EXPECT_TRUE(none.empty());

		textures.Invalidate(key.id);
		EXPECT_EQ(textures.GetStreamer().GetStats().residencyRequests, 0u) << "テクスチャの retire で要求が返っていない";
		textures.DrainRetired();
		_device->WaitIdle();
	}

	// 初期常駐はタイリングが決める(再設計 段階 3): ピクセルを持たない資産は mip tail を取り出し口から非同期に読み、
	// 書き終えたフレームで表示できる(それまで SRV を使わせない)。表示の変化は 1 回届く。要求は表示できてから揃う。
	TEST_F(TextureStreamerTest, TailIsLoadedAsyncBeforeDisplay)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 3) };
		const TextureStreamer::Created created{ CreateWithSource(*_streamer, pixels, source, kMips, u8"StreamerTailTest") };
		ASSERT_TRUE(created.texture.IsValid());
		EXPECT_FALSE(_streamer->IsDisplayable(created.srvIndex)) << "mip tail を書く前に表示できる扱い";
		EXPECT_EQ(_streamer->GetStats().pendingTails, 1u);
		const TextureResidencyRequest request{ _streamer->RequestResidency(created.srvIndex, 2) };
		EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Pending);

		uint32_t displayChanges{ 0 };
		for (int32_t frame{ 0 }; frame < 64 && !_streamer->IsDisplayable(created.srvIndex); ++frame)
		{
			Frame();
			displayChanges += static_cast<uint32_t>(_streamer->TakeDisplayChanges().size());
		}
		ASSERT_TRUE(_streamer->IsDisplayable(created.srvIndex));
		const uint32_t firstPacked{ _streamer->GetTextureState(created.srvIndex).firstPackedMip };
		EXPECT_EQ(ReadMipFirstTexel(created.texture, firstPacked), firstPacked) << "mip tail の中身が書かれていない";
		EXPECT_EQ(ReadMipFirstTexel(created.texture, kMips - 1), kMips - 1);
		EXPECT_EQ(_streamer->GetStats().pendingTails, 0u);
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetResidencyState(request) != TextureResidencyState::Ready; ++frame)
		{
			Frame();
			displayChanges += static_cast<uint32_t>(_streamer->TakeDisplayChanges().size());
		}
		EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Ready);
		EXPECT_EQ(displayChanges, 1u);
		_streamer->ReleaseResidency(request);
		_streamer->Release(created.texture);
	}

	// mip tail を読めない(再設計 段階 3): 表示できないことが確定し(HasFailed)、変化が届き、要求は明示的に失敗する。
	TEST_F(TextureStreamerTest, TailReadFailureIsExplicit)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 1, /*failMip*/ kMips - 1) };
		const TextureStreamer::Created created{ CreateWithSource(*_streamer, pixels, source, kMips, u8"StreamerTailFailTest") };
		ASSERT_TRUE(created.texture.IsValid());
		const TextureResidencyRequest request{ _streamer->RequestResidency(created.srvIndex, 0) };
		Frame();
		Frame();
		EXPECT_TRUE(_streamer->HasFailed(created.srvIndex));
		EXPECT_FALSE(_streamer->IsDisplayable(created.srvIndex));
		EXPECT_EQ(_streamer->TakeDisplayChanges().size(), 1u);
		EXPECT_EQ(_streamer->GetResidencyFailure(request), TextureResidencyFailure::ReadFailed);
		EXPECT_EQ(_streamer->GetStats().pendingTails, 0u);
		_streamer->ReleaseResidency(request);
		_streamer->Release(created.texture);
	}

	// 結線層(再設計 段階 3): Resolve は表示できるまで Invalid(= 代替)を返し、同期で読まない。ストリーミング対象外
	// (1 タイルに収まる小ささ)も全 mip を非同期に読んでから作る。表示できたことは CollectResidencyChangesSince で届く。
	TEST_F(TextureStreamerTest, ResolveReturnsInvalidUntilDisplayableForBothPaths)
	{
		RenderTextureSystem textures{ *_device, *_uploads };
		const std::vector<std::byte> largePixels{ MakeMipChain() };
		std::vector<std::byte> smallPixels{};
		for (uint32_t size{ 64 }, mip{ 0 }; mip < 7; size = size > 1u ? size / 2u : 1u, ++mip)
		{
			smallPixels.resize(smallPixels.size() + static_cast<size_t>(size) * size * 4u, static_cast<std::byte>(mip));
		}
		const auto makeDesc = [](const uint32_t size, const uint32_t mips, const std::shared_ptr<ITextureMipSource>& source)
			{
				RenderTextureSystem::Desc desc{};
				desc.width = size;
				desc.height = size;
				desc.mipCount = mips;
				desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
				desc.firstMip = mips; // ピクセル無し(メタデータだけの資産)
				desc.mipSource = source;
				return desc;
			};
		const RenderTextureSystem::Desc largeDesc{ makeDesc(kSize, kMips, std::make_shared<FakeMipSource>(largePixels, 2)) };
		const RenderTextureSystem::Desc smallDesc{ makeDesc(64, 7, std::make_shared<FakeMipSource>(smallPixels, 2, 0xFFFFFFFFu, 64)) };
		const RenderAssetKey largeKey{ Guid{ 0x101, 0x1 }, 1 };
		const RenderAssetKey smallKey{ Guid{ 0x202, 0x2 }, 1 };

		EXPECT_EQ(textures.Resolve(largeKey, largeDesc), rhi::InvalidBindlessIndex) << "mip tail を書く前に SRV を渡した";
		EXPECT_EQ(textures.Resolve(smallKey, smallDesc), rhi::InvalidBindlessIndex) << "同期で読んで作った";
		EXPECT_EQ(textures.PendingTextureCount(), 2u);

		uint32_t largeSrv{ rhi::InvalidBindlessIndex };
		uint32_t smallSrv{ rhi::InvalidBindlessIndex };
		for (int32_t frame{ 0 }; frame < 64 && (largeSrv == rhi::InvalidBindlessIndex || smallSrv == rhi::InvalidBindlessIndex); ++frame)
		{
			_device->BeginFrame();
			_uploads->RetireCompleted();
			textures.BeginFrame();
			_uploads->Flush();
			_device->EndFrame();
			largeSrv = textures.Resolve(largeKey, largeDesc);
			smallSrv = textures.Resolve(smallKey, smallDesc);
		}
		ASSERT_NE(largeSrv, rhi::InvalidBindlessIndex);
		ASSERT_NE(smallSrv, rhi::InvalidBindlessIndex);
		EXPECT_TRUE(textures.GetStreamer().IsStreamed(largeSrv));
		EXPECT_FALSE(textures.GetStreamer().IsStreamed(smallSrv)) << "1 タイルに収まるテクスチャは通常テクスチャ";
		EXPECT_EQ(textures.PendingTextureCount(), 0u);
		std::vector<Guid> ids{};
		(void)textures.CollectResidencyChangesSince(0, ids);
		EXPECT_NE(std::find(ids.begin(), ids.end(), largeKey.id), ids.end());
		EXPECT_NE(std::find(ids.begin(), ids.end(), smallKey.id), ids.end());
		_device->WaitIdle();
	}

	// ストリーミング無効 = 全 mip を求めるポリシー(再設計 段階 5): 別の経路にせず、同じ予約テクスチャ・非同期の読み込みで
	// 要求なしに全 mip を読み、予算超過でも落とさない。切り替えは既存のテクスチャへ即座に効く(戻すと通常の管理)。
	TEST_F(TextureStreamerTest, StreamingDisabledIsAllMipsPolicyOnTheSamePath)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const std::shared_ptr<FakeMipSource> source{ std::make_shared<FakeMipSource>(pixels, 2) };
		TextureStreamer::Created created{};
		{
			const ScopedConsole disabled{ u8"r.Streaming.Enabled 0", u8"r.Streaming.Enabled 1" };
			const ScopedConsole tinyPool{ u8"r.Streaming.PoolSizeMB 0.01", u8"r.Streaming.PoolSizeMB 0" }; // 予算超過でも落とさない
			created = CreateWithSource(*_streamer, pixels, source, kMips, u8"StreamerPolicyTest");
			ASSERT_TRUE(created.texture.IsValid()) << "無効でも同じ経路(予約テクスチャ)で作る";
			for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
			{
				Frame(); // 見積もりの要求も常駐要求も出さない
			}
			EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u) << "全 mip を読んでいない";
			EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u);
			Frame();
			EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u) << "予算超過で落とした";
		}
		// 有効へ戻す = 通常の管理(要求が無いので落ちていく)。
		const ScopedConsole dropNow{ u8"r.Streaming.DropDelayFrames 0", u8"r.Streaming.DropDelayFrames 90" };
		for (int32_t frame{ 0 }; frame < 8; ++frame)
		{
			Frame();
		}
		EXPECT_GT(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		_streamer->Release(created.texture);
	}

	// ゲート(再設計 段階 5): 要求の束が揃うまで Waiting、揃えば Ready、失敗が混ざれば Degraded、上限を過ぎれば TimedOut。
	// 描画は止めない(待つかは呼び出し側)。Release で束の要求を返す。
	TEST_F(TextureStreamerTest, ResidencyGateWaitsForBundleWithoutBlocking)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const TextureStreamer::Created first{ Create(pixels, kSize, kMips) };
		const TextureStreamer::Created second{ Create(pixels, kSize, kMips) };
		TextureResidencyGate gate{ { _streamer->RequestResidency(first.srvIndex, 0), _streamer->RequestResidency(second.srvIndex, 1) }, 64 };
		EXPECT_EQ(gate.Poll(*_streamer), TextureResidencyGate::State::Waiting);
		TextureResidencyGate::State state{ TextureResidencyGate::State::Waiting };
		for (int32_t frame{ 0 }; frame < 64 && state == TextureResidencyGate::State::Waiting; ++frame)
		{
			Frame();
			state = gate.Poll(*_streamer);
		}
		EXPECT_EQ(state, TextureResidencyGate::State::Ready);
		const TextureResidencySummary summary{ _streamer->SummarizeResidency(gate.Requests()) };
		EXPECT_EQ(summary.ready, 2u);
		gate.Release(*_streamer);
		EXPECT_EQ(_streamer->GetStats().residencyRequests, 0u);

		// 失敗が混ざる(無効な SRV)= Degraded。揃わない(読み込みが終わらない)まま上限を過ぎる = TimedOut。
		TextureResidencyGate degraded{ { _streamer->RequestResidency(rhi::InvalidBindlessIndex, 0) }, 4 };
		EXPECT_EQ(degraded.Poll(*_streamer), TextureResidencyGate::State::Degraded);
		degraded.Release(*_streamer);
		const std::shared_ptr<FakeMipSource> slow{ std::make_shared<FakeMipSource>(pixels, 100000) };
		const TextureStreamer::Created stuck{ CreateWithSource(*_streamer, pixels, slow, 1, u8"StreamerGateTimeoutTest") };
		TextureResidencyGate timeout{ { _streamer->RequestResidency(stuck.srvIndex, 0) }, 2 };
		TextureResidencyGate::State last{ TextureResidencyGate::State::Waiting };
		for (int32_t frame{ 0 }; frame < 4; ++frame)
		{
			Frame();
			last = timeout.Poll(*_streamer);
		}
		EXPECT_EQ(last, TextureResidencyGate::State::TimedOut);
		timeout.Release(*_streamer);
		_streamer->Release(first.texture);
		_streamer->Release(second.texture);
		_streamer->Release(stuck.texture);
	}

	// 再ロード(再設計 段階 5): 旧世代は置き換え予定になり、新しい世代が表示できるまで代わりに返される(provisional)。
	// 表示できたら新しい世代を返し、猶予の後に旧世代を退役させる。新しい世代が読めなければ旧世代を使い続ける。
	TEST_F(TextureStreamerTest, ReloadKeepsOldGenerationUntilNewIsDisplayable)
	{
		RenderTextureSystem textures{ *_device, *_uploads };
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const auto frame = [&]()
			{
				_device->BeginFrame();
				_uploads->RetireCompleted();
				textures.BeginFrame();
				_uploads->Flush();
				_device->EndFrame();
			};
		RenderTextureSystem::Desc full{};
		full.width = kSize;
		full.height = kSize;
		full.mipCount = kMips;
		full.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		full.pixels = pixels; // 全 mip(作成時に mip tail を書く = すぐ表示できる)
		const Guid id{ 0x303, 0x3 };
		const RenderAssetKey generation1{ id, 1 };
		const uint32_t oldSrv{ textures.Resolve(generation1, full) };
		ASSERT_NE(oldSrv, rhi::InvalidBindlessIndex);

		textures.Supersede(id);
		RenderTextureSystem::Desc metadataOnly{ full };
		metadataOnly.pixels = {};
		metadataOnly.firstMip = kMips;
		metadataOnly.mipSource = std::make_shared<FakeMipSource>(pixels, 3);
		const RenderAssetKey generation2{ id, 2 };
		bool provisional{ false };
		EXPECT_EQ(textures.ResolveWithFallback(generation2, metadataOnly, provisional), oldSrv) << "表示できるまで旧世代で描かない";
		EXPECT_TRUE(provisional);

		uint32_t newSrv{ rhi::InvalidBindlessIndex };
		for (int32_t index{ 0 }; index < 64 && newSrv == rhi::InvalidBindlessIndex; ++index)
		{
			frame();
			const uint32_t srv{ textures.ResolveWithFallback(generation2, metadataOnly, provisional) };
			if (!provisional)
			{
				newSrv = srv;
			}
			else
			{
				EXPECT_EQ(srv, oldSrv);
			}
		}
		ASSERT_NE(newSrv, rhi::InvalidBindlessIndex);
		EXPECT_NE(newSrv, oldSrv);
		std::vector<Guid> ids{};
		(void)textures.CollectResidencyChangesSince(0, ids);
		EXPECT_NE(std::find(ids.begin(), ids.end(), id), ids.end()) << "表示できた通知が無い(結線層が引き直せない)";
		EXPECT_EQ(textures.FindRegisteredSrv(generation1), oldSrv) << "引き直しの猶予を置かずに退役させた";
		for (int32_t index{ 0 }; index < 8; ++index)
		{
			frame();
		}
		EXPECT_EQ(textures.FindRegisteredSrv(generation1), rhi::InvalidBindlessIndex) << "旧世代が退役しない";

		// 新しい世代が読めない: 旧世代(今は世代 2)を使い続ける。
		textures.Supersede(id);
		RenderTextureSystem::Desc broken{ metadataOnly };
		broken.mipSource = std::make_shared<FakeMipSource>(pixels, 1, /*failMip*/ kMips - 1);
		const RenderAssetKey generation3{ id, 3 };
		for (int32_t index{ 0 }; index < 8; ++index)
		{
			(void)textures.ResolveWithFallback(generation3, broken, provisional);
			frame();
		}
		EXPECT_EQ(textures.ResolveWithFallback(generation3, broken, provisional), newSrv);
		EXPECT_TRUE(provisional);
		EXPECT_EQ(textures.FindRegisteredSrv(generation2), newSrv) << "新しい世代が失敗したのに旧世代を退役させた";
		textures.DrainRetired();
		_device->WaitIdle();
	}

	// 旧世代の組の保持: 結線が旧世代を保持している間(新しい材質の結線がまだ完全でない等)は、後継が使えても退役しない。
	// 旧世代に全 mip の常駐要求が結び付いていたなら、後継の同じ要求が Ready になるまで退役しない(全 mip が要る利用は
	// 後継が揃うまで旧世代を使う)。
	TEST_F(TextureStreamerTest, SupersededGenerationWaitsForHoldsAndSuccessorResidency)
	{
		RenderTextureSystem textures{ *_device, *_uploads };
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const auto frame = [&]()
			{
				_device->BeginFrame();
				_uploads->RetireCompleted();
				textures.BeginFrame();
				_uploads->Flush();
				_device->EndFrame();
			};
		RenderTextureSystem::Desc full{};
		full.width = kSize;
		full.height = kSize;
		full.mipCount = kMips;
		full.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		full.pixels = pixels;
		const Guid id{ 0x404, 0x4 };
		const RenderAssetKey generation1{ id, 1 };
		const uint32_t oldSrv{ textures.Resolve(generation1, full) };
		ASSERT_NE(oldSrv, rhi::InvalidBindlessIndex);
		const TextureResidencyRequest oldRequest{ textures.AttachResidency(oldSrv, 0) }; // 全 mip が要る利用がいた
		for (int32_t index{ 0 }; index < 64 && textures.GetResidencyState(oldRequest) != TextureResidencyState::Ready; ++index)
		{
			frame();
		}
		textures.AddGenerationHold(generation1); // 旧い材質の結線が旧世代を焼き込んで持っている

		textures.Supersede(id);
		const RenderAssetKey generation2{ id, 2 };
		const uint32_t newSrv{ textures.Resolve(generation2, full) }; // すぐ表示できる後継
		ASSERT_NE(newSrv, rhi::InvalidBindlessIndex);
		for (int32_t index{ 0 }; index < 16; ++index)
		{
			frame();
		}
		EXPECT_EQ(textures.FindRegisteredSrv(generation1), oldSrv) << "保持されている旧世代を退役させた";

		textures.RemoveGenerationHold(generation1);
		for (int32_t index{ 0 }; index < 16; ++index)
		{
			frame();
		}
		EXPECT_EQ(textures.FindRegisteredSrv(generation1), oldSrv) << "後継の全 mip が揃う前に(全 mip が要る利用の)旧世代を退役させた";

		const TextureResidencyRequest newRequest{ textures.AttachResidency(newSrv, 0) };
		for (int32_t index{ 0 }; index < 64 && textures.FindRegisteredSrv(generation1) != rhi::InvalidBindlessIndex; ++index)
		{
			frame();
		}
		EXPECT_EQ(textures.GetResidencyState(newRequest), TextureResidencyState::Ready);
		EXPECT_EQ(textures.FindRegisteredSrv(generation1), rhi::InvalidBindlessIndex) << "後継が使えて保持も無いのに退役しない";
		textures.DrainRetired();
		_device->WaitIdle();
	}

	// 全 mip が mip tail に収まる小さいテクスチャ(出し入れする余地が無い)は対象外 = 通常テクスチャで作らせる。
	TEST_F(TextureStreamerTest, SmallTextureIsNotStreamed)
	{
		std::vector<std::byte> pixels{};
		for (uint32_t size{ 64 }; size >= 1; size /= 2)
		{
			pixels.resize(pixels.size() + static_cast<size_t>(size) * size * 4, std::byte{ 0 });
		}
		const TextureStreamer::Created created{ Create(pixels, 64, 7) };
		EXPECT_FALSE(created.texture.IsValid());
		EXPECT_EQ(_streamer->GetStats().streamedTextures, 0u);
	}

	// 新しいタイルヒープは、その大きさの要求を必ず 1 範囲で受け取れる。OffsetAllocator は要求をビンへ切り上げるので、
	// ヒープを要求と同じ大きさにすると 197 のような半端な数が入らない(以前は ZEN_ASSERT で落ちた)。
	TEST(TextureStreamerTileHeap, FreshHeapAlwaysFitsItsRequest)
	{
		{
			// 前提の確認: 要求と同じ大きさのヒープには入らない数がある(この性質が無くなったらテストの意味も変わる)。
			OffsetAllocator::Allocator exact{ 197, 16 };
			EXPECT_EQ(exact.allocate(197).offset, OffsetAllocator::Allocation::NO_SPACE);
		}
		for (uint32_t count{ 1 }; count <= 8192; ++count)
		{
			const uint32_t heapTiles{ TextureStreamer::TileHeapSizeFor(count) };
			ASSERT_GE(heapTiles, count);
			ASSERT_LE(heapTiles, (std::max)(64u, count + count / 8u + 1u)) << "切り上げが大きすぎる: " << count;
			OffsetAllocator::Allocator allocator{ heapTiles, 16 };
			ASSERT_NE(allocator.allocate(count).offset, OffsetAllocator::Allocation::NO_SPACE) << "count=" << count;
		}
	}

	// 4096² RGBA8(mip 0 = 1024 タイル)を最後まで読み込める。粗い mip が 4 MB のヒープに端数を残すので、mip 1(256 タイル)は
	// 端数を埋めた残り(216 など半端な数)を新しいヒープへ置く。以前はそのヒープを残りと同じ大きさで作り、ビンへ切り上がった
	// 要求が入らず AllocateRange の ZEN_ASSERT で落ちた(4K が多いシーンで発生)。
	TEST_F(TextureStreamerTest, StreamsLargeMipWhoseRestSpillsIntoAnOddSizedHeap)
	{
		constexpr uint32_t kLargeSize{ 4096 };
		constexpr uint32_t kLargeMips{ 13 };
		const std::vector<std::byte> pixels{ MakeMipChain(kLargeSize, kLargeMips) };
		const TextureStreamer::Created created{ Create(pixels, kLargeSize, kLargeMips) };
		ASSERT_TRUE(created.texture.IsValid());
		ASSERT_TRUE(_streamer->IsStreamed(created.srvIndex));
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kLargeSize));
			Frame();
		}
		ASSERT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(ReadMipFirstTexel(created.texture, 0), 0u) << "mip 0 の内容が読み込まれていない";
	}
}
