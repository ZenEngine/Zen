#include "RhiTestFixture.h"
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Memory/RefCountPtr.h>

#if defined(_WIN32)
#include <Windows.h>

#include <string>
#endif

namespace zen::test
{
	// デバイス生成と基本的なリソース生成/破棄が成立すること。
	TEST_F(RhiTest, CreateDevice)
	{
		// SetUpでデバイスが生成されている(できなければSKIP済み)。
		SUCCEED();
	}

#if defined(_WIN32)
	// 同梱の Agility SDK(exe 隣の .\D3D12\D3D12Core.dll)が読まれていること。D3D12 ローダーは EXE の
	// D3D12SDKVersion/D3D12SDKPath エクスポートしか見ないので、宣言が DLL 側にあると System32 の inbox 版に
	// 黙って落ちる(ZEN_IMPLEMENT_APPLICATION が EXE に宣言を持つ理由)。
	TEST_F(RhiTest, LoadsBundledAgilitySdkNextToExecutable)
	{
		const HMODULE core{ ::GetModuleHandleW(L"D3D12Core.dll") };
		ASSERT_NE(core, nullptr) << "D3D12Core.dll が読み込まれていない";

		wchar_t corePath[MAX_PATH]{};
		wchar_t exePath[MAX_PATH]{};
		ASSERT_NE(::GetModuleFileNameW(core, corePath, MAX_PATH), 0u);
		ASSERT_NE(::GetModuleFileNameW(nullptr, exePath, MAX_PATH), 0u);

		std::wstring expected{ exePath };
		expected.erase(expected.find_last_of(L'\\') + 1);
		expected += L"D3D12\\D3D12Core.dll";
		EXPECT_EQ(::CompareStringOrdinal(corePath, -1, expected.c_str(), -1, TRUE), CSTR_EQUAL)
			<< "読み込まれた D3D12Core: " << std::wstring{ corePath };
	}
#endif

#if defined(_WIN32) && ZEN_BUILD_DEBUG
	namespace
	{
		// D3D12 が実際にそのデバイスへ適用した検証・DRED の設定(作成時の要求ではなく結果)。
		[[nodiscard]] D3D12_DEVICE_FLAGS GetAppliedDeviceFlags(rhi::Device& device)
		{
			TRefCountPtr<ID3D12DeviceConfiguration> configuration{};
			if (FAILED(device.GetD3D12Device()->QueryInterface(IID_PPV_ARGS(configuration.GetInitAddress()))))
			{
				ADD_FAILURE() << "ID3D12DeviceConfiguration を取得できない";
				return D3D12_DEVICE_FLAG_NONE;
			}
			return configuration->GetDesc().Flags;
		}

		[[nodiscard]] bool HasFlag(const D3D12_DEVICE_FLAGS flags, const D3D12_DEVICE_FLAGS flag) noexcept
		{
			return (flags & flag) == flag;
		}

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateDeviceAt(const rhi::ValidationLevel level)
		{
			return rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = level, .rootSignature = TestRootSignatureDesc() });
		}
	}

	// 検証の設定はデバイスごとに閉じる。Full(デバッグレイヤ + GBV)のデバイスを作った後(生存中・破棄後とも)に
	// 弱いレベルで作ったデバイスへ設定が漏れると、同じプロセスでデバイスを作り直すテスト exe が数倍遅くなる。
	TEST(RhiDeviceValidation, LevelsApplyPerDeviceWithoutLeaking)
	{
		constexpr D3D12_DEVICE_FLAGS kDebugLayer{ D3D12_DEVICE_FLAG_DEBUG_LAYER_ENABLED };
		constexpr D3D12_DEVICE_FLAGS kGbv{ D3D12_DEVICE_FLAG_GPU_BASED_VALIDATION_ENABLED };
		constexpr D3D12_DEVICE_FLAGS kDred{ D3D12_DEVICE_FLAG_DRED_AUTO_BREADCRUMBS_ENABLED };

		std::unique_ptr<rhi::Device> full{ CreateDeviceAt(rhi::ValidationLevel::Full) };
		if (!full)
		{
			GTEST_SKIP() << "RHIデバイスを生成できません";
		}
		const D3D12_DEVICE_FLAGS fullFlags{ GetAppliedDeviceFlags(*full) };
		EXPECT_TRUE(HasFlag(fullFlags, kDebugLayer)) << "Full のデバイスにデバッグレイヤが無い";
		EXPECT_TRUE(HasFlag(fullFlags, kGbv)) << "Full のデバイスに GBV が無い";
		EXPECT_TRUE(HasFlag(fullFlags, kDred)) << "DRED(自動ブレッドクラム)が掛かっていない";

		{
			std::unique_ptr<rhi::Device> debugLayer{ CreateDeviceAt(rhi::ValidationLevel::DebugLayer) };
			ASSERT_NE(debugLayer, nullptr);
			const D3D12_DEVICE_FLAGS flags{ GetAppliedDeviceFlags(*debugLayer) };
			EXPECT_TRUE(HasFlag(flags, kDebugLayer)) << "DebugLayer のデバイスにデバッグレイヤが無い";
			EXPECT_FALSE(HasFlag(flags, kGbv)) << "Full のデバイスの生存中に作った DebugLayer のデバイスに GBV が掛かった";
		}
		{
			std::unique_ptr<rhi::Device> disabled{ CreateDeviceAt(rhi::ValidationLevel::Disabled) };
			ASSERT_NE(disabled, nullptr);
			const D3D12_DEVICE_FLAGS flags{ GetAppliedDeviceFlags(*disabled) };
			EXPECT_FALSE(HasFlag(flags, kDebugLayer)) << "Full のデバイスの生存中に作った Disabled のデバイスにデバッグレイヤが掛かった";
			EXPECT_FALSE(HasFlag(flags, kGbv)) << "Full のデバイスの生存中に作った Disabled のデバイスに GBV が掛かった";
			EXPECT_TRUE(HasFlag(flags, kDred)) << "DRED は検証レベルに関係なく掛かる";
		}

		full->WaitIdle();
		full.reset();
		std::unique_ptr<rhi::Device> disabled{ CreateDeviceAt(rhi::ValidationLevel::Disabled) };
		ASSERT_NE(disabled, nullptr);
		const D3D12_DEVICE_FLAGS flags{ GetAppliedDeviceFlags(*disabled) };
		EXPECT_FALSE(HasFlag(flags, kDebugLayer)) << "Full のデバイスの破棄後に作った Disabled のデバイスにデバッグレイヤが掛かった";
		EXPECT_FALSE(HasFlag(flags, kGbv)) << "Full のデバイスの破棄後に作った Disabled のデバイスに GBV が掛かった";
	}
#endif

	TEST_F(RhiTest, CreateAndDestroyTexture)
	{
		rhi::TextureCreateDesc desc{};
		desc.width = 64;
		desc.height = 64;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySource;
		desc.debugName = u8"DeviceTest.Texture";

		const rhi::TextureHandle texture{ Device().CreateTexture(desc) };
		ASSERT_TRUE(texture.IsValid());

		const rhi::TextureDesc& stored{ Device().GetTextureDesc(texture) };
		EXPECT_EQ(stored.width, 64u);
		EXPECT_EQ(stored.height, 64u);

		Device().DestroyTexture(texture);
	}

	// 常駐優先度 High のヒープ・GPU が書くテクスチャ(High プール経由)が作れて、Placed 配置もできること。
	TEST_F(RhiTest, ResidencyPriorityHeapAndGpuWrittenTextures)
	{
		const rhi::HeapHandle heap{ Device().CreateHeap(4ull * 1024 * 1024, rhi::ResidencyPriority::High, u8"DeviceTest.HighHeap") };
		ASSERT_TRUE(heap.IsValid());

		rhi::TextureCreateDesc desc{};
		desc.width = 64;
		desc.height = 64;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		desc.debugName = u8"DeviceTest.PlacedOnHighHeap";
		const rhi::TextureHandle placed{ Device().CreateTexture(desc, heap, 0) };
		ASSERT_TRUE(placed.IsValid());

		// RT / UAV / DSV / 読み取り専用(既定プール)の各経路。
		const rhi::TextureUsage usages[]
		{
			rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource,
			rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource,
			rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination,
		};
		for (const rhi::TextureUsage usage : usages)
		{
			desc.usage = usage;
			desc.debugName = u8"DeviceTest.PooledTexture";
			const rhi::TextureHandle texture{ Device().CreateTexture(desc) };
			ASSERT_TRUE(texture.IsValid());
			EXPECT_NE(Device().GetD3D12Resource(texture), nullptr);
			Device().DestroyTexture(texture);
		}

		rhi::TextureCreateDesc depthDesc{};
		depthDesc.width = 64;
		depthDesc.height = 64;
		depthDesc.format = rhi::TextureFormat::D32_Float;
		depthDesc.usage = rhi::TextureUsage::DepthStencil;
		depthDesc.debugName = u8"DeviceTest.PooledDepth";
		const rhi::TextureHandle depth{ Device().CreateTexture(depthDesc) };
		ASSERT_TRUE(depth.IsValid());
		Device().DestroyTexture(depth);

		Device().DestroyTexture(placed);
		Device().DestroyHeap(heap);
	}

	// 用途別内訳: 割当量は用途ごとに分かれ、エイリアス用ヒープ上の Placed は割当量に入らずヒープ量で数えられる。
	// mip を省いた場合の理論削減量は読み取り専用テクスチャだけに付き、1 段 < 2 段 < 全体。
	TEST_F(RhiTest, VideoMemoryBreakdownSeparatesCategoriesAndAliasingHeaps)
	{
		const rhi::VideoMemoryBreakdown before{ Device().CollectVideoMemoryBreakdown() };

		rhi::TextureCreateDesc readOnlyDesc{};
		readOnlyDesc.width = 1024;
		readOnlyDesc.height = 1024;
		readOnlyDesc.format = rhi::TextureFormat::Bc7Rgba_Unorm;
		readOnlyDesc.numMipLevels = 11;
		readOnlyDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		readOnlyDesc.debugName = u8"BreakdownTest.ReadOnly";
		const rhi::TextureHandle readOnly{ Device().CreateTexture(readOnlyDesc) };
		ASSERT_TRUE(readOnly.IsValid());

		rhi::TextureCreateDesc targetDesc{};
		targetDesc.width = 512;
		targetDesc.height = 512;
		targetDesc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		targetDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		targetDesc.debugName = u8"BreakdownTest.Target";
		const rhi::TextureHandle target{ Device().CreateTexture(targetDesc) };
		ASSERT_TRUE(target.IsValid());

		const rhi::BufferHandle buffer{ Device().CreateBuffer(rhi::BufferDesc{
			.sizeInBytes = 1024 * 1024, .usage = rhi::BufferUsage::ShaderResource, .memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"BreakdownTest.Buffer" }) };
		ASSERT_TRUE(buffer.IsValid());

		constexpr uint64_t heapSize{ 4ull * 1024 * 1024 };
		const rhi::HeapHandle heap{ Device().CreateHeap(heapSize, rhi::ResidencyPriority::High, u8"BreakdownTest.Heap") };
		ASSERT_TRUE(heap.IsValid());
		targetDesc.debugName = u8"BreakdownTest.Placed";
		const rhi::TextureHandle placed{ Device().CreateTexture(targetDesc, heap, 0) };
		ASSERT_TRUE(placed.IsValid());

		const rhi::VideoMemoryBreakdown after{ Device().CollectVideoMemoryBreakdown(64) };
		using Category = rhi::VideoMemoryCategory;
		EXPECT_EQ(after.Category(Category::ReadOnlyTexture).count, before.Category(Category::ReadOnlyTexture).count + 1);
		EXPECT_EQ(after.Category(Category::GpuWrittenTexture).count, before.Category(Category::GpuWrittenTexture).count + 1)
			<< "Placed テクスチャを割当量に数えた(エイリアス用ヒープと二重計上になる)";
		EXPECT_GE(after.Category(Category::Buffer).allocatedBytes, before.Category(Category::Buffer).allocatedBytes + 1024 * 1024);
		EXPECT_EQ(after.heaps.placedTextureCount, before.heaps.placedTextureCount + 1);
		EXPECT_EQ(after.heaps.aliasingHeapBytes, before.heaps.aliasingHeapBytes + heapSize);
		EXPECT_GE(after.heaps.gpuWrittenPoolBlockBytes, after.heaps.gpuWrittenPoolAllocatedBytes);
		EXPECT_GT(after.heaps.gpuWrittenPoolAllocatedBytes, 0u);

		const auto find = [&after](const char8_t* name) -> const rhi::VideoMemoryTextureEntry*
			{
				for (const rhi::VideoMemoryTextureEntry& entry : after.topTextures)
				{
					if (entry.name == String{ name })
					{
						return &entry;
					}
				}
				return nullptr;
			};
		const rhi::VideoMemoryTextureEntry* const readOnlyEntry{ find(u8"BreakdownTest.ReadOnly") };
		ASSERT_NE(readOnlyEntry, nullptr);
		EXPECT_EQ(readOnlyEntry->category, Category::ReadOnlyTexture);
		EXPECT_EQ(readOnlyEntry->numMipLevels, 11u);
		EXPECT_EQ(readOnlyEntry->format, rhi::TextureFormat::Bc7Rgba_Unorm);
		// 1024^2 の BC7(1 byte/texel)= mip0 が 1 MB。最上位 mip を省けば mip0 の分(全体の約 3/4)が減る。
		EXPECT_GT(readOnlyEntry->savingDropOneMip, readOnlyEntry->allocatedBytes / 2);
		EXPECT_LT(readOnlyEntry->savingDropOneMip, readOnlyEntry->allocatedBytes);
		EXPECT_GT(readOnlyEntry->savingDropTwoMips, readOnlyEntry->savingDropOneMip);
		EXPECT_GE(after.readOnlyTextureSavingDropOneMip, readOnlyEntry->savingDropOneMip);

		const rhi::VideoMemoryTextureEntry* const targetEntry{ find(u8"BreakdownTest.Target") };
		ASSERT_NE(targetEntry, nullptr);
		EXPECT_EQ(targetEntry->category, Category::GpuWrittenTexture);
		EXPECT_EQ(targetEntry->savingDropOneMip, 0u) << "RT はストリーミング対象外(削減量を付けない)";
		EXPECT_EQ(find(u8"BreakdownTest.Placed"), nullptr) << "Placed が上位テクスチャ(割当量)に出た";

		for (size_t index{ 1 }; index < after.topTextures.size(); ++index)
		{
			EXPECT_GE(after.topTextures[index - 1].allocatedBytes, after.topTextures[index].allocatedBytes);
		}

		Device().LogVideoMemoryStatistics(8); // 出力経路の通し確認(クラッシュしない)

		Device().DestroyTexture(placed);
		Device().DestroyHeap(heap);
		Device().DestroyBuffer(buffer);
		Device().DestroyTexture(target);
		Device().DestroyTexture(readOnly);
	}

	// BeginFrame 後はビデオメモリ状況(OS 予算・使用量)が確定している。
	TEST_F(RhiTest, VideoMemoryStatusKnownAfterBeginFrame)
	{
		Device().BeginFrame();
		const rhi::VideoMemoryStatus& status{ Device().GetVideoMemoryStatus() };
		EXPECT_TRUE(status.IsKnown());
		EXPECT_GT(status.usageBytes, 0u);
		Device().EndFrame();
	}

	// DeferUntilRetired: 投入済み GPU 作業の完了後(WaitIdle 内)に呼ばれ、登録直後には呼ばれない。
	TEST_F(RhiTest, DeferUntilRetiredRunsAfterGpuCompletion)
	{
		// 何か GPU 作業を投入しておく(フェンス値を進める)。
		SubmitAndWait(rhi::CommandQueueType::Graphics, [](rhi::CommandContext&) {});

		int callCount{ 0 };
		int* const counter{ &callCount };
		Device().DeferUntilRetired([counter] { ++*counter; });
		EXPECT_EQ(callCount, 0);

		// 複数登録は登録順に呼ばれる。
		int order[2]{ -1, -1 };
		int* const orderPtr{ order };
		Device().DeferUntilRetired([orderPtr, counter] { orderPtr[0] = (*counter)++; });
		Device().DeferUntilRetired([orderPtr, counter] { orderPtr[1] = (*counter)++; });

		Device().WaitIdle();
		EXPECT_EQ(callCount, 3);
		EXPECT_EQ(order[0], 1);
		EXPECT_EQ(order[1], 2);

		// 空のコールバックは無視される(クラッシュしない)。
		Device().DeferUntilRetired(rhi::GpuRetireCallback{});
		Device().WaitIdle();
	}

	// 開いている(未提出の)コンテキストがある間に登録した回収は、そのコンテキストの提出が完了するまで
	// 回収されない(以前は「提出済みの最後のフェンス」で判定され、記録中の参照を守れなかった穴の回帰テスト)。
	TEST_F(RhiTest, DeferUntilRetiredWaitsForOpenContextSubmission)
	{
		// 先に何か提出して、提出済みフェンスが「完了済み」の状態を作る。
		SubmitAndWait(rhi::CommandQueueType::Graphics, [](rhi::CommandContext&) {});

		rhi::CommandContext* open{ Device().AcquireContext(rhi::CommandQueueType::Graphics) };
		int callCount{ 0 };
		int* const counter{ &callCount };
		Device().DeferUntilRetired([counter] { ++*counter; });

		// 未提出のまま BeginFrame(遅延破棄処理を走らせる)→ まだ呼ばれない(リタイア値 = 次の Signal 値)。
		Device().BeginFrame();
		EXPECT_EQ(callCount, 0);

		// 提出して完了を待つ → 回収される。
		rhi::CommandContext* contexts[]{ open };
		Device().WaitCpu(Device().GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
		Device().WaitIdle();
		EXPECT_EQ(callCount, 1);
	}

	// 回収リングの成長と FIFO: 多数の破棄を積んでも順序どおりに全件回収され、リークもクラッシュもしない。
	TEST_F(RhiTest, RetireRingGrowsAndDrainsInOrder)
	{
		std::vector<int> order;
		order.reserve(300);
		std::vector<int>* const orderPtr{ &order };
		for (int i{ 0 }; i < 300; ++i)
		{
			const rhi::BufferHandle buffer{ Device().CreateBuffer({ .sizeInBytes = 256,
				.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::UnorderedAccess }) };
			Device().DestroyBuffer(buffer); // 資源項目リング(リソース + SRV + UAV = 3 件/回)
			Device().DeferUntilRetired([orderPtr, i] { orderPtr->push_back(i); });
		}
		Device().WaitIdle();
		ASSERT_EQ(order.size(), 300u);
		for (int i{ 0 }; i < 300; ++i)
		{
			EXPECT_EQ(order[static_cast<size_t>(i)], i);
		}
	}

	// 型付きトランジェント配列: CPU ポインタは要素型、GPU VA は整列、count と SizeInBytes が一致。
	TEST_F(RhiTest, AllocateTransientArrayTyped)
	{
		struct Item { float position[3]; uint32_t id; };
		static_assert(sizeof(Item) == 16);

		const rhi::TTransientArray<Item> items{ rhi::AllocateTransientArray<Item>(Device(), 5) };
		ASSERT_TRUE(items.IsValid());
		EXPECT_EQ(items.count, 5u);
		EXPECT_EQ(items.SizeInBytes(), 80u);
		EXPECT_EQ(items.gpu % 16, 0u);
		EXPECT_EQ(items.GpuAddressOf(2), items.gpu + 32);
		EXPECT_NE(items.srvIndex, rhi::InvalidBindlessIndex);
		for (uint32_t i{ 0 }; i < items.count; ++i)
		{
			items[i].id = i;
		}
		EXPECT_EQ(items.cpu[4].id, 4u);

		// 型無し表現へ戻せる(既存 API との橋渡し)。
		const rhi::TransientAllocation raw{ items.AsAllocation() };
		EXPECT_EQ(raw.cpuAddress, static_cast<void*>(items.cpu));
		EXPECT_EQ(raw.gpuAddress, items.gpu);
		EXPECT_EQ(raw.offsetInBytes, items.offsetInBytes);

		// root CBV 用に 256 整列を要求できる。
		const rhi::TTransientArray<Item> constants{ rhi::AllocateTransientArray<Item>(Device(), 1, 256) };
		EXPECT_EQ(constants.gpu % 256, 0u);
	}

	TEST_F(RhiTest, NativeResourceAccessors)
	{
		// アップスケーラ SDK 等の外部ライブラリ向け: ハンドル → ID3D12Resource(所有は RHI のまま)と、宣言アクセス → レイアウト。
		rhi::TextureCreateDesc desc{};
		desc.width = 64;
		desc.height = 32;
		desc.format = rhi::TextureFormat::R8G8B8A8_Unorm;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::RenderTarget;
		const rhi::TextureHandle texture{ Device().CreateTexture(desc) };
		ID3D12Resource* const native{ Device().GetD3D12Resource(texture) };
		ASSERT_NE(native, nullptr);
		const D3D12_RESOURCE_DESC nativeDesc{ native->GetDesc() };
		EXPECT_EQ(nativeDesc.Width, 64u);
		EXPECT_EQ(nativeDesc.Height, 32u);

		rhi::BufferDesc bufferDesc{};
		bufferDesc.sizeInBytes = 256;
		bufferDesc.usage = rhi::BufferUsage::ShaderResource;
		const rhi::BufferHandle buffer{ Device().CreateBuffer(bufferDesc) };
		ID3D12Resource* const nativeBuffer{ Device().GetD3D12Resource(buffer) };
		ASSERT_NE(nativeBuffer, nullptr);
		EXPECT_EQ(nativeBuffer->GetDesc().Width, 256u);

		EXPECT_EQ(rhi::Device::GetD3D12BarrierLayout(rhi::PipelineAccess::Rtv), D3D12_BARRIER_LAYOUT_RENDER_TARGET);
		EXPECT_EQ(rhi::Device::GetD3D12BarrierLayout(rhi::PipelineAccess::UavCompute), D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS);
		EXPECT_EQ(rhi::Device::GetD3D12BarrierLayout(rhi::PipelineAccess::Undefined), D3D12_BARRIER_LAYOUT_UNDEFINED);

		Device().DestroyBuffer(buffer);
		Device().DestroyTexture(texture);
	}

	TEST_F(RhiTest, EmptySubmit)
	{
		// 空のコマンドコンテキストのサブミットが正常に完了すること。
		SubmitAndWait(rhi::CommandQueueType::Graphics, [](rhi::CommandContext&) {});
		SUCCEED();
	}

	// @thirdparty Begin - agfx
	// アダプタ情報のドライバ版数が空でないことの検査は agfx の src/agfx/agfx_tests/tests/test_device_info_driver_version.cpp を基に移植した
	// (名前・ID・メモリ量・ベンダー判定の検査は Zen で足したもの)。
	// Copyright 2026 Amélie Heinrich
	// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: Engine/Sources/RhiTests/Golden/LICENSE
	// 実機(ソフトウェアでない)アダプタは名前・ID・ドライバ版数・専用 VRAM を報告する(不具合報告と GPU ごとの切り分けの材料)。
	TEST_F(RhiTest, AdapterInfoReportsNameAndDriverVersion)
	{
		const rhi::AdapterInfo& info{ Device().GetAdapterInfo() };
		EXPECT_NE(info.name[0], u8'\0') << "アダプタ名が空";
		EXPECT_NE(info.vendorId, 0u);
		EXPECT_NE(info.deviceId, 0u);
		EXPECT_EQ(info.vendor, rhi::GpuVendorFromId(info.vendorId));
		EXPECT_NE(info.vendor, rhi::GpuVendor::Microsoft) << "ソフトウェアアダプタ(WARP)は使わない設計";
		EXPECT_TRUE(info.HasDriverVersion()) << "ドライバ版数が取れていない";
		EXPECT_GT(info.dedicatedVideoMemoryBytes + info.sharedSystemMemoryBytes, 0u);
		if (info.vendor == rhi::GpuVendor::Nvidia)
		{
			// Windows の a.b.c.d から作る NVIDIA の表示版数は 3 桁.2 桁(例 576.02 → 57602)。
			EXPECT_GE(info.NvidiaDisplayVersionTimes100(), 10000u);
			EXPECT_LT(info.NvidiaDisplayVersionTimes100(), 100000u);
		}
	}
	// @thirdparty End - agfx

	// NVIDIA の表示版数の換算(3 番目の下 1 桁 + 4 番目)と、NVIDIA 以外・不明は 0。
	TEST(RhiAdapterInfo, NvidiaDisplayVersion)
	{
		rhi::AdapterInfo info{};
		info.vendor = rhi::GpuVendor::Nvidia;
		info.driverVersion[0] = 32;
		info.driverVersion[1] = 0;
		info.driverVersion[2] = 15;
		info.driverVersion[3] = 7602;
		EXPECT_EQ(info.NvidiaDisplayVersionTimes100(), 57602u);
		info.vendor = rhi::GpuVendor::Amd;
		EXPECT_EQ(info.NvidiaDisplayVersionTimes100(), 0u);
		EXPECT_EQ(rhi::AdapterInfo{}.NvidiaDisplayVersionTimes100(), 0u);
		EXPECT_EQ(rhi::GpuVendorFromId(0x10DE), rhi::GpuVendor::Nvidia);
		EXPECT_EQ(rhi::GpuVendorFromId(0x1002), rhi::GpuVendor::Amd);
		EXPECT_EQ(rhi::GpuVendorFromId(0x8086), rhi::GpuVendor::Intel);
		EXPECT_EQ(rhi::GpuVendorFromId(0x1234), rhi::GpuVendor::Unknown);
	}
}
