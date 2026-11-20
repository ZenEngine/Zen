#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/VideoMemoryBreakdown.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/PipelineLibraryStore.h>
#include <ZnRhi/HandlePool.h>
#include <ZnRhi/RetireQueue.h>
#include <ZnRhi/Null/CommandQueueNull.h>
#include <cstdint>
#include <memory>
#include <ZnCore/Containers/Span.h>
#include <vector>

namespace zen::rhi
{
	class CommandContextNull;
	class SwapChainNull;

	/**
	* Null RHI のデバイス。GPU を一切触らないダミー実装。
	*
	* D3D12 バックエンドと同じ公開サーフェスを no-op で再現し、ヘッドレス(GPU 無し)環境で
	* エンジン全体の build/link/起動を成立させるためのもの(Linux クロスや CI 用)。
	*
	* 「クラッシュさせない」ための最小限の実体だけ持つ:
	*  - リソースはハンドルプールにスロットだけ確保し、Desc を保持する(GetTextureDesc 等が有効値を返す)。
	*  - Upload/Readback バッファと AllocateTransient は実 CPU メモリを返す(呼び出し側の memcpy が安全)。
	* それ以外(コマンド記録・同期・タイムスタンプ)は値だけ返す no-op。
	*/
	class ZNRHI_API DeviceNull final
	{
	public:
		DeviceNull();
		~DeviceNull();

		DeviceNull(const DeviceNull&) = delete;
		DeviceNull& operator=(const DeviceNull&) = delete;

		ResultCode Init(const DeviceDesc& desc);

		//------------------------------------------------------------------
		// フレームライフサイクル
		//------------------------------------------------------------------

		void BeginFrame();
		void EndFrame() {}
		/** 現在のフレーム番号(DeviceD3D12 と同じ契約)。 */
		[[nodiscard]] uint64_t FrameCount() const noexcept { return _frameCount; }

		/** ビデオメモリ状況(DeviceD3D12 と同じ契約。Null は常に不明 = 予算に反応する側は何もしない)。 */
		[[nodiscard]] const VideoMemoryStatus& GetVideoMemoryStatus() const noexcept { return _videoMemoryStatus; }
		/** 用途別内訳(Null は GPU メモリを持たないので空)。 */
		[[nodiscard]] VideoMemoryBreakdown CollectVideoMemoryBreakdown(uint32_t /*topTextureCount*/ = 0) const { return VideoMemoryBreakdown{}; }
		void LogVideoMemoryStatistics(uint32_t /*topTextureCount*/ = 0) const {}

		//------------------------------------------------------------------
		// リソース
		//------------------------------------------------------------------

		[[nodiscard]] TextureHandle CreateTexture(const TextureCreateDesc& desc);
		[[nodiscard]] TextureHandle CreateTexture(const TextureCreateDesc& desc, HeapHandle heap, uint64_t offsetInBytes);
		void DestroyTexture(TextureHandle handle);

		[[nodiscard]] HeapHandle CreateHeap(uint64_t sizeInBytes, ResidencyPriority priority = ResidencyPriority::Normal,
			const char8_t* debugName = nullptr);
		void DestroyHeap(HeapHandle handle);

		[[nodiscard]] MemoryRequirements GetTextureMemoryRequirements(const TextureDesc& desc) const;

		[[nodiscard]] BufferHandle CreateBuffer(const BufferDesc& desc);
		void DestroyBuffer(BufferHandle handle);

		[[nodiscard]] PipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDesc& desc);
		[[nodiscard]] PipelineHandle CreateMeshPipeline(const MeshPipelineDesc& desc);
		[[nodiscard]] PipelineHandle CreateComputePipeline(const ComputePipelineDesc& desc);
		void DestroyPipeline(PipelineHandle handle);

		//------------------------------------------------------------------
		// 動的サンプラ(スロットだけ確保。index はダミー)
		//------------------------------------------------------------------

		[[nodiscard]] SamplerHandle CreateSampler(const SamplerDesc& desc);
		void DestroySampler(SamplerHandle handle);
		[[nodiscard]] DescriptorIndex GetSamplerIndex(SamplerHandle handle) const { return _samplers.Get(handle).index; }
		[[nodiscard]] const SamplerDesc& GetSamplerDesc(SamplerHandle handle) const { return _samplers.Get(handle).desc; }

		//------------------------------------------------------------------
		// 遅延コールバック(器は D3D12 と同じ RetireCallbackQueue。GPU が無いので完了判定は常に真 =
		// 次の BeginFrame / WaitIdle で呼ばれる。D3D12 と同じ「登録直後には呼ばれない」タイミング契約を保つ)
		//------------------------------------------------------------------

		void DeferUntilRetired(GpuRetireCallback callback)
		{
			_retireCallbacks.Push(RetireFences{}, std::move(callback));
		}

		//------------------------------------------------------------------
		// レイトレース加速構造(no-op: 非対応として振る舞う)
		//------------------------------------------------------------------

		[[nodiscard]] bool SupportsRayTracing() const noexcept { return false; }

		// Sampler Feedback(no-op: 非対応として振る舞う)
		[[nodiscard]] bool SupportsSamplerFeedback() const noexcept { return false; }
		[[nodiscard]] SamplerFeedbackHandle CreateSamplerFeedback(const SamplerFeedbackDesc&) { return SamplerFeedbackHandle{}; }
		void DestroySamplerFeedback(SamplerFeedbackHandle) {}
		[[nodiscard]] DescriptorIndex GetSamplerFeedbackUavIndex(SamplerFeedbackHandle) const { return InvalidBindlessIndex; }
		void GetSamplerFeedbackResolvedSize(SamplerFeedbackHandle, uint32_t& outWidth, uint32_t& outHeight) const { outWidth = 0; outHeight = 0; }
		/** Null バックエンドにアダプタは無い(名前だけ "Null")。 */
		/** Null は PSO を作らないので PipelineLibrary は常に無効。 */
		[[nodiscard]] PipelineLibraryStats GetPipelineLibraryStats() const noexcept { return {}; }

		[[nodiscard]] const AdapterInfo& GetAdapterInfo() const noexcept
		{
			static const AdapterInfo info{ .name = u8"Null" };
			return info;
		}
		[[nodiscard]] bool SupportsInt64Atomics() const noexcept { return false; }
		[[nodiscard]] AccelStructHandle CreateBlas(const BlasDesc&) { return {}; }
		// 予約テクスチャ(Null は通常のテクスチャで代用し、マップは何もしない)。
		[[nodiscard]] TextureHandle CreateReservedTexture(const TextureCreateDesc& desc) { return CreateTexture(desc); }
		[[nodiscard]] const ReservedTextureTiling& GetReservedTextureTiling(TextureHandle) const { return _nullTiling; }
		[[nodiscard]] HeapHandle CreateTileHeap(uint64_t sizeInBytes, const char8_t* debugName = nullptr) { return CreateHeap(sizeInBytes, ResidencyPriority::Normal, debugName); }
		void UpdateReservedTextureMappings(CommandQueueType, TextureHandle, Span<const ReservedTileMapping>) {}
		void BindWellKnownBufferSrv(WellKnownSrv, BufferHandle) {}
		void ReleaseAccelStructScratch(AccelStructHandle) {}
		[[nodiscard]] uint64_t GetBlasCompactedSize(AccelStructHandle) const { return 0; }
		[[nodiscard]] AccelStructHandle CreateCompactedBlas(AccelStructHandle, const char8_t* = nullptr) { return {}; }
		[[nodiscard]] uint64_t GetAccelStructSizeBytes(AccelStructHandle) const { return 0; }
		[[nodiscard]] AccelStructHandle CreateTlas(const TlasDesc&) { return {}; }
		void DestroyAccelStruct(AccelStructHandle) {}
		[[nodiscard]] DescriptorIndex GetSrvIndex(AccelStructHandle) const { return InvalidBindlessIndex; }

		[[nodiscard]] const TextureDesc& GetTextureDesc(TextureHandle handle) const { return _textures.Get(handle).desc; }
		[[nodiscard]] const BufferDesc& GetBufferDesc(BufferHandle handle) const { return _buffers.Get(handle).desc; }

		[[nodiscard]] DescriptorIndex GetSrvIndex(TextureHandle handle) const { return _textures.Get(handle).srvIndex; }
		/** ビュー指定付き SRV(no-op: viewDesc は無視してダミーの既定 index を返す)。 */
		[[nodiscard]] DescriptorIndex GetSrvIndex(TextureHandle handle, const TextureViewDesc&) const { return _textures.Get(handle).srvIndex; }
		[[nodiscard]] DescriptorIndex GetUavIndex(TextureHandle handle, uint32_t /*mipLevel*/ = 0) const { return _textures.Get(handle).uavIndex; }
		/** ビュー指定付き UAV(no-op: viewDesc は無視してダミーの既定 index を返す)。 */
		[[nodiscard]] DescriptorIndex GetUavIndex(TextureHandle handle, const TextureViewDesc&) const { return _textures.Get(handle).uavIndex; }
		[[nodiscard]] DescriptorIndex GetSrvIndex(BufferHandle handle) const { return _buffers.Get(handle).srvIndex; }
		[[nodiscard]] DescriptorIndex GetUavIndex(BufferHandle handle) const { return _buffers.Get(handle).uavIndex; }
		/** 範囲 SRV(Null は GPU を持たないので検証だけして 0 を返す。D3D12 版と同じ制約)。 */
		[[nodiscard]] DescriptorIndex CreateBufferRangeSrv(BufferHandle handle, uint64_t offsetBytes, uint64_t sizeBytes) const
		{
			const uint64_t bufferSize{ _buffers.Get(handle).desc.sizeInBytes };
			if ((offsetBytes % 16u) != 0 || (sizeBytes % 4u) != 0 || sizeBytes == 0 || sizeBytes / 4u > (1ull << 27)
				|| offsetBytes + sizeBytes > bufferSize)
			{
				return InvalidBindlessIndex;
			}
			return 0;
		}
		void ReleaseBufferRangeSrv(DescriptorIndex) const {}

		[[nodiscard]] GpuVirtualAddress GetGpuAddress(BufferHandle handle, uint64_t offsetBytes = 0) const { return _buffers.Get(handle).gpuAddress + offsetBytes; }
		[[nodiscard]] void* GetMappedAddress(BufferHandle handle) const { return _buffers.Get(handle).mappedAddress; }

		[[nodiscard]] TextureUploadLayout GetTextureUploadLayout(TextureHandle handle, uint32_t mipLevel) const;
		[[nodiscard]] TextureUploadLayout GetTextureUploadLayout(TextureHandle handle, const TextureCopyRegion& region) const;

		[[nodiscard]] TransientAllocation AllocateTransient(uint64_t sizeInBytes, uint64_t alignment = 256);

		//------------------------------------------------------------------
		// コマンド
		//------------------------------------------------------------------

		[[nodiscard]] CommandContextNull* AcquireContext(CommandQueueType queueType);
		void ReturnContext(CommandContextNull* context);

		[[nodiscard]] CommandQueueNull& GetQueue(CommandQueueType queueType) { return *_queues[static_cast<uint8_t>(queueType)]; }

		//------------------------------------------------------------------
		// 同期(GPU が無いので常に完了済み扱い)
		//------------------------------------------------------------------

		[[nodiscard]] bool IsComplete(SyncPoint) { return true; }
		void WaitCpu(SyncPoint) {}
		[[nodiscard]] bool IsSyncPointReached(SyncPoint) const { return true; }
		void WaitIdle() { DrainRetireCallbacks(); }
		/** 資源の持ち主のスレッドの受け渡し(DeviceD3D12 と同じ入口。Null は持ち主を確かめないので何もしない)。 */
		void TransferResourceOwnerToCurrentThread() noexcept {}
		void CheckDeviceRemoved() {}

		//------------------------------------------------------------------
		// GPU タイムスタンプ(常に空)
		//------------------------------------------------------------------

		[[nodiscard]] uint32_t AllocateTimestamp() { return 0; }
		void ResolveTimestamps(CommandContextNull&) {}
		[[nodiscard]] zen::Span<const uint64_t> GetCompletedTimestamps() const { return {}; }
		[[nodiscard]] uint64_t GetTimestampFrequency(CommandQueueType) const { return 1; }

		//------------------------------------------------------------------
		// スワップチェーン
		//------------------------------------------------------------------

		[[nodiscard]] std::unique_ptr<SwapChainNull> CreateSwapChain(const SwapChainDesc& desc);

		//------------------------------------------------------------------
		// 内部用
		//------------------------------------------------------------------

		[[nodiscard]] GpuProfilerBackend GetGpuProfilerBackend() const noexcept { return _gpuProfilerBackend; }

		/** スワップチェーンのバックバッファをテクスチャプールに登録する(SwapChainNull 用)。 */
		[[nodiscard]] TextureHandle RegisterBackBuffer(const TextureDesc& desc);

	private:
		struct TextureSlotNull final
		{
			TextureDesc desc{};
			DescriptorIndex srvIndex{ InvalidBindlessIndex };
			DescriptorIndex uavIndex{ InvalidBindlessIndex };
		};

		struct BufferSlotNull final
		{
			BufferDesc desc{};
			GpuVirtualAddress gpuAddress{ 0 };
			DescriptorIndex srvIndex{ InvalidBindlessIndex };
			DescriptorIndex uavIndex{ InvalidBindlessIndex };
			void* mappedAddress{ nullptr }; // Upload/Readback のとき実 CPU メモリ(所有)。
		};

		struct PipelineSlotNull final
		{
			bool isCompute{ false };
		};

		struct HeapSlotNull final
		{
			uint64_t sizeInBytes{ 0 };
		};

		struct SamplerSlotNull final
		{
			SamplerDesc desc{};
			DescriptorIndex index{ 0 };
		};

		THandlePool<TextureSlotNull, TextureHandle> _textures{};
		THandlePool<BufferSlotNull, BufferHandle> _buffers{};
		THandlePool<PipelineSlotNull, PipelineHandle> _pipelines{};
		THandlePool<HeapSlotNull, HeapHandle> _heaps{};
		THandlePool<SamplerSlotNull, SamplerHandle> _samplers{};

		std::unique_ptr<CommandQueueNull> _queues[static_cast<uint8_t>(CommandQueueType::Count)];

		std::vector<std::unique_ptr<CommandContextNull>> _allContexts{};
		std::vector<CommandContextNull*> _availableContexts[static_cast<uint8_t>(CommandQueueType::Count)];

		// AllocateTransient が返した実メモリ。フレームリングで遅延解放する(返したポインタは当該フレーム中有効)。
		std::vector<void*> _transientAllocations[MaxFramesInFlight];
		uint32_t _frameRingIndex{ 0 };
		uint64_t _frameCount{ 0 };
		VideoMemoryStatus _videoMemoryStatus{};
		ReservedTextureTiling _nullTiling{};
		uint64_t _nextDummyGpuAddress{ 0x1'0000 };

		GpuProfilerBackend _gpuProfilerBackend{ GpuProfilerBackend::None };

		RetireCallbackQueue _retireCallbacks{};
		void DrainRetireCallbacks() { _retireCallbacks.Drain([](const RetireFences&) { return true; }); }

		void FreeTransientRing(uint32_t ringIndex);
	};
}
