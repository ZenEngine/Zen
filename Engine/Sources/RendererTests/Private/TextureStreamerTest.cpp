#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/ShaderConstantSlot.h> // MakeGlobalRootSignatureDesc
#include <offsetAllocator.hpp>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include "TestCVars.h"
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>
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
		// 後半は「遅延の後に落ちる」経路を見る = キャッシュを残さない設定(既定は場所が要るまで残す)。
		test::ScopedCVars dropCached{};
		ASSERT_TRUE(dropCached.Set(u8"r.Streaming.DropCachedMips", u8"1"));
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

	// 診断の一覧(gpu.memdump の streaming.textures): テクスチャごとの「全 mip の量」と「今置いている量」・常駐 mip・要求 mip。
	// 合計は Stats::residentBytes と一致し、並びは今置いている量の大きい順。
	TEST_F(TextureStreamerTest, CollectTextureInfosReportsFullAndResidentBytesPerTexture)
	{
		const std::vector<std::byte> largePixels{ MakeMipChain() };
		const std::vector<std::byte> smallPixels{ MakeMipChain(512, 10) };
		const TextureStreamer::Created largeTexture{ Create(largePixels, kSize, kMips) };
		const TextureStreamer::Created smallTexture{ _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = 512, .height = 512, .mipCount = 10,
			.format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = smallPixels, .debugName = u8"StreamerTestSmall" }) };
		ASSERT_TRUE(largeTexture.texture.IsValid());
		ASSERT_TRUE(smallTexture.texture.IsValid());
		Frame();

		const auto find = [](const std::vector<TextureStreamer::TextureInfo>& infos, const uint32_t srv) -> const TextureStreamer::TextureInfo*
			{
				for (const TextureStreamer::TextureInfo& info : infos)
				{
					if (info.srvIndex == srv)
					{
						return &info;
					}
				}
				return nullptr;
			};
		const auto sum = [](const std::vector<TextureStreamer::TextureInfo>& infos)
			{
				uint64_t bytes{ 0 };
				for (const TextureStreamer::TextureInfo& info : infos)
				{
					bytes += info.residentBytes;
				}
				return bytes;
			};

		// 作った直後: どちらも mip tail だけ。要求は無い。
		const std::vector<TextureStreamer::TextureInfo> initial{ _streamer->CollectTextureInfos() };
		ASSERT_EQ(initial.size(), 2u);
		const TextureStreamer::TextureInfo* const largeInitial{ find(initial, largeTexture.srvIndex) };
		const TextureStreamer::TextureInfo* const smallInitial{ find(initial, smallTexture.srvIndex) };
		ASSERT_NE(largeInitial, nullptr);
		ASSERT_NE(smallInitial, nullptr);
		EXPECT_EQ(largeInitial->name.ToView(), StringView{ u8"StreamerTest" });
		EXPECT_EQ(smallInitial->name.ToView(), StringView{ u8"StreamerTestSmall" });
		EXPECT_EQ(largeInitial->width, kSize);
		EXPECT_EQ(largeInitial->mipCount, kMips);
		EXPECT_EQ(largeInitial->format, rhi::TextureFormat::R8G8B8A8_Unorm);
		EXPECT_EQ(largeInitial->tailMip, 4u); // RGBA8 のタイルは 128² → mip 0..3 が個別タイル
		EXPECT_EQ(largeInitial->residentMip, largeInitial->tailMip);
		EXPECT_EQ(largeInitial->wantedMip, 0xFFu) << "要求していないのに要求 mip がある";
		// 1024² RGBA8 = mip 0..3 が 64 + 16 + 4 + 1 タイル、残りが mip tail。
		const uint64_t tailBytes{ largeInitial->residentBytes };
		EXPECT_GT(tailBytes, 0u);
		EXPECT_EQ(largeInitial->fullBytes, tailBytes + 85ull * rhi::ReservedTileSizeInBytes);
		EXPECT_LT(smallInitial->fullBytes, largeInitial->fullBytes);
		EXPECT_EQ(sum(initial), _streamer->GetStats().residentBytes);

		// 大きい方だけ mip 0 まで読み込む。
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(largeTexture.srvIndex).residentTopMip > 0; ++frame)
		{
			_streamer->RequestByScreenSize(largeTexture.srvIndex, static_cast<float>(kSize));
			Frame();
		}
		ASSERT_EQ(_streamer->GetTextureState(largeTexture.srvIndex).residentTopMip, 0u);
		const std::vector<TextureStreamer::TextureInfo> loaded{ _streamer->CollectTextureInfos() };
		ASSERT_EQ(loaded.size(), 2u);
		EXPECT_EQ(loaded[0].srvIndex, largeTexture.srvIndex) << "今置いている量の大きい順になっていない";
		EXPECT_EQ(loaded[0].residentMip, 0u);
		EXPECT_EQ(loaded[0].wantedMip, 0u);
		EXPECT_EQ(loaded[0].residentBytes, loaded[0].fullBytes) << "全 mip が常駐しているのに全量と一致しない";
		EXPECT_EQ(loaded[1].residentMip, loaded[1].tailMip);
		EXPECT_LT(loaded[1].residentBytes, loaded[1].fullBytes);
		EXPECT_EQ(sum(loaded), _streamer->GetStats().residentBytes);

		_streamer->Release(largeTexture.texture);
		_streamer->Release(smallTexture.texture);
		EXPECT_TRUE(_streamer->CollectTextureInfos().empty());
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
	}

	// 診断の一覧の「見積もり(wanted)」「決定の目標(target)」「常駐要求が守る mip(required)」は別物で、量も別々に出る。
	// 常駐量 − 見積もり を「落とせる量」と読むと、常駐要求が守っている分を落とせると誤る(守っている分は target に入る)。
	TEST_F(TextureStreamerTest, CollectTextureInfosSeparatesWantedTargetAndRequired)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const Guid assetId{ 0x46451ab61912f430ull, 0xa6ecfda68f6764bbull };
		const TextureStreamer::Created created{ _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize,
			.mipCount = kMips, .format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = u8"StreamerTestInfo",
			.assetId = assetId }) };
		ASSERT_TRUE(created.texture.IsValid());
		Frame();
		const auto info = [&]
			{
				const std::vector<TextureStreamer::TextureInfo> infos{ _streamer->CollectTextureInfos() };
				EXPECT_EQ(infos.size(), 1u);
				return infos.empty() ? TextureStreamer::TextureInfo{} : infos[0];
			};
		constexpr uint64_t kTile{ rhi::ReservedTileSizeInBytes };

		// 作った直後: 要求なし = 見積もりも目標も mip tail だけ。常駐要求は無い。資産の id が載る。
		const TextureStreamer::TextureInfo initial{ info() };
		const uint64_t tailBytes{ initial.residentBytes };
		EXPECT_EQ(initial.assetId, assetId);
		EXPECT_EQ(initial.wantedMip, 0xFFu);
		EXPECT_EQ(initial.targetMip, initial.tailMip);
		EXPECT_EQ(initial.requiredMip, 0xFFu);
		EXPECT_EQ(initial.wantedBytes, tailBytes);
		EXPECT_EQ(initial.targetBytes, tailBytes);

		// mip 0 まで読み込んでから、要求を粗い mip に下げる。追い出しは遅延するので、その直後のフレームでは
		// 常駐 = 全量のまま、見積もりと目標 = 要求の mip まで。差が追い出し待ち。
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kSize));
			Frame();
		}
		ASSERT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u);
		_streamer->RequestByScreenSize(created.srvIndex, static_cast<float>(kSize) / 4.0f);
		Frame();
		const TextureStreamer::TextureInfo lowered{ info() };
		// 1024² RGBA8 の個別タイルの mip: mip 0..3 = 64 / 16 / 4 / 1 タイル。「mip m まで常駐」= m 以降の合計 + mip tail。
		constexpr uint64_t kMipTiles[]{ 64, 16, 4, 1 };
		ASSERT_GT(lowered.wantedMip, 0u) << "要求が粗くなっていない(このテストの前提が崩れた)";
		ASSERT_LT(lowered.wantedMip, lowered.tailMip);
		uint64_t wantedTiles{ 0 };
		for (uint32_t mip{ lowered.wantedMip }; mip < lowered.tailMip; ++mip)
		{
			wantedTiles += kMipTiles[mip];
		}
		EXPECT_EQ(lowered.targetMip, lowered.wantedMip);
		EXPECT_EQ(lowered.residentMip, 0u) << "遅延なしで落としている(このテストの前提が崩れた)";
		EXPECT_EQ(lowered.residentBytes, lowered.fullBytes);
		EXPECT_EQ(lowered.wantedBytes, tailBytes + wantedTiles * kTile);
		EXPECT_EQ(lowered.targetBytes, tailBytes + wantedTiles * kTile);
		EXPECT_EQ(lowered.residentBytes - lowered.targetBytes, (85ull - wantedTiles) * kTile) << "追い出し待ち = 要求より細かい mip のタイル";

		// mip tail より粗い要求(画面上で 1 px)= 見積もりの量は mip tail だけ。
		_streamer->RequestByScreenSize(created.srvIndex, 1.0f);
		Frame();
		const TextureStreamer::TextureInfo coarse{ info() };
		EXPECT_GT(coarse.wantedMip, coarse.tailMip);
		EXPECT_EQ(coarse.wantedBytes, tailBytes);
		EXPECT_EQ(coarse.targetMip, coarse.tailMip);
		EXPECT_EQ(coarse.targetBytes, tailBytes);

		// 常駐要求(全 mip)・見積もりの要求なし: 目標は全量、見積もりは mip tail だけ。差は「要求が守っている分」で、落とせない。
		const TextureResidencyRequest request{ _streamer->RequestResidency(created.srvIndex, 0) };
		for (int32_t frame{ 0 }; frame < 64 && _streamer->GetResidencyState(request) != TextureResidencyState::Ready; ++frame)
		{
			Frame();
		}
		ASSERT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Ready);
		Frame();
		const TextureStreamer::TextureInfo held{ info() };
		EXPECT_EQ(held.wantedMip, 0xFFu);
		EXPECT_EQ(held.wantedBytes, tailBytes);
		EXPECT_EQ(held.requiredMip, 0u);
		EXPECT_EQ(held.targetMip, 0u);
		EXPECT_EQ(held.targetBytes, held.fullBytes);
		EXPECT_EQ(held.residentBytes, held.targetBytes) << "収束しているのに追い出し待ちが出ている";
		_streamer->ReleaseResidency(request);

		// 設定の今の値(撮影条件)。
		const TextureStreamer::Stats stats{ _streamer->GetStats() };
		EXPECT_TRUE(stats.enabled);
		EXPECT_EQ(stats.forceTopMip, -1);
		EXPECT_EQ(stats.poolLimitBytes, 1000ull * 1024ull * 1024ull) << "プール上限の既定は 1000 MB(固定の予算)";
		EXPECT_EQ(stats.budgetLimitedTextures, 0u) << "上限に収まっているのに目標を粗くしている";
		EXPECT_EQ(stats.budgetShortfallBytes, 0u);

		_streamer->Release(created.texture);
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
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
		test::ScopedCVars dropCached{};
		ASSERT_TRUE(dropCached.Set(u8"r.Streaming.DropCachedMips", u8"1")); // 落とす経路のテスト(既定は残す)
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
			test::ScopedCVars tinyPool{};
			ASSERT_TRUE(tinyPool.Set(u8"r.Streaming.PoolSizeMB", u8"0.01"));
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
		const std::string poolValue{ std::to_string(poolMB) };
		test::ScopedCVars pool{};
		ASSERT_TRUE(pool.Set(u8"r.Streaming.PoolSizeMB", reinterpret_cast<const char8_t*>(poolValue.c_str())));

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

	namespace
	{
		/** 正方形 RGBA8 相当の予約テクスチャのタイル割り(1024² = mip 0..3 が 64 / 16 / 4 / 1 タイル + mip tail 1 タイル)。 */
		[[nodiscard]] rhi::ReservedTextureTiling MakeFitTiling(const uint32_t size)
		{
			rhi::ReservedTextureTiling tiling{};
			tiling.tileWidthTexels = 128;
			tiling.tileHeightTexels = 128;
			uint8_t mip{ 0 };
			for (uint32_t tilesPerSide{ size / 128u }; tilesPerSide >= 1u; tilesPerSide /= 2u, ++mip)
			{
				tiling.mipWidthInTiles[mip] = tilesPerSide;
				tiling.mipHeightInTiles[mip] = tilesPerSide;
			}
			tiling.numStandardMips = mip;
			tiling.numPackedMips = 7;
			tiling.packedTileCount = 1;
			return tiling;
		}

		constexpr uint64_t kFitTile{ rhi::ReservedTileSizeInBytes };

		/** 目標 mip 0・見積もりの端数つきの mip = exactMip・常駐は mip tail だけ、の 1 件。 */
		[[nodiscard]] TextureStreamer::PoolFitItem MakeFitItem(const rhi::ReservedTextureTiling& tiling, const uint32_t srvIndex,
			const float exactMip, const Guid assetId = Guid{})
		{
			return TextureStreamer::PoolFitItem{ .tiling = &tiling, .srvIndex = srvIndex, .assetId = assetId, .target = 0, .unbudgeted = 0,
				.coarsestTarget = tiling.numStandardMips, .residentTop = tiling.numStandardMips, .hasExactMip = true, .exactMip = exactMip };
		}

		/** items の目標までのタイルの合計(mip tail は含めない)。 */
		[[nodiscard]] uint64_t FitBytes(const std::vector<TextureStreamer::PoolFitItem>& items)
		{
			uint64_t tiles{ 0 };
			for (const TextureStreamer::PoolFitItem& item : items)
			{
				for (uint32_t mip{ item.target }; mip < item.tiling->numStandardMips; ++mip)
				{
					tiles += item.tiling->MipTileCount(mip);
				}
			}
			return tiles * kFitTile;
		}
	}

	// プール上限に収める計算(TextureStreamer::FitTargetsToPool)。デバイスに依らない純粋な計算なので GPU 無しで確かめる。
	// 収まっていれば何も変えない。動かせない分(mip tail)も合計に数える。
	TEST(TextureStreamerPoolFit, KeepsTargetsWhenTheyFitAndCountsFixedBytes)
	{
		const rhi::ReservedTextureTiling tiling{ MakeFitTiling(1024) };
		std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling, 10, -0.5f), MakeFitItem(tiling, 11, -0.5f) };
		const uint64_t full{ FitBytes(items) };
		ASSERT_EQ(full, 170ull * kFitTile);

		TextureStreamer::PoolFitResult result{ TextureStreamer::FitTargetsToPool(items, 2ull * kFitTile, full + 2ull * kFitTile) };
		EXPECT_EQ(result.limitedTextures, 0u);
		EXPECT_EQ(result.shortfallBytes, 0u);
		EXPECT_EQ(result.totalBytes, full + 2ull * kFitTile);
		EXPECT_EQ(items[0].target, 0u);
		EXPECT_EQ(items[1].target, 0u);

		// 動かせない分が 1 タイル増えるだけで上限を超える = 1 枚を 1 段粗くする(動かせない分を数え忘れると粗くならない)。
		result = TextureStreamer::FitTargetsToPool(items, 3ull * kFitTile, full + 2ull * kFitTile);
		EXPECT_EQ(result.limitedTextures, 1u);
		EXPECT_EQ(result.shortfallBytes, 64ull * kFitTile);
		EXPECT_EQ(result.totalBytes, full - 64ull * kFitTile + 3ull * kFitTile);
		EXPECT_EQ(items[0].target + items[1].target, 1u);
	}

	// 粗くする順 = 「1 段粗くして空く量 ÷ 失う細かさ」の大きいものから。
	//  - 同じ大きさなら、見積もりに余裕のあるもの(端数つきの mip が次の段に近いもの)から。
	//  - 大きいテクスチャの細かい mip は空く量が 4 倍なので、余裕が少なくても先。
	//  - 同じ 1 枚を続けて粗くせず、広く薄く配る(2 段目は失う細かさが 1 増える)。
	TEST(TextureStreamerPoolFit, CoarsensByFreedBytesOverLostDetailAndSpreadsTheLoss)
	{
		const rhi::ReservedTextureTiling tiling1k{ MakeFitTiling(1024) };
		const rhi::ReservedTextureTiling tiling2k{ MakeFitTiling(2048) };

		// 同じ大きさ 3 枚: 失う細かさ = 1 − exactMip = 1.9 / 1.5 / 1.1。余裕のある順(1.1 → 1.5 → 1.9)に粗くなる。
		{
			std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling1k, 10, -0.9f), MakeFitItem(tiling1k, 11, -0.5f), MakeFitItem(tiling1k, 12, -0.1f) };
			const uint64_t full{ FitBytes(items) };
			(void)TextureStreamer::FitTargetsToPool(items, 0, full - 1ull * kFitTile);
			EXPECT_EQ(items[0].target, 0u);
			EXPECT_EQ(items[1].target, 0u);
			EXPECT_EQ(items[2].target, 1u) << "余裕が一番大きいものが粗くなっていない";

			for (TextureStreamer::PoolFitItem& item : items) { item.target = 0; }
			const TextureStreamer::PoolFitResult two{ TextureStreamer::FitTargetsToPool(items, 0, full - 65ull * kFitTile) };
			EXPECT_EQ(items[0].target, 0u);
			EXPECT_EQ(items[1].target, 1u);
			EXPECT_EQ(items[2].target, 1u) << "同じ 1 枚を 2 段粗くしている(広く配っていない)";
			EXPECT_EQ(two.limitedTextures, 2u);
			EXPECT_EQ(two.shortfallBytes, 128ull * kFitTile);
			EXPECT_EQ(items[1].unbudgeted, 0u);

			// 3 枚とも 1 段粗くした後の 4 段目: mip 1(16 タイル)を落とす。失う細かさ = 2 − exactMip = 2.9 / 2.5 / 2.1 → また余裕のある順。
			for (TextureStreamer::PoolFitItem& item : items) { item.target = 0; }
			(void)TextureStreamer::FitTargetsToPool(items, 0, full - 193ull * kFitTile);
			EXPECT_EQ(items[0].target, 1u);
			EXPECT_EQ(items[1].target, 1u);
			EXPECT_EQ(items[2].target, 2u);
		}

		// 大きい(2048² の mip 0 = 256 タイル・余裕なし = 失う細かさ 1.9)と小さい(1024² の mip 0 = 64 タイル・余裕あり = 1.05):
		// 256 / 1.9 = 134.7 > 64 / 1.05 = 61.0 なので大きい方が先(空く量だけで並べても同じ結果になる場面)。
		{
			std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling1k, 10, -0.05f), MakeFitItem(tiling2k, 11, -0.9f) };
			(void)TextureStreamer::FitTargetsToPool(items, 0, FitBytes(items) - 1ull * kFitTile);
			EXPECT_EQ(items[0].target, 0u);
			EXPECT_EQ(items[1].target, 1u);
		}
		// 大きい方に余裕が無く(失う細かさ 3.95 = mip 0 でも全然足りていない)、小さい方がぎりぎり(0.9): 256 / 3.95 = 64.8 < 64 / 0.9 = 71.1 で
		// 小さい方が先。空く量だけで並べる実装なら大きい方を粗くする = 「失う細かさ」で割っていることを確かめる。
		{
			std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling1k, 10, 0.1f), MakeFitItem(tiling2k, 11, -2.95f) };
			(void)TextureStreamer::FitTargetsToPool(items, 0, FitBytes(items) - 1ull * kFitTile);
			EXPECT_EQ(items[0].target, 1u) << "空く量だけで選んでいる(失う細かさを見ていない)";
			EXPECT_EQ(items[1].target, 0u);
		}
	}

	// 粗くしない範囲(常駐要求が守る mip・mip tail)を守る。それだけで上限を超えるなら、超えたまま返る。
	// 同点は資産の id で決まり、SRV の番号(作成順)にも入力の並びにも依らない。端数つきの mip が無い / 非有限でも決まる。
	TEST(TextureStreamerPoolFit, RespectsCoarsestTargetAndIsOrderIndependent)
	{
		const rhi::ReservedTextureTiling tiling{ MakeFitTiling(1024) };

		// 守られた 1 枚(coarsestTarget = 0)と、普通の 1 枚(余裕なし)。守られた方がどれだけ余裕があっても粗くならない。
		{
			std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling, 10, 0.9f), MakeFitItem(tiling, 11, -0.9f) };
			items[0].coarsestTarget = 0;
			const uint64_t full{ FitBytes(items) };
			(void)TextureStreamer::FitTargetsToPool(items, 0, full - 1ull * kFitTile);
			EXPECT_EQ(items[0].target, 0u) << "守る mip を粗くした";
			EXPECT_EQ(items[1].target, 1u);

			// 上限 0: 普通の 1 枚は mip tail の手前(4)まで粗くなり、守られた分だけが残って上限を超えたまま返る。
			items[1].target = 0;
			const TextureStreamer::PoolFitResult result{ TextureStreamer::FitTargetsToPool(items, 0, 0) };
			EXPECT_EQ(items[0].target, 0u);
			EXPECT_EQ(items[1].target, 4u);
			EXPECT_EQ(result.totalBytes, 85ull * kFitTile) << "守られた 1 枚の全量が残るはず";
			EXPECT_EQ(result.limitedTextures, 1u);
			EXPECT_EQ(result.shortfallBytes, 85ull * kFitTile);
		}

		// 同点 3 枚(同じ大きさ・同じ余裕): 資産の id の小さいものが先。SRV の番号は逆順に振ってある(SRV で決めると別の結果になる)。
		const Guid idA{ 1, 0 };
		const Guid idB{ 2, 0 };
		const Guid idC{ 0, 1 }; // high が大きい = 一番後
		const auto run = [&](const std::vector<size_t>& order)
			{
				const TextureStreamer::PoolFitItem source[]{ MakeFitItem(tiling, 30, -0.5f, idA), MakeFitItem(tiling, 20, -0.5f, idB),
					MakeFitItem(tiling, 10, -0.5f, idC) };
				std::vector<TextureStreamer::PoolFitItem> items{};
				for (const size_t index : order)
				{
					items.push_back(source[index]);
				}
				(void)TextureStreamer::FitTargetsToPool(items, 0, FitBytes(items) - 65ull * kFitTile); // 2 枚を 1 段ずつ
				std::array<uint8_t, 3> targets{};
				for (size_t slot{ 0 }; slot < order.size(); ++slot)
				{
					targets[order[slot]] = items[slot].target;
				}
				return targets;
			};
		const std::array<uint8_t, 3> expected{ 1, 1, 0 };
		EXPECT_EQ(run({ 0, 1, 2 }), expected) << "同点が資産の id の順になっていない";
		EXPECT_EQ(run({ 2, 1, 0 }), expected) << "入力の並びで結果が変わった";
		EXPECT_EQ(run({ 1, 2, 0 }), expected);

		// 端数つきの mip が無い / NaN / 無限大: 「1 段で細かさ 1 を失う」扱いで、落ちずに決まる(比較が壊れない)。
		{
			std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling, 10, std::numeric_limits<float>::quiet_NaN()),
				MakeFitItem(tiling, 11, -std::numeric_limits<float>::infinity()), MakeFitItem(tiling, 12, 0.0f), MakeFitItem(tiling, 13, -0.5f) };
			items[2].hasExactMip = false;
			const TextureStreamer::PoolFitResult result{ TextureStreamer::FitTargetsToPool(items, 0, FitBytes(items) - 129ull * kFitTile) };
			// 失う細かさ: NaN → 1、−inf → 1、無し → 1、−0.5 → 1.5。3 枚が 1 段ずつ粗くなり、余裕の無い 4 枚目が残る。
			EXPECT_EQ(items[0].target, 1u);
			EXPECT_EQ(items[1].target, 1u);
			EXPECT_EQ(items[2].target, 1u);
			EXPECT_EQ(items[3].target, 0u);
			EXPECT_EQ(result.limitedTextures, 3u);
		}
	}

	// 揺れ止め: 今常駐している mip を落とす段は不利に数える。要求が境で揺れても、落として読み直す往復をしない。
	// 差が大きくなれば入れ替える(居座らない)。倍率 1(揺れ止めなし)では毎回入れ替わる = この検査が倍率を見ていることの確認。
	TEST(TextureStreamerPoolFit, StickinessKeepsResidentMipsWhenDemandJitters)
	{
		const rhi::ReservedTextureTiling tiling{ MakeFitTiling(1024) };
		const auto simulate = [&](const float stickiness, const float jitter, uint32_t& outFlips)
			{
				// 2 枚とも mip 0 を要求、上限は 1 枚ぶん(64 タイル)足りない。常駐は「前のフレームの目標に追いついた」ものとして渡す。
				uint8_t resident[2]{ 4, 4 };
				uint8_t previous[2]{ 0xFF, 0xFF };
				outFlips = 0;
				for (int32_t frame{ 0 }; frame < 60; ++frame)
				{
					// 余裕のある側が毎フレーム入れ替わる(失う細かさ 1.5 ± jitter)。
					const float delta{ (frame % 2 == 0) ? jitter : -jitter };
					std::vector<TextureStreamer::PoolFitItem> items{ MakeFitItem(tiling, 10, -0.5f + delta), MakeFitItem(tiling, 11, -0.5f - delta) };
					items[0].residentTop = resident[0];
					items[1].residentTop = resident[1];
					(void)TextureStreamer::FitTargetsToPool(items, 0, 106ull * kFitTile, stickiness);
					EXPECT_EQ(items[0].target + items[1].target, 1u) << "粗くなるのは常に 1 枚";
					for (size_t index{ 0 }; index < 2; ++index)
					{
						if (previous[index] != 0xFF && previous[index] != items[index].target)
						{
							++outFlips;
						}
						previous[index] = items[index].target;
						resident[index] = items[index].target;
					}
				}
			};
		uint32_t flips{ 0 };
		simulate(TextureStreamer::kPoolResidentStickiness, 0.05f, flips);
		EXPECT_EQ(flips, 0u) << "小さな揺れで、粗くするテクスチャが入れ替わった(落として読み直す往復になる)";
		simulate(1.0f, 0.05f, flips);
		EXPECT_GT(flips, 50u) << "揺れ止めなしでも入れ替わらない = この検査は揺れ止めを見ていない";
		// 差が大きい(失う細かさ 1.5 ± 0.4 = 1.1 対 1.9。比は倍率 1.25 を超える)なら、余裕のある側へ入れ替える。
		simulate(TextureStreamer::kPoolResidentStickiness, 0.4f, flips);
		EXPECT_GT(flips, 50u) << "差が大きくても今あるものが居座っている";
	}

	// 多数のテクスチャ: 上限に収まり、入力の並びを変えても同じ結果になる。
	TEST(TextureStreamerPoolFit, ManyTexturesFitDeterministically)
	{
		const rhi::ReservedTextureTiling tilings[]{ MakeFitTiling(512), MakeFitTiling(1024), MakeFitTiling(2048), MakeFitTiling(4096) };
		std::vector<TextureStreamer::PoolFitItem> items{};
		uint32_t state{ 12345u };
		const auto next = [&state] { state = state * 1664525u + 1013904223u; return state >> 8; };
		for (uint32_t index{ 0 }; index < 4000u; ++index)
		{
			TextureStreamer::PoolFitItem item{ MakeFitItem(tilings[next() % 4u], 100u + index, -1.0f + static_cast<float>(next() % 1000u) / 500.0f,
				Guid{ index % 7u == 0u ? 0u : 1000u + (index * 7919u) % 4000u, 0 }) };
			item.target = static_cast<uint8_t>(next() % 3u);
			item.residentTop = static_cast<uint8_t>(next() % 5u);
			if (next() % 11u == 0u)
			{
				item.coarsestTarget = item.target; // 守られている
			}
			items.push_back(item);
		}
		const uint64_t cap{ FitBytes(items) / 3u };
		std::vector<TextureStreamer::PoolFitItem> forward{ items };
		std::vector<TextureStreamer::PoolFitItem> reversed{ items.rbegin(), items.rend() };
		const TextureStreamer::PoolFitResult a{ TextureStreamer::FitTargetsToPool(forward, 0, cap) };
		const TextureStreamer::PoolFitResult b{ TextureStreamer::FitTargetsToPool(reversed, 0, cap) };
		EXPECT_LE(a.totalBytes, cap);
		EXPECT_EQ(a.totalBytes, FitBytes(forward));
		EXPECT_EQ(a.totalBytes, b.totalBytes);
		EXPECT_EQ(a.limitedTextures, b.limitedTextures);
		EXPECT_EQ(a.shortfallBytes, b.shortfallBytes);
		EXPECT_GT(a.limitedTextures, 100u);
		for (size_t index{ 0 }; index < items.size(); ++index)
		{
			const TextureStreamer::PoolFitItem& fromForward{ forward[index] };
			const TextureStreamer::PoolFitItem& fromReversed{ reversed[items.size() - 1 - index] };
			ASSERT_EQ(fromForward.srvIndex, fromReversed.srvIndex);
			ASSERT_EQ(fromForward.target, fromReversed.target) << "入力の並びで結果が変わった(srv " << fromForward.srvIndex << ")";
			EXPECT_GE(fromForward.target, items[index].target) << "細かくしている";
			EXPECT_LE(fromForward.target, (std::max)(items[index].coarsestTarget, items[index].target)) << "粗くしない範囲を越えた";
		}
	}

	// プール上限(実経路): 要求の合計が上限を超えたら目標を粗くして収める。どれを粗くするかは今の要求と上限で決まり、先に読んだものが
	// 居座らない(余裕が十分に大きければ、常駐していても粗くなる)。常駐要求が守る mip は粗くしない。
	// 上限で読めないものがあるときは、目標より細かい常駐を追い出しの遅延を待たずに落として、要る mip を読めるようにする。
	TEST_F(TextureStreamerTest, PoolLimitCoarsensTheLeastNeededTargetsAndMakesRoom)
	{
		// 追い出しの遅延を十分に長くする = 「遅延を待たずに落とす」経路でしか空かない(既定の 90 とループの長さの大小に頼らない)。
		test::ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropDelayFrames", u8"100000"));
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const auto create = [&](const char8_t* name)
			{
				return _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize, .mipCount = kMips,
					.format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = name });
			};
		const TextureStreamer::Created most{ create(u8"PoolMost") };   // 要求が一番強い(mip 0 でも足りない)
		const TextureStreamer::Created middle{ create(u8"PoolMiddle") };
		const TextureStreamer::Created least{ create(u8"PoolLeast") }; // mip 0 をぎりぎり要求(余裕が一番大きい)
		ASSERT_TRUE(most.texture.IsValid() && middle.texture.IsValid() && least.texture.IsValid());
		Frame();
		const auto requestAll = [&]
			{
				_streamer->RequestByScreenSize(most.srvIndex, static_cast<float>(kSize) * 1.3f);
				_streamer->RequestByScreenSize(middle.srvIndex, static_cast<float>(kSize));
				_streamer->RequestByScreenSize(least.srvIndex, static_cast<float>(kSize) * 0.75f);
			};
		const auto mipOf = [&](const TextureStreamer::Created& created) { return static_cast<uint32_t>(_streamer->GetTextureState(created.srvIndex).residentTopMip); };
		const auto targetOf = [&](const TextureStreamer::Created& created) -> uint32_t
			{
				for (const TextureStreamer::TextureInfo& info : _streamer->CollectTextureInfos())
				{
					if (info.srvIndex == created.srvIndex)
					{
						return info.targetMip;
					}
				}
				return 0xFFu;
			};
		constexpr uint64_t kTile{ rhi::ReservedTileSizeInBytes };
		uint64_t fullBytes{ 0 };
		for (const TextureStreamer::TextureInfo& info : _streamer->CollectTextureInfos())
		{
			fullBytes += info.fullBytes;
		}
		const uint64_t poolBytes{ fullBytes - 64ull * kTile };

		// 先に読んだものが居座らないこと: 余裕が一番大きい least だけを先に mip 0 まで読んでおく(上限なし)。
		for (int32_t frame{ 0 }; frame < 64 && mipOf(least) > 0; ++frame)
		{
			_streamer->RequestByScreenSize(least.srvIndex, static_cast<float>(kSize) * 0.75f);
			Frame();
		}
		ASSERT_EQ(mipOf(least), 0u);

		// 上限 = 全 mip の合計 − mip 0 の 1 枚ぶん(64 タイル)。3 枚とも mip 0 を要求すると 1 枚だけ mip 1 に粗くなる。
		// 失う細かさは most 1.88 / middle 1.5 / least 1.09 × 1.25(常駐している分の揺れ止め)= 1.36 で、常駐していても least が粗くなる。
		// タイルは 64 KB = 0.0625 MB なので、MB の値は小数 4 桁で正確に書ける。
		char poolText[32]{};
		std::snprintf(poolText, sizeof(poolText), "%.4f", static_cast<double>(poolBytes) / (1024.0 * 1024.0));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", reinterpret_cast<const char8_t*>(poolText)));
		ASSERT_EQ(_streamer->GetStats().poolLimitBytes, poolBytes) << "上限の値が 1 タイル単位で正確に入っていない";
		requestAll();
		Frame();
		EXPECT_EQ(targetOf(most), 0u);
		EXPECT_EQ(targetOf(middle), 0u);
		EXPECT_EQ(targetOf(least), 1u) << "余裕が一番大きいテクスチャが粗くなっていない";
		TextureStreamer::Stats stats{ _streamer->GetStats() };
		EXPECT_EQ(stats.budgetLimitedTextures, 1u);
		EXPECT_EQ(stats.budgetShortfallBytes, 64ull * kTile);

		// least の mip 0 が(遅延を待たずに)落ち、most と middle が mip 0 まで読める。常駐は上限を超えない。落ちるのは least の 1 段だけ。
		uint32_t dropped{ 0 };
		for (int32_t frame{ 0 }; frame < 96 && (mipOf(most) > 0 || mipOf(middle) > 0); ++frame)
		{
			requestAll();
			Frame();
			dropped += _streamer->GetStats().mipsDroppedLastFrame;
			EXPECT_LE(_streamer->GetStats().residentBytes, poolBytes) << "常駐が上限を超えた";
		}
		EXPECT_EQ(mipOf(most), 0u) << "上限が詰まったまま読めていない(先に読んだものが居座っている)";
		EXPECT_EQ(mipOf(middle), 0u);
		EXPECT_EQ(mipOf(least), 1u);
		EXPECT_EQ(dropped, 1u) << "足りる分より多く落としている";

		// 常駐要求が守る mip は粗くしない: least に全 mip の要求を付けると、次に余裕のある middle が粗くなる。
		const TextureResidencyRequest request{ _streamer->RequestResidency(least.srvIndex, 0) };
		ASSERT_NE(_streamer->GetResidencyState(request), TextureResidencyState::Failed) << "受け入れの予算に入るはず";
		requestAll();
		Frame();
		EXPECT_EQ(targetOf(least), 0u) << "常駐要求が守る mip を粗くした";
		EXPECT_EQ(targetOf(middle), 1u);
		EXPECT_EQ(targetOf(most), 0u);
		stats = _streamer->GetStats();
		EXPECT_EQ(stats.budgetLimitedTextures, 1u);
		EXPECT_EQ(stats.budgetShortfallBytes, 64ull * kTile);
		for (int32_t frame{ 0 }; frame < 96 && _streamer->GetResidencyState(request) != TextureResidencyState::Ready; ++frame)
		{
			requestAll();
			Frame();
		}
		EXPECT_EQ(_streamer->GetResidencyState(request), TextureResidencyState::Ready);
		EXPECT_EQ(mipOf(least), 0u);
		EXPECT_EQ(mipOf(middle), 1u);
		EXPECT_EQ(mipOf(most), 0u);
		_streamer->ReleaseResidency(request);

		// 上限なし(0)にすると、全部が要求どおりに戻る。
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", u8"0"));
		for (int32_t frame{ 0 }; frame < 96 && mipOf(middle) > 0; ++frame)
		{
			requestAll();
			Frame();
		}
		EXPECT_EQ(mipOf(middle), 0u);
		stats = _streamer->GetStats();
		EXPECT_EQ(stats.budgetLimitedTextures, 0u);
		EXPECT_EQ(stats.budgetShortfallBytes, 0u);
		EXPECT_EQ(stats.poolLimitBytes, 0u);

		_streamer->Release(most.texture);
		_streamer->Release(middle.texture);
		_streamer->Release(least.texture);
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
		EXPECT_EQ(_streamer->GetStats().budgetLimitedTextures, 0u) << "テクスチャが無くなっても古い統計が残っている";
	}

	// まとめて出す常駐要求(カメラカットの先読みの入口): 合計が受け入れ予算を超えるなら、出す前に求める mip を粗くして収める。
	// 1 件ずつ出すと先着順に OverBudget で失敗する(どれが失敗するかは出した順)が、まとめて出せば失敗せず、粗くなるのは余裕のあるもの。
	TEST_F(TextureStreamerTest, FittedResidencyRequestsShrinkToTheBudgetInsteadOfFailing)
	{
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const auto create = [&](const char8_t* name)
			{
				return _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize, .mipCount = kMips,
					.format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = name });
			};
		const TextureStreamer::Created most{ create(u8"FitMost") };
		const TextureStreamer::Created middle{ create(u8"FitMiddle") };
		const TextureStreamer::Created least{ create(u8"FitLeast") };
		ASSERT_TRUE(most.texture.IsValid() && middle.texture.IsValid() && least.texture.IsValid());
		Frame();
		constexpr uint64_t kTile{ rhi::ReservedTileSizeInBytes };
		uint64_t fullBytes{ 0 };
		for (const TextureStreamer::TextureInfo& info : _streamer->CollectTextureInfos())
		{
			fullBytes += info.fullBytes;
		}
		// 上限 = 全 mip の合計 − mip 0 の 1 枚ぶん。受け入れ予算(上限 − mip tail)は 85 × 3 − 64 = 191 タイル。
		test::ScopedCVars cvars{};
		char poolText[32]{};
		std::snprintf(poolText, sizeof(poolText), "%.4f", static_cast<double>(fullBytes - 64ull * kTile) / (1024.0 * 1024.0));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", reinterpret_cast<const char8_t*>(poolText)));
		ASSERT_EQ(_streamer->ResidencyBudgetBytes(), 191ull * kTile);

		const TextureStreamer::ResidencyWish wishes[]{
			{ .srvIndex = least.srvIndex, .finestMip = 0, .pixelsPerUvUnit = static_cast<float>(kSize) * 0.75f },
			{ .srvIndex = most.srvIndex, .finestMip = 0, .pixelsPerUvUnit = static_cast<float>(kSize) * 1.3f },
			{ .srvIndex = middle.srvIndex, .finestMip = 0, .pixelsPerUvUnit = static_cast<float>(kSize) },
			{ .srvIndex = most.srvIndex, .finestMip = 2, .pixelsPerUvUnit = static_cast<float>(kSize) * 0.2f }, // 同じテクスチャの粗い要求はまとめる
			{ .srvIndex = 12345u, .finestMip = 0, .pixelsPerUvUnit = 1.0f }, // ストリーミング対象外 = そのまま(即 Ready)
		};
		std::vector<TextureResidencyRequest> requests{};
		_streamer->RequestFittedResidency(wishes, requests);
		ASSERT_EQ(requests.size(), 4u) << "テクスチャ 3 枚 + 対象外 1 件(同じテクスチャの要求は 1 つにまとめる)";
		for (const TextureResidencyRequest request : requests)
		{
			EXPECT_NE(_streamer->GetResidencyState(request), TextureResidencyState::Failed) << "予算に収めたのに失敗している";
		}
		EXPECT_EQ(_streamer->GetStats().committedBytes, 191ull * kTile) << "受け入れ予算ちょうどまで(least だけ mip 1 まで)";
		for (int32_t frame{ 0 }; frame < 96 && !_streamer->SummarizeResidency(requests).IsSettled(); ++frame)
		{
			Frame();
		}
		const TextureResidencySummary summary{ _streamer->SummarizeResidency(requests) };
		EXPECT_EQ(summary.failed, 0u);
		EXPECT_EQ(summary.ready, 4u);
		EXPECT_EQ(_streamer->GetTextureState(most.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(_streamer->GetTextureState(middle.srvIndex).residentTopMip, 0u);
		EXPECT_EQ(_streamer->GetTextureState(least.srvIndex).residentTopMip, 1u) << "余裕が一番大きいテクスチャが粗くなっていない";
		for (const TextureResidencyRequest request : requests)
		{
			_streamer->ReleaseResidency(request);
		}
		EXPECT_EQ(_streamer->GetStats().committedBytes, 0u);

		// 比較: 同じ 3 枚を 1 件ずつ出すと、3 件目が OverBudget で失敗する(この違いが、まとめて出す入口の存在理由)。
		const TextureResidencyRequest first{ _streamer->RequestResidency(least.srvIndex, 0) };
		const TextureResidencyRequest second{ _streamer->RequestResidency(most.srvIndex, 0) };
		const TextureResidencyRequest third{ _streamer->RequestResidency(middle.srvIndex, 0) };
		EXPECT_NE(_streamer->GetResidencyState(first), TextureResidencyState::Failed);
		EXPECT_NE(_streamer->GetResidencyState(second), TextureResidencyState::Failed);
		EXPECT_EQ(_streamer->GetResidencyFailure(third), TextureResidencyFailure::OverBudget);
		_streamer->ReleaseResidency(first);
		_streamer->ReleaseResidency(second);
		_streamer->ReleaseResidency(third);

		_streamer->Release(most.texture);
		_streamer->Release(middle.texture);
		_streamer->Release(least.texture);
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
	}

	// キャッシュ(既定): 要らなくなった mip は、プール上限に空きがある間は落とさない(遅延 0 でも)。場所が要るときに、要らなくなってから
	// 長いものから落とす。残している量は cachedBytes に出て、未収束には数えない。r.Streaming.DropCachedMips 1 で落とす。
	// プールの実効の上限: 設定の上限と「OS の予算 − ストリーミング以外の使用量 − 余裕」の小さい方。OS の予算を超えてから落とすのではなく、
	// 超える前に上限として効かせる(VRAM の少ない機種・重い場面でキャッシュが予算を超えるまで溜まらない)。
	TEST(TextureStreamerPoolCap, FollowsTheOsBudgetHeadroom)
	{
		constexpr uint64_t kMB{ 1024ull * 1024ull };
		const auto memory = [](const uint64_t budgetMB, const uint64_t usageMB)
		{
			return rhi::VideoMemoryStatus{ .budgetBytes = budgetMB * kMB, .usageBytes = usageMB * kMB };
		};
		// 余地が十分 = 設定の上限のまま。
		EXPECT_EQ(TextureStreamer::PoolCapWithinOsBudget(1000 * kMB, memory(8000, 3000), 300 * kMB, 256 * kMB), 1000 * kMB);
		// ストリーミング以外が 6200 MB(使用 7000 − タイルヒープ 800)・予算 6700・余裕 256 → 244 MB。
		EXPECT_EQ(TextureStreamer::PoolCapWithinOsBudget(1000 * kMB, memory(6700, 7000), 800 * kMB, 256 * kMB), 244 * kMB);
		// タイルヒープの大きさは結果を変えない(自分の出し入れで上限が動かない): 使用量とヒープが同じだけ減っても同じ。
		EXPECT_EQ(TextureStreamer::PoolCapWithinOsBudget(1000 * kMB, memory(6700, 6400), 200 * kMB, 256 * kMB), 244 * kMB);
		// 余地が無い: 0(= 上限なし)にはならず、1 タイルぶん(目標は全部 mip tail まで粗くなる)。
		EXPECT_EQ(TextureStreamer::PoolCapWithinOsBudget(1000 * kMB, memory(6000, 7000), 100 * kMB, 256 * kMB),
			uint64_t{ rhi::ReservedTileSizeInBytes });
		// 予算が不明・上限なしの設定は、そのまま。
		EXPECT_EQ(TextureStreamer::PoolCapWithinOsBudget(1000 * kMB, rhi::VideoMemoryStatus{}, 0, 256 * kMB), 1000 * kMB);
		EXPECT_EQ(TextureStreamer::PoolCapWithinOsBudget(0, memory(6700, 7000), 800 * kMB, 256 * kMB), 0u);
	}

	// 上限がキャッシュで埋まった状態で、別のテクスチャを一度にたくさん要求する(動き続けて景色が入れ替わる場面): キャッシュの追い出しが
	// 読み込みに追いつく。追い出しが 1 フレーム数枚に絞られていると、読み込みもその数に詰まる(Venice の連続移動で、要る mip が 1 秒以上
	// 届かなかった。VideoMemoryBudget.md §8.6)。
	TEST_F(TextureStreamerTest, CacheEvictionKeepsUpWhenManyTexturesAreRequestedAtOnce)
	{
		test::ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropDelayFrames", u8"0"));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.MaxUploadMBPerFrame", u8"256")); // 読み込みの上限では詰まらせない(見たいのは追い出し)
		constexpr uint32_t kGroup{ 24 };
		const std::vector<std::byte> pixels{ MakeMipChain() };
		std::vector<TextureStreamer::Created> cached{};
		std::vector<TextureStreamer::Created> wanted{};
		for (uint32_t index{ 0 }; index < kGroup * 2u; ++index)
		{
			const TextureStreamer::Created created{ _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize,
				.mipCount = kMips, .format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = u8"EvictionKeepsUp" }) };
			ASSERT_TRUE(created.texture.IsValid());
			(index < kGroup ? cached : wanted).push_back(created);
		}
		const auto mipOf = [&](const TextureStreamer::Created& created) { return static_cast<uint32_t>(_streamer->GetTextureState(created.srvIndex).residentTopMip); };
		const auto allAtTop = [&](const std::vector<TextureStreamer::Created>& group)
		{
			return std::all_of(group.begin(), group.end(), [&](const TextureStreamer::Created& created) { return mipOf(created) == 0u; });
		};
		const float full{ static_cast<float>(kSize) };
		// 1 組目を mip 0 まで読んでから要求を止める = キャッシュになる(上限は既定で空きがある)。
		for (int32_t frame{ 0 }; frame < 200 && !allAtTop(cached); ++frame)
		{
			for (const TextureStreamer::Created& created : cached) { _streamer->RequestByScreenSize(created.srvIndex, full); }
			Frame();
		}
		ASSERT_TRUE(allAtTop(cached));
		for (int32_t frame{ 0 }; frame < 40; ++frame) { Frame(); } // 追い出してよい待ちを過ぎる
		ASSERT_TRUE(allAtTop(cached)) << "前提: 空きがある間はキャッシュとして残る";
		// 上限を今の常駐ちょうどにする = 2 組目を読むには、1 組目を同じだけ落とす必要がある。
		const uint64_t fullBytes{ _streamer->GetStats().residentBytes };
		char poolText[32]{};
		std::snprintf(poolText, sizeof(poolText), "%.4f", static_cast<double>(fullBytes) / (1024.0 * 1024.0));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", reinterpret_cast<const char8_t*>(poolText)));
		uint32_t frames{ 0 };
		for (; frames < 400u && !allAtTop(wanted); ++frames)
		{
			for (const TextureStreamer::Created& created : wanted) { _streamer->RequestByScreenSize(created.srvIndex, full); }
			Frame();
		}
		const uint32_t steps{ _streamer->GetTextureState(wanted[0].srvIndex).firstPackedMip }; // 読む mip の段数(1 フレームに 1 段)
		std::printf("[EvictionKeepsUp] %u 枚を mip 0 まで読むのに %u フレーム(段数 %u)\n", kGroup, frames, steps);
		EXPECT_TRUE(allAtTop(wanted));
		// 正常時は 19〜20 フレーム(1 フレームに 1 段 + 落としたタイルが空くまでと転送の完了待ち)。追い出しを 1 フレーム 4 枚に絞ると
		// 36 フレーム(= この上限で落ちる)。
		EXPECT_LE(frames, steps * 2u + 20u) << "キャッシュの追い出しが読み込みに追いついていない(" << frames << " フレーム)";
		EXPECT_LE(_streamer->GetStats().residentBytes, fullBytes) << "上限を超えて読んだ";
	}

	TEST_F(TextureStreamerTest, UnneededMipsStayCachedUntilThePoolNeedsRoom)
	{
		test::ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropDelayFrames", u8"0"));
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const auto create = [&](const char8_t* name)
			{
				return _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize, .mipCount = kMips,
					.format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = name });
			};
		const TextureStreamer::Created older{ create(u8"CacheOlder") };
		const TextureStreamer::Created newer{ create(u8"CacheNewer") };
		const TextureStreamer::Created wanted{ create(u8"CacheWanted") };
		ASSERT_TRUE(older.texture.IsValid() && newer.texture.IsValid() && wanted.texture.IsValid());
		const auto mipOf = [&](const TextureStreamer::Created& created) { return static_cast<uint32_t>(_streamer->GetTextureState(created.srvIndex).residentTopMip); };
		const float full{ static_cast<float>(kSize) };
		// older と newer を mip 0 まで読む(wanted はまだ要求しない = mip tail)。
		for (int32_t frame{ 0 }; frame < 96 && (mipOf(older) > 0 || mipOf(newer) > 0); ++frame)
		{
			_streamer->RequestByScreenSize(older.srvIndex, full);
			_streamer->RequestByScreenSize(newer.srvIndex, full);
			Frame();
		}
		ASSERT_EQ(mipOf(older) + mipOf(newer), 0u);
		const uint64_t twoFullBytes{ _streamer->GetStats().residentBytes };

		// older の要求を先に止め、少し後に newer も止める。上限(既定 1000 MB)に空きがあるので、どちらも落ちない。
		for (int32_t frame{ 0 }; frame < 20; ++frame)
		{
			_streamer->RequestByScreenSize(newer.srvIndex, full);
			Frame();
		}
		for (int32_t frame{ 0 }; frame < 20; ++frame)
		{
			Frame();
		}
		EXPECT_EQ(mipOf(older), 0u) << "空きがあるのに落とした";
		EXPECT_EQ(mipOf(newer), 0u) << "空きがあるのに落とした";
		{
			const TextureStreamer::Stats stats{ _streamer->GetStats() };
			EXPECT_TRUE(stats.keepCachedMips);
			EXPECT_GT(stats.cachedBytes, 0u);
			EXPECT_EQ(stats.residentBytes, twoFullBytes);
			EXPECT_EQ(stats.unsettledTextures, 0u) << "キャッシュは待っても落ちない = 落ち着いている";
		}

		// 上限を「今の常駐 + mip 0 の半分」にして wanted を要求する: 場所が要るので、要らなくなってから長い older から落ちる。
		char poolText[32]{};
		std::snprintf(poolText, sizeof(poolText), "%.4f", static_cast<double>(twoFullBytes + 32ull * rhi::ReservedTileSizeInBytes) / (1024.0 * 1024.0));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", reinterpret_cast<const char8_t*>(poolText)));
		for (int32_t frame{ 0 }; frame < 96 && mipOf(wanted) > 0; ++frame)
		{
			_streamer->RequestByScreenSize(wanted.srvIndex, full);
			Frame();
		}
		EXPECT_EQ(mipOf(wanted), 0u) << "キャッシュを落として読めるはず";
		EXPECT_GT(mipOf(older), 0u) << "要らなくなってから長い方が先に落ちる";
		EXPECT_GE(mipOf(older), mipOf(newer));
		EXPECT_LE(_streamer->GetStats().residentBytes, twoFullBytes + 32ull * rhi::ReservedTileSizeInBytes);

		// 残さない設定: 要求の無い older / newer は(遅延 0 なので)mip tail まで落ちる。
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropCachedMips", u8"1"));
		const uint32_t tailMip{ _streamer->GetTextureState(older.srvIndex).firstPackedMip };
		for (int32_t frame{ 0 }; frame < 64; ++frame)
		{
			_streamer->RequestByScreenSize(wanted.srvIndex, full);
			Frame();
		}
		EXPECT_EQ(mipOf(older), tailMip);
		EXPECT_EQ(mipOf(newer), tailMip);
		EXPECT_EQ(mipOf(wanted), 0u);
		EXPECT_FALSE(_streamer->GetStats().keepCachedMips);
		EXPECT_EQ(_streamer->GetStats().cachedBytes, 0u);

		_streamer->Release(older.texture);
		_streamer->Release(newer.texture);
		_streamer->Release(wanted.texture);
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
	}

	// 上限を後から下げる: 落ちるのは「収めた目標より細かい分」だけ(大きい順に片端から落とさない)。上限は待たずに守る。
	TEST_F(TextureStreamerTest, LoweringPoolLimitDropsOnlyDownToTheFittedTargets)
	{
		test::ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.DropDelayFrames", u8"100000"));
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const auto create = [&](const char8_t* name)
			{
				return _streamer->TryCreate(TextureStreamer::CreateDesc{ .width = kSize, .height = kSize, .mipCount = kMips,
					.format = rhi::TextureFormat::R8G8B8A8_Unorm, .pixels = pixels, .debugName = name });
			};
		const TextureStreamer::Created most{ create(u8"LowerMost") };
		const TextureStreamer::Created middle{ create(u8"LowerMiddle") };
		const TextureStreamer::Created least{ create(u8"LowerLeast") };
		ASSERT_TRUE(most.texture.IsValid() && middle.texture.IsValid() && least.texture.IsValid());
		const auto requestAll = [&]
			{
				_streamer->RequestByScreenSize(most.srvIndex, static_cast<float>(kSize) * 1.3f);
				_streamer->RequestByScreenSize(middle.srvIndex, static_cast<float>(kSize));
				_streamer->RequestByScreenSize(least.srvIndex, static_cast<float>(kSize) * 0.75f);
			};
		const auto mipOf = [&](const TextureStreamer::Created& created) { return static_cast<uint32_t>(_streamer->GetTextureState(created.srvIndex).residentTopMip); };
		for (int32_t frame{ 0 }; frame < 96 && (mipOf(most) > 0 || mipOf(middle) > 0 || mipOf(least) > 0); ++frame)
		{
			requestAll();
			Frame();
		}
		ASSERT_EQ(mipOf(most) + mipOf(middle) + mipOf(least), 0u) << "上限なしで全部 mip 0 まで読めるはず";
		const uint64_t fullBytes{ _streamer->GetStats().residentBytes };

		// 上限を 1 枚の mip 0 ぶん下げる: least の mip 0 だけがすぐ落ちる。most / middle は 1 段も落ちない。
		char poolText[32]{};
		std::snprintf(poolText, sizeof(poolText), "%.4f", static_cast<double>(fullBytes - 64ull * rhi::ReservedTileSizeInBytes) / (1024.0 * 1024.0));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", reinterpret_cast<const char8_t*>(poolText)));
		uint32_t dropped{ 0 };
		for (int32_t frame{ 0 }; frame < 8; ++frame)
		{
			requestAll();
			Frame();
			dropped += _streamer->GetStats().mipsDroppedLastFrame;
			EXPECT_EQ(mipOf(most), 0u) << "収めた目標どおりの mip を落とした";
			EXPECT_EQ(mipOf(middle), 0u) << "収めた目標どおりの mip を落とした";
		}
		EXPECT_EQ(mipOf(least), 1u) << "上限を超えたまま待っている";
		EXPECT_EQ(dropped, 1u);
		EXPECT_LE(_streamer->GetStats().residentBytes, fullBytes - 64ull * rhi::ReservedTileSizeInBytes);
		EXPECT_EQ(_streamer->GetStats().budgetLimitedTextures, 1u);

		_streamer->Release(most.texture);
		_streamer->Release(middle.texture);
		_streamer->Release(least.texture);
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
	}

	// mip 固定の診断(r.Streaming.ForceTopMip)は上限より優先する: 上限がどれだけ小さくても指定の mip まで読み、目標を粗くしない。
	TEST_F(TextureStreamerTest, ForceTopMipIgnoresThePoolLimit)
	{
		test::ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.PoolSizeMB", u8"0.01"));
		ASSERT_TRUE(cvars.Set(u8"r.Streaming.ForceTopMip", u8"0"));
		const std::vector<std::byte> pixels{ MakeMipChain() };
		const TextureStreamer::Created created{ Create(pixels, kSize, kMips) };
		ASSERT_TRUE(created.texture.IsValid());
		for (int32_t frame{ 0 }; frame < 96 && _streamer->GetTextureState(created.srvIndex).residentTopMip > 0; ++frame)
		{
			Frame(); // 見積もりの要求は出さない(mip は固定)
		}
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u) << "上限で読み込みが止まった";
		Frame();
		EXPECT_EQ(_streamer->GetTextureState(created.srvIndex).residentTopMip, 0u) << "読んだ後に上限で落とした";
		const TextureStreamer::Stats stats{ _streamer->GetStats() };
		EXPECT_EQ(stats.budgetLimitedTextures, 0u);
		EXPECT_EQ(stats.unsettledTextures, 0u) << "目標に届かないまま(撮影の待ち合わせが終わらない)";
		_streamer->Release(created.texture);
		for (uint32_t frame{ 0 }; frame < rhi::MaxFramesInFlight + 2; ++frame)
		{
			Frame();
		}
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
			test::ScopedCVars tinyPool{}; // 予算超過でも落とさない
			ASSERT_TRUE(tinyPool.Set(u8"r.Streaming.PoolSizeMB", u8"0.01"));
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
		// 有効へ戻す = 通常の管理(要求が無いので落ちていく。キャッシュを残さない設定で見る)。
		test::ScopedCVars dropCached{};
		ASSERT_TRUE(dropCached.Set(u8"r.Streaming.DropCachedMips", u8"1"));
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
