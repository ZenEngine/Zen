#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/PipelineLibraryStore.h>
#include <ZnRhi/PipelineDescHash.h>
#include <ZnRhi/HandlePool.h>
#include <ZnRhi/RetireQueue.h>
#include <ZnRhi/VideoMemoryBreakdown.h>
#include <ZnRhi/D3D12/DescriptorAllocatorD3D12.h>
#include <ZnRhi/D3D12/CommandQueueD3D12.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnCore/Strings/String.h>
#include <string>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <D3D12MemAlloc.h>
#include <memory>
#include <ZnCore/Containers/Span.h>
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

// TracyのGPUプロファイリングコンテキスト。前方宣言のみ(TRACY_ENABLE時に実体が定義される)。
namespace tracy
{
	class D3D12QueueCtx;
}

namespace zen::rhi
{
	class CommandContextD3D12;
	class SwapChainD3D12;
	class DeviceD3D12;

	// bindless ヒープの容量(BindlessResourceCapacity / BindlessSamplerCapacity)は RhiTypes.h(全バックエンド共通)。

	/**
	* 1フレームに書けるGPUタイムスタンプの最大数(パス境界 ×2)。複数ビューポート(4 分割+
	* プレビュー窓等)はフルパイプラインが窓数ぶん走るため余裕を持たせる。満杯時は
	* AllocateTimestamp が InvalidTimestampIndex を返し計測だけがスキップされる(クラッシュしない)。
	*/
	inline constexpr uint32_t MaxTimestampsPerFrame = 2048;

	/** Sampler Feedback(MinMip)マップのスロット。 */
	struct SamplerFeedbackSlotD3D12 final
	{
		TRefCountPtr<ID3D12Resource> resource{};
		TRefCountPtr<D3D12MA::Allocation> allocation{};
		TRefCountPtr<ID3D12DescriptorHeap> clearHeap{}; // ClearUnorderedAccessViewUint が要る CPU 専用ディスクリプタ(1 個)
		TextureHandle pairedTexture{};
		uint32_t uavIndex{ InvalidBindlessIndex };
		uint32_t resolvedWidth{ 0 };  // デコード後(R8_UINT)の寸法 = ceil(対の幅 / 領域幅)
		uint32_t resolvedHeight{ 0 };
	};

	struct TextureSlotD3D12 final
	{
		TRefCountPtr<ID3D12Resource> resource{};
		/// D3D12MA の確保(CreateTexture(desc) 経路のみ。Placed/スワップチェーン登録のテクスチャは null)。
		TRefCountPtr<D3D12MA::Allocation> allocation{};
		TextureDesc desc{};
		DescriptorIndex srvIndex{ InvalidBindlessIndex };
		std::vector<DescriptorIndex> uavIndices{};   /// ミップごとのUAVインデックス(全 slice)。
		/// 既定以外の SRV ビュー(正規化済み TextureViewDesc → DescriptorIndex)。既定ビューは含めない。
		std::vector<std::pair<TextureViewDesc, DescriptorIndex>> srvViews{};
		/// 既定(per-mip 全 slice)以外の UAV ビュー(正規化済み TextureViewDesc → DescriptorIndex)。
		std::vector<std::pair<TextureViewDesc, DescriptorIndex>> uavViews{};
		std::vector<CpuDescriptor> rtvs{};    /// ミップごとのRTV(全 slice)。
		std::vector<CpuDescriptor> dsvs{};    /// ミップごとのDSV(全 slice)。
		std::vector<CpuDescriptor> readOnlyDsvs{}; /// ミップごとの読み取り専用DSV(深度テストのみのパス用)。
		/// 既定(全 slice)以外の RTV/DSV ビュー(mip+slice 範囲指定。cube 面ラスタ等)。
		std::vector<std::pair<TextureViewDesc, CpuDescriptor>> rtvViews{};
		std::vector<std::pair<TextureViewDesc, CpuDescriptor>> dsvViews{};
		std::vector<std::pair<TextureViewDesc, CpuDescriptor>> readOnlyDsvViews{};
		/// エイリアス用ヒープ(CreateHeap)上の Placed テクスチャか(用途別内訳で二重計上しないための印)。
		bool placedOnAliasingHeap{ false };
		/// 予約(タイル)テクスチャ(CreateReservedTexture)。タイル構成と、今マップしているタイル数。
		bool reserved{ false };
		ReservedTextureTiling tiling{};
		uint32_t mappedTileCount{ 0 };
	};

	struct BufferSlotD3D12 final
	{
		TRefCountPtr<ID3D12Resource> resource{};
		TRefCountPtr<D3D12MA::Allocation> allocation{}; /// D3D12MA の確保(resource と一緒に解放する)。
		BufferDesc desc{};
		GpuVirtualAddress gpuAddress{ 0 };
		DescriptorIndex srvIndex{ InvalidBindlessIndex };
		DescriptorIndex uavIndex{ InvalidBindlessIndex };
		void* mappedAddress{ nullptr };
		/** トランジェントアロケータのチャンク登録スロット(所有はアロケータ側。DestroyBuffer 不可)。 */
		bool transientChunk{ false };
	};

	/**
	* PSO の種別。Mesh は graphics ルート(SetGraphicsRoot*)を使うが、**IA が存在しない**ので
	* SetPipeline で IASetPrimitiveTopology を呼んではならない(トポロジはメッシュシェーダが宣言する)。
	*/
	enum class PipelineKind : uint8_t
	{
		Graphics = 0,
		Compute,
		Mesh,
	};

	struct PipelineSlotD3D12 final
	{
		TRefCountPtr<ID3D12PipelineState> pipelineState{};
		D3D_PRIMITIVE_TOPOLOGY topology{ D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST }; // Graphics のみ有効
		PipelineKind kind{ PipelineKind::Graphics };
	};

	struct HeapSlotD3D12 final
	{
		TRefCountPtr<ID3D12Heap> heap{};
		uint64_t sizeInBytes{ 0 };
		bool tileHeap{ false }; // 予約テクスチャのタイル置き場(CreateTileHeap)。エイリアス用ではない
	};

	/** 動的サンプラのスロット。bindless サンプラヒープの 1 index を所有する(D3D12 オブジェクトは無い)。 */
	struct SamplerSlotD3D12 final
	{
		SamplerDesc desc{};
		DescriptorIndex index{ InvalidBindlessIndex };
	};

	/** レイトレース加速構造(BLAS/TLAS)のスロット。生成時にサイズ確定+バッファ確保し、ビルドは CommandContext。 */
	struct AccelStructSlotD3D12 final
	{
		TRefCountPtr<ID3D12Resource> result{};   // 加速構造本体(RAYTRACING_ACCELERATION_STRUCTURE フラグ)
		TRefCountPtr<ID3D12Resource> scratch{};  // ビルド用スクラッチ(保持=再ビルド可能)
		TRefCountPtr<D3D12MA::Allocation> resultAllocation{};  // D3D12MA の確保(result と一緒に解放する)
		TRefCountPtr<D3D12MA::Allocation> scratchAllocation{}; // 同上(scratch)
		GpuVirtualAddress resultVa{ 0 };
		GpuVirtualAddress scratchVa{ 0 };
		std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{}; // BLAS: 生成時に解決した VA 入り
		uint32_t maxInstances{ 0 };              // TLAS のみ >0
		bool isTlas{ false };
		bool allowUpdate{ false };               // BLAS: BlasDesc::allowUpdate(UpdateBlas 可。scratch は更新用の大きさも満たす)
		uint32_t compactionQuery{ 0xFFFFFFFFu };  // BLAS: 圧縮後サイズの書き込み先(Device のクエリ領域の番号。無効 = コンパクションしない)
		uint64_t resultSizeBytes{ 0 };            // 本体バッファの大きさ(統計/テスト用)
		DescriptorIndex srvIndex{ InvalidBindlessIndex }; // TLAS のみ(RayQuery 用 bindless SRV)
	};

	/**
	* フレームリング1スロット分のトランジェント(upload)アロケータ(UPLOAD ヒープ。
	* 毎ドローの定数など、当該フレームの GPU 完了までしか生きないデータ用)。
	* Allocate は**複数の記録スレッドから並列に呼べる**(RenderGraph の並列コマンド記録が
	* パス定数 upload に使うための機能要求): チャンク内は offset の CAS で確保し、
	* チャンク追加(稀)のみ mutex。Reset/ReleaseAll は単一スレッド(フレーム境界)前提。
	*/
	class TransientAllocatorD3D12 final
	{
	public:
		/** 実使用量の統計(縮小/分離ポリシー導入の判断材料。フレーム境界の単一スレッドで読むこと)。 */
		struct Stats final
		{
			uint64_t reservedBytes{ 0 };  // 確保済みチャンク合計(reset では減らない)
			uint64_t highWaterBytes{ 0 }; // Reset 時点の使用量の過去最大
			uint32_t chunkCount{ 0 };
		};

		TransientAllocatorD3D12() = default;
		TransientAllocatorD3D12(const TransientAllocatorD3D12&) = delete;
		TransientAllocatorD3D12& operator=(const TransientAllocatorD3D12&) = delete;

		TransientAllocation Allocate(DeviceD3D12& device, uint64_t sizeInBytes, uint64_t alignment);
		void Reset();
		void ReleaseAll();
		[[nodiscard]] Stats GetStats() const;

	private:
		struct Chunk final
		{
			TRefCountPtr<ID3D12Resource> resource{};
			TRefCountPtr<D3D12MA::Allocation> allocation{}; // D3D12MA の確保(resource と一緒に解放する)
			uint8_t* cpuBase{ nullptr };
			GpuVirtualAddress gpuBase{ 0 };
			uint64_t size{ 0 };
			std::atomic<uint64_t> offset{ 0 }; // CAS 確保(並列 Allocate)
			/** チャンク全体のraw SRV。デバイス生存中は解放しない。 */
			DescriptorIndex srvIndex{ InvalidBindlessIndex };
			/** チャンクのバッファハンドル(コピー元として使う。デバイス生存中は解放しない)。 */
			BufferHandle buffer{};
		};
		// 並列 Allocate 中でも既存チャンク参照が無効化されないよう、固定スロット+公開カウントで持つ
		// (成長は mutex 下で末尾に追加し、カウントを release 公開。読みは acquire)。
		static constexpr size_t kMaxChunks{ 64 };
		std::array<std::unique_ptr<Chunk>, kMaxChunks> _chunks{};
		std::atomic<uint32_t> _chunkCount{ 0 };
		std::mutex _growthMutex{};
		uint64_t _highWaterBytes{ 0 }; // Reset(単一スレッド)で更新
	};

	/**
	* D3D12デバイス。リソースの生成/破棄、キュー、フレームライフサイクルを司る。
	*
	* スレッディングモデル:
	* - Create/Destroy/AcquireContext/Submit/BeginFrame/EndFrameは単一スレッド(レンダースレッド)前提。
	* - 並列化されるのはCommandContextへのコマンド記録のみ(1コンテキスト=1スレッド)。
	* - 記録スレッドから呼べるのは AllocateTransient / AllocateTimestamp(内部同期済み)と、
	*   生成済み view/descriptor の読み取り getter のみ。**view の遅延生成(GetSrvIndex 等の初回)は
	*   不可**=記録前に単一スレッドで解決しておくこと(RenderGraph は Execute 冒頭で全ビューを実体化する)。
	*
	* 破棄は明示的(DestroyTexture等)。内部でGPUのフェンス完了まで遅延解放されるため、
	* 「投入済みのフレームで使用中のリソース」をそのまま破棄してよい。
	*/
	class ZNRHI_API DeviceD3D12 final
	{
	public:
		DeviceD3D12(TRefCountPtr<IDXGIFactory6> factory, TRefCountPtr<IDXGIAdapter3> adapter);
		~DeviceD3D12();

		DeviceD3D12(const DeviceD3D12&) = delete;
		DeviceD3D12& operator=(const DeviceD3D12&) = delete;

		/** deviceFactory が非 null ならそこから作る(検証設定をこのデバイスに閉じる)。null ならプロセス全体の設定で作る。 */
		ResultCode Init(const DeviceDesc& desc, ID3D12DeviceFactory* deviceFactory);

		//------------------------------------------------------------------
		// フレームライフサイクル
		//------------------------------------------------------------------

		/**
		* フレーム開始。MaxFramesInFlightフレーム前のGPU完了を待機し、
		* トランジェントアロケータのリセットと遅延破棄の処理を行う。
		*/
		void BeginFrame();

		/** フレーム終了。全キューにSignalを発行し、このフレームのGPU作業を追跡可能にする。 */
		void EndFrame();

		/**
		* 現在のフレーム番号(BeginFrame ごとに +1)。BeginFrame(N) は N-MaxFramesInFlight の GPU 完了を
		* 待つので、フレーム F で GPU に読ませた CPU 可視バッファは F+MaxFramesInFlight 以降で再利用できる
		* (TGpuUploadArray のスロット回収がこの契約を使う)。
		*/
		[[nodiscard]] uint64_t FrameCount() const noexcept { return _frameCount; }

		/**
		* ローカル(専用)ビデオメモリの OS 割当予算と現在使用量[bytes]を取得する。false = 取得不可。
		* Budget は他プロセスの VRAM 使用に応じて OS が動的に縮める値(物理 VRAM 量ではない)。
		* 使用量 > 予算 になると OS がリソースをシステムメモリへ退避し著しく低速化する。stats/警告用。
		* 値は D3D12MA の Budget(内部で IDXGIAdapter3::QueryVideoMemoryInfo を BeginFrame 周期で更新)から取る。
		*/
		[[nodiscard]] bool QueryLocalVideoMemory(uint64_t& outBudgetBytes, uint64_t& outUsageBytes) const;

		/**
		* 今フレームのビデオメモリ状況(BeginFrame で 1 回確定した値)。予算に反応する側(内部解像度の自動制限など)は
		* これを読む。OS の予算変更通知(RegisterVideoMemoryBudgetChangeNotificationEvent)を受けたフレームは
		* DXGI を直接照会した最新値になり、budgetChangeCount が進む。
		*/
		[[nodiscard]] const VideoMemoryStatus& GetVideoMemoryStatus() const noexcept { return _videoMemoryStatus; }

		/**
		* 用途別の内訳を集める(割当量とヒープ量を分けて。VideoMemoryBreakdown の説明を参照)。
		* topTextureCount > 0 なら割当量の大きいテクスチャをその件数まで、mip を省いた場合の理論削減量つきで返す。
		* 全スロットと全ブロックを走査するので毎フレームは避ける。
		*/
		[[nodiscard]] VideoMemoryBreakdown CollectVideoMemoryBreakdown(uint32_t topTextureCount = 0) const;

		/**
		* GPU メモリ統計(予算・用途別の割当量・ヒープ量・トランジェントリング、topTextureCount > 0 なら上位テクスチャ)を
		* LogRhiMemory へ Info で出力する。予算超過の警告時に自動で呼ばれるほか、任意のタイミングで呼んでよい
		* (コンソール `gpu.memory [N]`)。毎フレームは避ける。
		*/
		void LogVideoMemoryStatistics(uint32_t topTextureCount = 0) const;

		//------------------------------------------------------------------
		// リソース
		//------------------------------------------------------------------

		[[nodiscard]] TextureHandle CreateTexture(const TextureCreateDesc& desc);
		void DestroyTexture(TextureHandle handle);

		//------------------------------------------------------------------
		// ヒープとPlacedリソース(メモリエイリアシング用)
		//------------------------------------------------------------------

		/**
		* GPUオンリーのヒープを作成する。全リソースタイプを配置可能(ResourceHeapTier2前提)。
		* 用途フラグの無いヒープなので OS は中身を知らない。RT/UAV を置くなら priority = High を渡すこと。
		*/
		[[nodiscard]] HeapHandle CreateHeap(uint64_t sizeInBytes, ResidencyPriority priority = ResidencyPriority::Normal,
			const char8_t* debugName = nullptr);
		void DestroyHeap(HeapHandle handle);

		//------------------------------------------------------------------
		// 予約(タイル)テクスチャ — テクスチャストリーミング用
		//------------------------------------------------------------------

		/**
		* 予約テクスチャを作る(仮想アドレスだけ確保し、メモリは UpdateReservedTextureMappings で mip 単位に割り当てる)。
		* 2D・配列 1・シェーダ読み取り専用(RT/深度/UAV 不可)。SRV の bindless index は生存中ずっと同じ
		* (mip を足し引きしても変わらない)。作った直後はどの mip もマップされていない(読み出しは 0)。
		* **同時アクセスのテクスチャ = レイアウトは COMMON 固定**: TextureLayoutBarrier を使わない。コピーは
		* どのキュー(コピーキューを含む)からでも書け、読み取りもどのキューからでもできる。キュー間の順序はフェンス
		* (SyncPoint / WaitGpu)で取り、同じキュー内のコピー→読み取りはグローバルバリアで取る。
		*/
		[[nodiscard]] TextureHandle CreateReservedTexture(const TextureCreateDesc& desc);

		/**
		* 既知の固定番号(WellKnownSrv)にバッファの raw SRV を書く。シェーダはその番号を定数で読む。
		* 起動時に 1 回だけ結び、GPU が読みうる間は差し替えない。buffer の寿命は結んだ側が保証する
		* (破棄する前に BindWellKnownBufferSrv(slot, {}) で null に戻すこと)。
		*/
		void BindWellKnownBufferSrv(WellKnownSrv slot, BufferHandle buffer);
		/** 予約テクスチャのタイル構成。 */
		[[nodiscard]] const ReservedTextureTiling& GetReservedTextureTiling(TextureHandle handle) const;
		/** 予約テクスチャのタイル置き場になるヒープ(sizeInBytes は ReservedTileSizeInBytes の倍数)。 */
		[[nodiscard]] HeapHandle CreateTileHeap(uint64_t sizeInBytes, const char8_t* debugName = nullptr);
		/**
		* マップを更新する(queue の上で、この後に提出するコマンドリストより前に効く)。
		* マップしたばかりのタイルの中身は未定義なので、読ませる前にコピーで埋めること。
		* アンマップは、その mip を読みうる GPU 作業が完了してから行うこと(呼び出し側の責務)。
		*/
		void UpdateReservedTextureMappings(CommandQueueType queue, TextureHandle texture, Span<const ReservedTileMapping> mappings);

		[[nodiscard]] MemoryRequirements GetTextureMemoryRequirements(const TextureDesc& desc) const;

		/**
		* ヒープ内の指定オフセットにテクスチャを配置生成する。
		* 同じ範囲に複数のリソースを時分割で配置できる(エイリアシング)。
		* エイリアスしたリソースの最初の使用時は、TextureBarrierのdiscardで有効化すること。
		*/
		[[nodiscard]] TextureHandle CreateTexture(const TextureCreateDesc& desc, HeapHandle heap, uint64_t offsetInBytes);

		[[nodiscard]] BufferHandle CreateBuffer(const BufferDesc& desc);
		void DestroyBuffer(BufferHandle handle);

		[[nodiscard]] PipelineHandle CreateGraphicsPipeline(const GraphicsPipelineDesc& desc);
		/** メッシュシェーダ(+ 任意のアンプリフィケーションシェーダ)の PSO。IA は存在しない。 */
		[[nodiscard]] PipelineHandle CreateMeshPipeline(const MeshPipelineDesc& desc);
		[[nodiscard]] PipelineHandle CreateComputePipeline(const ComputePipelineDesc& desc);
		void DestroyPipeline(PipelineHandle handle);

		//------------------------------------------------------------------
		// 動的サンプラ(bindless サンプラヒープ)
		//------------------------------------------------------------------

		/** サンプラ記述子をヒープへ書き、そのスロットをハンドルで返す。容量超過(BindlessSamplerCapacity)は無効ハンドル。 */
		[[nodiscard]] SamplerHandle CreateSampler(const SamplerDesc& desc);
		/** スロットを遅延解放する(投入済みフレームが参照中でも呼んでよい)。 */
		void DestroySampler(SamplerHandle handle);
		/** シェーダが SamplerDescriptorHeap[] で引く index。 */
		[[nodiscard]] DescriptorIndex GetSamplerIndex(SamplerHandle handle) const { return _samplers.Get(handle).index; }
		[[nodiscard]] const SamplerDesc& GetSamplerDesc(SamplerHandle handle) const { return _samplers.Get(handle).desc; }

		//------------------------------------------------------------------
		// 遅延コールバック
		//------------------------------------------------------------------

		/**
		* 「現時点までに投入済みの全キューの GPU 作業」が完了した後に callback を呼ぶ。
		* 呼ばれるのは BeginFrame(フレーム境界の遅延破棄処理)または WaitIdle の中、資源所有スレッド上。
		* RHI 外の資源(サブアロケータのブロック・外部 SDK オブジェクト等)の回収を GPU 完了へ揃える用。
		*/
		void DeferUntilRetired(GpuRetireCallback callback);

		//------------------------------------------------------------------
		// レイトレース加速構造(インライン RayQuery 用。DXR Tier 1.1)
		//------------------------------------------------------------------

		/** インラインレイトレース(RayQuery)が使えるか。false のとき CreateBlas/CreateTlas は無効ハンドルを返す。 */
		[[nodiscard]] bool SupportsRayTracing() const noexcept { return _supportsRayTracing; }

		//------------------------------------------------------------------
		// Sampler Feedback(MinMip。D3D12_SAMPLER_FEEDBACK_TIER_0_9 以上)
		//------------------------------------------------------------------

		/** Sampler Feedback が使えるか。false のとき CreateSamplerFeedback は無効ハンドルを返す。 */
		[[nodiscard]] bool SupportsSamplerFeedback() const noexcept { return _supportsSamplerFeedback; }

		/**
		* 対のテクスチャ用の MinMip フィードバックマップを作る(UNORDERED_ACCESS レイアウト・内容は未定義 = 使う前に
		* CommandContext::ClearSamplerFeedback)。シェーダは GetSamplerFeedbackUavIndex を
		* FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> として引き、WriteSamplerFeedbackGrad / Level で書く。
		*/
		[[nodiscard]] SamplerFeedbackHandle CreateSamplerFeedback(const SamplerFeedbackDesc& desc);
		void DestroySamplerFeedback(SamplerFeedbackHandle handle);
		[[nodiscard]] DescriptorIndex GetSamplerFeedbackUavIndex(SamplerFeedbackHandle handle) const { return _samplerFeedbacks.Get(handle).uavIndex; }
		/** デコード先(R8_UINT テクスチャ)に要る寸法。値 = その領域で触れた最も細かい mip(0xFF = 触れていない)。 */
		void GetSamplerFeedbackResolvedSize(SamplerFeedbackHandle handle, uint32_t& outWidth, uint32_t& outHeight) const
		{
			const SamplerFeedbackSlotD3D12& slot{ _samplerFeedbacks.Get(handle) };
			outWidth = slot.resolvedWidth;
			outHeight = slot.resolvedHeight;
		}
		[[nodiscard]] SamplerFeedbackSlotD3D12& GetSamplerFeedbackSlot(SamplerFeedbackHandle handle) { return _samplerFeedbacks.Get(handle); }

		/** デバイスを作ったアダプタ(GPU 名・ベンダー・ドライバ版数・メモリ量)。Init で確定する。 */
		[[nodiscard]] const AdapterInfo& GetAdapterInfo() const noexcept { return _adapterInfo; }

		/**
		* シェーダの 64bit 整数アトミック(InterlockedMax64 等)が使えるか。VisBuffer の
		* ソフトウェアラスタ(depth|payload を 64bit InterlockedMax で合成)の前提機能。
		* bindless 一本化のため、descriptor heap 経由リソースへの保証(OPTIONS11)まで
		* 揃って初めて true(typed/groupshared のみの部分対応は false)。
		*/
		[[nodiscard]] bool SupportsInt64Atomics() const noexcept { return _supportsInt64Atomics; }

		/**
		* BLAS を生成する(プレビルド情報でサイズを確定し、結果+スクラッチのバッファを確保する)。
		* 頂点/インデックスバッファの GPU VA を生成時に解決して保持するため、ビルドまでに
		* 該当バッファを破棄しないこと。実ビルドは CommandContext::BuildBlas。
		*/
		[[nodiscard]] AccelStructHandle CreateBlas(const BlasDesc& desc);

		/** TLAS を生成する(maxInstances でサイズ確定)。実ビルドは CommandContext::BuildTlas。 */
		[[nodiscard]] AccelStructHandle CreateTlas(const TlasDesc& desc);

		void DestroyAccelStruct(AccelStructHandle handle);

		/**
		* ビルド用 scratch を解放する(GPU 完了まで遅延)。一度ビルドしたら作り直さない BLAS はこれで scratch を返す
		* (保持したままだと BLAS 本体と同程度の VRAM を使い続ける)。**ビルドを記録したフレームが終わってから**呼ぶこと
		* (記録前/提出前に呼ぶと、GPU が使う前に解放されうる)。以後の再ビルドは不可(BuildBlas が assert)。
		* 無効ハンドル・解放済みは何もしない。
		*/
		void ReleaseAccelStructScratch(AccelStructHandle handle);

		/**
		* BlasDesc::allowCompaction の BLAS の圧縮後サイズ(バイト)。ビルドを GPU が終えるまでは 0
		* (毎フレーム問い合わせてよい。値は GPU のビルドが readback へ書いたもので、非 0 になったら確定)。
		*/
		[[nodiscard]] uint64_t GetBlasCompactedSize(AccelStructHandle handle) const;
		/**
		* source の圧縮後サイズの BLAS を新しく作る(GetBlasCompactedSize が非 0 のときだけ有効なハンドルを返す)。
		* 中身は CommandContext::CopyBlasCompacted で source からコピーする。作り直し・更新はできない(scratch を持たない)。
		* source は呼び出し側が、コピーを記録したフレームが終わってから破棄する。
		*/
		[[nodiscard]] AccelStructHandle CreateCompactedBlas(AccelStructHandle source, const char8_t* debugName = nullptr);
		/** 加速構造の本体バッファの大きさ(バイト。統計/テスト用)。 */
		[[nodiscard]] uint64_t GetAccelStructSizeBytes(AccelStructHandle handle) const { return _accelStructs.Get(handle).resultSizeBytes; }
		/** 内部用(CommandContext): 圧縮後サイズのクエリ領域(UAV)と readback。 */
		[[nodiscard]] GpuVirtualAddress GetCompactionQueryAddress(uint32_t query) const;
		[[nodiscard]] ID3D12Resource* GetCompactionQueryBuffer() const noexcept { return _compactionQuery.Get(); }
		[[nodiscard]] ID3D12Resource* GetCompactionReadbackBuffer() const noexcept { return _compactionReadback.Get(); }

		/** TLAS の bindless SRV(シェーダの RayQuery が RaytracingAccelerationStructure として引く)。 */
		[[nodiscard]] DescriptorIndex GetSrvIndex(AccelStructHandle handle) const { return _accelStructs.Get(handle).srvIndex; }

		[[nodiscard]] const TextureDesc& GetTextureDesc(TextureHandle handle) const { return _textures.Get(handle).desc; }
		[[nodiscard]] const BufferDesc& GetBufferDesc(BufferHandle handle) const { return _buffers.Get(handle).desc; }

		/** bindlessディスクリプタインデックス。シェーダにはルート定数で渡す。 */
		[[nodiscard]] DescriptorIndex GetSrvIndex(TextureHandle handle) const { return _textures.Get(handle).srvIndex; }

		/**
		* ビュー指定付き SRV(GetOrCreate)。desc を正規化し、既定ビューと一致すれば既定 index を返す。
		* 生成したビューはテクスチャスロットにキャッシュされ、DestroyTexture の遅延解放で回収される。
		*/
		[[nodiscard]] DescriptorIndex GetSrvIndex(TextureHandle handle, const TextureViewDesc& viewDesc);
		[[nodiscard]] DescriptorIndex GetUavIndex(TextureHandle handle, uint32_t mipLevel = 0) const { return _textures.Get(handle).uavIndices[mipLevel]; }

		/**
		* ビュー指定付き UAV(GetOrCreate)。UAV は単一 mip(正規化後 mipCount==1 を要求)。slice 範囲指定可。
		* 既定(全 slice)の要求は per-mip の既定 index を返す。キャッシュ寿命は SRV ビューと同じ。
		*/
		[[nodiscard]] DescriptorIndex GetUavIndex(TextureHandle handle, const TextureViewDesc& viewDesc);

		/**
		* RTV/DSV の CPU ディスクリプタ(GetOrCreate)。sliceCount 0 = firstSlice から残り全部。
		* 既定(全 slice)は生成済みの per-mip ディスクリプタを返す。BeginRendering が使う内部向け API。
		*/
		[[nodiscard]] CpuDescriptor GetRtvDescriptor(TextureHandle handle, uint8_t mipLevel, uint16_t firstSlice, uint16_t sliceCount);
		[[nodiscard]] CpuDescriptor GetDsvDescriptor(TextureHandle handle, uint8_t mipLevel, uint16_t firstSlice, uint16_t sliceCount, bool readOnly);
		[[nodiscard]] DescriptorIndex GetSrvIndex(BufferHandle handle) const { return _buffers.Get(handle).srvIndex; }
		[[nodiscard]] DescriptorIndex GetUavIndex(BufferHandle handle) const { return _buffers.Get(handle).uavIndex; }

		/**
		* バッファの**一部範囲**の raw SRV(ByteAddressBuffer)を作り、bindless index を返す。シェーダから見た offset 0 が
		* バッファの offsetBytes になる(共有プールの中の区画を、単独のバッファと同じ読み方で渡す用。MeshStreaming.md §5.1)。
		* 制約(D3D12 の raw ビュー): offsetBytes は 16 の倍数、sizeBytes は 4 の倍数で 4 × 2^27 byte 以下、範囲はバッファ内、
		* バッファは ShaderResource usage。満たさなければ InvalidBindlessIndex(作らない)。
		* 寿命は呼び出し側が持つ: ReleaseBufferRangeSrv で返す(GPU が読み終えるフェンスの後に再利用される)。バッファより先に返すこと。
		*/
		[[nodiscard]] DescriptorIndex CreateBufferRangeSrv(BufferHandle handle, uint64_t offsetBytes, uint64_t sizeBytes);
		void ReleaseBufferRangeSrv(DescriptorIndex index);

		/** バッファの GPU 仮想アドレス。offsetBytes はバッファ内サブアロケーション(リング/ブロック割り当て)の先頭指定用。 */
		[[nodiscard]] GpuVirtualAddress GetGpuAddress(BufferHandle handle, uint64_t offsetBytes = 0) const
		{
			const BufferSlotD3D12& slot{ _buffers.Get(handle) };
			ZEN_EXPECTS(offsetBytes < slot.desc.sizeInBytes);
			return slot.gpuAddress + offsetBytes;
		}

		/** Upload/ReadbackバッファのCPUアドレス。生成時に永続マップされている。 */
		[[nodiscard]] void* GetMappedAddress(BufferHandle handle) const { return _buffers.Get(handle).mappedAddress; }

		/** テクスチャアップロード時にCPU側が用意すべきメモリレイアウトを返す。 */
		[[nodiscard]] TextureUploadLayout GetTextureUploadLayout(TextureHandle handle, uint32_t mipLevel) const;

		/**
		* 部分領域コピー(CommandContext::CopyBufferToTexture / CopyTextureToBuffer の region 版)で
		* バッファ側が取るべきレイアウト。複数スライスは slicePitchInBytes 間隔で並ぶ。
		*/
		[[nodiscard]] TextureUploadLayout GetTextureUploadLayout(TextureHandle handle, const TextureCopyRegion& region) const;

		/**
		* 現在のフレームのリングからトランジェントメモリを割り当てる。
		* 寿命はこのフレームのGPU完了まで。alignmentはCBVの要求に合わせてデフォルト256。
		*/
		[[nodiscard]] TransientAllocation AllocateTransient(uint64_t sizeInBytes, uint64_t alignment = 256);

		/** トランジェントリング全スロットの統計合算(reserved/chunk は合計、high-water は最大)。 */
		[[nodiscard]] TransientAllocatorD3D12::Stats GetTransientStats() const;

		//------------------------------------------------------------------
		// コマンド
		//------------------------------------------------------------------

		/** 記録可能な状態のコンテキストをプールから取得する。CommandQueueD3D12::Submitで返却される。 */
		[[nodiscard]] CommandContextD3D12* AcquireContext(CommandQueueType queueType);

		[[nodiscard]] CommandQueueD3D12& GetQueue(CommandQueueType queueType) { return *_queues[static_cast<uint8_t>(queueType)]; }

		//------------------------------------------------------------------
		// 同期
		//------------------------------------------------------------------

		[[nodiscard]] bool IsComplete(SyncPoint syncPoint);
		void WaitCpu(SyncPoint syncPoint);

		/** SyncPoint のフェンスが完了済みかを非ブロッキングで照会する(ページプールの回収判定等)。 */
		[[nodiscard]] bool IsSyncPointReached(SyncPoint syncPoint) { return GetQueue(syncPoint.queue).IsFenceComplete(syncPoint.fenceValue); }

		/**
		* 全キューのGPU完了をCPUで待機する。
		*
		* 契約: 戻った時点で遅延破棄キューは空になっており、これまでにDestroy*された
		* リソースは実際に解放されている(参照も手放している)。
		* SwapChainD3D12::Resizeはこの契約に依存している(ResizeBuffersは
		* バックバッファへのアプリ側参照が残っていると失敗するため)。
		*/
		void WaitIdle();

		/**
		* 資源の持ち主のスレッド(Create / Destroy / view の遅延生成を呼んでよい唯一のスレッド)を、**今のスレッド**へ移す。
		* sim と描画を重ねる時の受け渡し用: ゲームスレッドと描画の連鎖は同時にはデバイスを触らず(ゲームスレッドは同期点の頭で描画の完了を
		* 待つ)、触る側が交代するたびに、交代した側が呼ぶ。**前の持ち主がもう触っていないこと**は呼び手が保証する
		* (この関数は排他ではない。契約 = 「同時に 1 スレッド」は変わらない)。
		*/
		void TransferResourceOwnerToCurrentThread() noexcept;

		/**
		* デバイスロスト(TDR等)を検出した場合、DREDのブレッドクラム・ページフォルト情報から
		* クラッシュレポート(Saved/GpuCrashReport.txt)を書き出してプロセスを終了する。
		* 回復は試みない。BeginFrame/Present/Signal失敗時に自動で呼ばれる。
		*/
		void CheckDeviceRemoved();

		//------------------------------------------------------------------
		// GPUタイムスタンプ(フレームリングで遅延回収する)
		//------------------------------------------------------------------

		/** このフレーム用のタイムスタンプスロットを確保する(フレームローカルなインデックスを返す)。 */
		[[nodiscard]] uint32_t AllocateTimestamp();

		/** このフレームに書かれたタイムスタンプのReadbackバッファへの解決を記録する。Graphics/Computeのコンテキストで呼ぶこと。 */
		void ResolveTimestamps(CommandContextD3D12& context);

		/**
		* MaxFramesInFlightフレーム前に書かれたタイムスタンプ(GPUティック)を返す。
		* BeginFrameの後、このフレームの最初のAllocateTimestampより前に読むこと。
		*/
		[[nodiscard]] zen::Span<const uint64_t> GetCompletedTimestamps() const;

		/** タイムスタンプのティック→秒変換用の周波数(Hz)。書き込んだキューのものを使うこと。 */
		[[nodiscard]] uint64_t GetTimestampFrequency(CommandQueueType queue) const { return _timestampFrequencies[static_cast<uint8_t>(queue)]; }

		//------------------------------------------------------------------
		// スワップチェーン
		//------------------------------------------------------------------

		[[nodiscard]] std::unique_ptr<SwapChainD3D12> CreateSwapChain(const SwapChainDesc& desc);

		//------------------------------------------------------------------
		// 内部用
		//------------------------------------------------------------------

		[[nodiscard]] ID3D12Device10* GetD3D12Device() const noexcept { return _device.Get(); }

		/** PipelineLibrary(PSO バイナリの再利用)の統計。Docs/Design/PipelineLibrary.md。 */
		[[nodiscard]] PipelineLibraryStats GetPipelineLibraryStats() const noexcept { return _pipelineLibrary.stats; }
		/** GPU メモリアロケータ(D3D12MA)。committed 相当のリソース確保はすべてこれを通す(内部同期済み)。 */
		[[nodiscard]] D3D12MA::Allocator* GetAllocator() const noexcept { return _allocator.Get(); }

		//------------------------------------------------------------------
		// ネイティブ資源(アップスケーラ SDK(FSR/XeSS)等、D3D12 を直接叩く外部ライブラリ向け)
		//------------------------------------------------------------------
		/**
		* テクスチャ/バッファの ID3D12Resource。所有は RHI のまま(AddRef しない。ハンドルの寿命内でだけ有効)。
		* **レイアウト契約**: RenderGraph のパス内では、builder で宣言したアクセス(Read/Write/UseColorTarget…)に
		* 対応する enhanced barrier レイアウト(<see cref="GetD3D12BarrierLayout"/>)にある。外部コードが独自に
		* 遷移した場合は、パスを抜ける前に同じレイアウトへ戻すこと(RHI は宣言どおりのレイアウトを前提に次のバリアを引く)。
		* 旧来の D3D12_RESOURCE_STATES は使わない(デバイスは enhanced barriers 前提)。
		*/
		[[nodiscard]] ID3D12Resource* GetD3D12Resource(TextureHandle handle) const;
		[[nodiscard]] ID3D12Resource* GetD3D12Resource(BufferHandle handle) const;
		/** RHI のアクセス宣言 → enhanced barrier レイアウト(RenderGraph が引くバリアと同じ写像)。 */
		[[nodiscard]] static D3D12_BARRIER_LAYOUT GetD3D12BarrierLayout(PipelineAccess access);
		[[nodiscard]] IDXGIFactory6* GetDxgiFactory() const noexcept { return _factory.Get(); }

		void ClearValidationMessages();
		[[nodiscard]] std::vector<String> DrainValidationMessages();

		[[nodiscard]] TextureSlotD3D12& GetTextureSlot(TextureHandle handle) { return _textures.Get(handle); }
		[[nodiscard]] BufferSlotD3D12& GetBufferSlot(BufferHandle handle) { return _buffers.Get(handle); }
		[[nodiscard]] PipelineSlotD3D12& GetPipelineSlot(PipelineHandle handle) { return _pipelines.Get(handle); }
		[[nodiscard]] AccelStructSlotD3D12& GetAccelStructSlot(AccelStructHandle handle) { return _accelStructs.Get(handle); }

		[[nodiscard]] ID3D12RootSignature* GetGlobalRootSignature() const noexcept { return _globalRootSignature.Get(); }
		[[nodiscard]] uint32_t GetPushConstantDwords() const noexcept { return _pushConstantDwords; }
		[[nodiscard]] uint32_t GetRootCbvCount() const noexcept { return _rootCbvCount; }
		[[nodiscard]] BindlessHeapD3D12& GetBindlessResourceHeap() noexcept { return _bindlessResources; }
		[[nodiscard]] BindlessHeapD3D12& GetBindlessSamplerHeap() noexcept { return _bindlessSamplers; }
		[[nodiscard]] ID3D12CommandSignature* GetDrawIndirectSignature() const noexcept { return _drawIndirectSignature.Get(); }
		[[nodiscard]] ID3D12CommandSignature* GetDrawIndexedIndirectSignature() const noexcept { return _drawIndexedIndirectSignature.Get(); }
		[[nodiscard]] ID3D12CommandSignature* GetDispatchIndirectSignature() const noexcept { return _dispatchIndirectSignature.Get(); }
		[[nodiscard]] ID3D12CommandSignature* GetDispatchMeshIndirectSignature() const noexcept { return _dispatchMeshIndirectSignature.Get(); }

		/** このデバイスに選択されたGPUプロファイラのバックエンド(DeviceDesc由来)。 */
		[[nodiscard]] GpuProfilerBackend GetGpuProfilerBackend() const noexcept { return _gpuProfilerBackend; }

		/**
		* TracyのGPUプロファイリングコンテキスト。Tracyバックエンド選択時のみ非null。
		* 前方宣言のみ参照するためヘッダ依存は増えない(生成/破棄/利用はTracyD3D12.hppを引く側で行う)。
		*/
		[[nodiscard]] tracy::D3D12QueueCtx* GetGpuProfilingContext() const noexcept { return _gpuProfilingContext; }

		[[nodiscard]] ID3D12QueryHeap* GetTimestampQueryHeap() const noexcept { return _timestampQueryHeap.Get(); }
		[[nodiscard]] uint32_t GetTimestampGlobalIndex(uint32_t frameLocalIndex) const noexcept { return _frameRingIndex * MaxTimestampsPerFrame + frameLocalIndex; }

		/** スワップチェーンのバックバッファをテクスチャプールに登録する(SwapChainD3D12用)。 */
		[[nodiscard]] TextureHandle RegisterSwapChainTexture(ID3D12Resource* resource, TextureFormat format);

		/** トランジェントチャンクをバッファハンドルとして登録する(TransientAllocatorD3D12 用。所有はチャンク側)。 */
		[[nodiscard]] BufferHandle RegisterTransientChunk(ID3D12Resource* resource, uint64_t sizeInBytes, DescriptorIndex srvIndex, void* mappedAddress);

		void ReturnContext(CommandContextD3D12* context);

	private:
		ResultCode CreateGlobalRootSignature(const GlobalRootSignatureDesc& desc);
		ResultCode CreateIndirectSignatures();
		void CreateTextureViews(TextureSlotD3D12& slot);
		void ProcessDeferredReleases();
		TextureHandle RegisterTexture(TRefCountPtr<ID3D12Resource>&& resource, const TextureDesc& desc);
		[[noreturn]] void ReportDeviceRemovedAndAbort(HRESULT removedReason);

		TRefCountPtr<IDXGIFactory6> _factory{};
		TRefCountPtr<IDXGIAdapter3> _adapter{};
		AdapterInfo _adapterInfo{};
		TRefCountPtr<ID3D12Device10> _device{};
		/**
		* D3D12MA アロケータ。全スロット/遅延解放/トランジェントより**前**に宣言する = それらより後に破棄される
		* (Allocation は Allocator より先に解放されなければならない)。
		*/
		TRefCountPtr<D3D12MA::Allocator> _allocator{};
		/**
		* RT/DSV/UAV テクスチャ用の常駐優先度 High のプール(既定プールには優先度を指定できないため分ける)。
		* スロット/遅延解放より前・アロケータより後に宣言する = 中の Allocation より後、アロケータより先に破棄される。
		*/
		TRefCountPtr<D3D12MA::Pool> _gpuWrittenTexturePool{};

		std::unique_ptr<CommandQueueD3D12> _queues[static_cast<uint8_t>(CommandQueueType::Count)];

		THandlePool<TextureSlotD3D12, TextureHandle> _textures{};
		THandlePool<BufferSlotD3D12, BufferHandle> _buffers{};
		THandlePool<PipelineSlotD3D12, PipelineHandle> _pipelines{};

		/**
		* PSO バイナリの保存・再利用(ID3D12PipelineLibrary1。Docs/Design/PipelineLibrary.md)。
		* library に渡した bytes(initialData)はライブラリの寿命中有効でなければならない(D3D12 の契約)ので一緒に持つ。
		* created = このデバイスで新しく作って Store した PSO(破棄時に store へ合流させるために ID3D12PipelineState を保持)。
		*/
		struct PipelineLibraryState final
		{
			PipelineLibraryStore* store{ nullptr };
			TRefCountPtr<ID3D12PipelineLibrary1> library{};
			TArray<std::byte> initialData{};
			uint64_t loadedGeneration{ 0 };
			uint64_t nameSalt{ 0 }; // ルートシグネチャ + 検証フラグ(名前に混ぜる)
			struct Created final { std::wstring name; TRefCountPtr<ID3D12PipelineState> pipelineState; };
			std::vector<Created> created{};
			PipelineLibraryStats stats{};
		};
		PipelineLibraryState _pipelineLibrary{};
		void InitPipelineLibrary(const DeviceDesc& desc);
		void WriteBackPipelineLibrary();
		/** library から name の PSO を読む(当たれば true)。loader は Load* を呼ぶ関数。 */
		template<typename TLoad>
		bool LoadPipelineFromLibrary(const wchar_t* name, TLoad&& loader, TRefCountPtr<ID3D12PipelineState>& outState);
		void StorePipelineToLibrary(const wchar_t* name, ID3D12PipelineState* state, const char8_t* debugName);
		[[nodiscard]] std::wstring MakePipelineLibraryName(const PipelineDescHash& hash) const;
		THandlePool<HeapSlotD3D12, HeapHandle> _heaps{};
		THandlePool<AccelStructSlotD3D12, AccelStructHandle> _accelStructs{};
		THandlePool<SamplerSlotD3D12, SamplerHandle> _samplers{};
		THandlePool<SamplerFeedbackSlotD3D12, SamplerFeedbackHandle> _samplerFeedbacks{};
		bool _supportsRayTracing{ false };   // DXR Tier 1.1(インライン RayQuery)。Init で判定
		bool _supportsSamplerFeedback{ false }; // Sampler Feedback Tier 0.9 以上。Init で判定
		bool _supportsInt64Atomics{ false }; // SM6.6 の 64bit 整数アトミック一式(OPTIONS1/9/11)。Init で判定

		BindlessHeapD3D12 _bindlessResources{ D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, BindlessResourceCapacity };
		BindlessHeapD3D12 _bindlessSamplers{ D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, BindlessSamplerCapacity };
		CpuDescriptorAllocatorD3D12 _rtvAllocator{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 256 };
		CpuDescriptorAllocatorD3D12 _dsvAllocator{ D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 64 };

		TRefCountPtr<ID3D12RootSignature> _globalRootSignature{};
		TArray<std::byte> _globalRootSignatureBlob{}; // シリアライズ結果(PipelineLibrary の名前に混ぜる)
		uint32_t _pushConstantDwords{ 0 };  // DeviceDesc::rootSignature由来(実行時検証用)
		uint32_t _rootCbvCount{ 0 };        // 同上

		TRefCountPtr<ID3D12CommandSignature> _drawIndirectSignature{};
		TRefCountPtr<ID3D12CommandSignature> _drawIndexedIndirectSignature{};
		TRefCountPtr<ID3D12CommandSignature> _dispatchIndirectSignature{};
		TRefCountPtr<ID3D12CommandSignature> _dispatchMeshIndirectSignature{};

		// コンテキストプール(キュータイプごと)。
		std::vector<std::unique_ptr<CommandContextD3D12>> _allContexts{};
		std::vector<CommandContextD3D12*> _availableContexts[static_cast<uint8_t>(CommandQueueType::Count)];

		// ビデオメモリ予算監視(BeginFrame で照会し、超過時に警告)。
		void CheckVideoMemoryBudget();
		/**
		* 大きい確保(LargeAllocationWarnBytes 以上)で予算を超えるなら、名前付きで警告する(何が溢れさせたかの特定用)。
		* countedInUsage = 確保済みで使用量に含まれている(D3D12MA 経由)。false = これから作る生ヒープ。
		*/
		void WarnIfAllocationExceedsBudget(uint64_t sizeInBytes, const char8_t* debugName, bool countedInUsage);
		bool _videoMemoryOverBudget{ false };   // 直近の予算超過状態(遷移検出用)
		uint64_t _lastVideoMemoryWarnFrame{ 0 }; // 直近に警告したフレーム(スパム抑止の間引き用)
		VideoMemoryStatus _videoMemoryStatus{}; // BeginFrame で確定した今フレームの値
		HANDLE _budgetChangeEvent{ nullptr };   // OS の予算変更通知(自動リセットイベント)
		DWORD _budgetChangeCookie{ 0 };         // 通知の登録解除用

		// フレームリング。
		uint64_t _frameCount{ 0 };
		uint32_t _frameRingIndex{ 0 };
		TransientAllocatorD3D12 _transientAllocators[MaxFramesInFlight];
		uint64_t _frameEndFenceValues[MaxFramesInFlight][static_cast<uint8_t>(CommandQueueType::Count)]{};

		// GPUプロファイラ。バックエンドはDeviceDesc由来。Tracyコンテキストはそのバックエンド時のみ生成。
		GpuProfilerBackend _gpuProfilerBackend{ GpuProfilerBackend::None };
		tracy::D3D12QueueCtx* _gpuProfilingContext{ nullptr };

		// GPUタイムスタンプ。クエリヒープとReadbackバッファをフレームリングで分割して使う。
		// BLAS の圧縮後サイズ。ビルドがクエリ領域(DEFAULT ヒープの UAV。D3D12 の要件)へ書き、同じ記録で readback へコピーする。
		// 1 件 8 バイトの固定長の領域を BLAS ごとに貸し出す(初回の allowCompaction で確保)。
		static constexpr uint32_t kMaxCompactionQueries{ 4096 };
		bool EnsureCompactionQueries();
		uint32_t AllocateCompactionQuery();
		TRefCountPtr<ID3D12Resource> _compactionQuery{};
		TRefCountPtr<D3D12MA::Allocation> _compactionQueryAllocation{};
		TRefCountPtr<ID3D12Resource> _compactionReadback{};
		TRefCountPtr<D3D12MA::Allocation> _compactionReadbackAllocation{};
		volatile uint32_t* _compactionReadbackData{ nullptr };
		std::vector<uint32_t> _freeCompactionQueries{};
		uint32_t _nextCompactionQuery{ 0 };
		bool _compactionQueriesExhaustedLogged{ false };

		TRefCountPtr<ID3D12QueryHeap> _timestampQueryHeap{};
		TRefCountPtr<ID3D12Resource> _timestampReadback{};
		TRefCountPtr<D3D12MA::Allocation> _timestampReadbackAllocation{};
		const uint64_t* _timestampReadbackData{ nullptr };
		uint64_t _timestampFrequencies[static_cast<uint8_t>(CommandQueueType::Count)]{};
		std::atomic<uint32_t> _timestampCounts[MaxFramesInFlight]{}; // 並列記録中の AllocateTimestamp 用(fetch_add)
		/** 現在のリングスロットに残っていた、MaxFramesInFlight前のフレームのタイムスタンプ数。 */
		uint32_t _completedTimestampCount{ 0 };

		//------------------------------------------------------------------
		// 遅延破棄(GPU 完了待ち回収)。器は ZnRhi/RetireQueue.h(バックエンド非依存)。
		// D3D12 が差し込むのは「項目型 DeferredItem(何を解放するか)」「完了判定 IsRetired」「リタイア値の
		// 捕まえ方 CaptureRetireFences」の 3 つだけ。項目は 1 件 1 固定サイズ(COM ポインタ/記述子 index/
		// CPU 記述子のいずれか)で、per-Destroy のヒープ確保は無い。
		//------------------------------------------------------------------

		static constexpr uint8_t kNumQueues{ RetireQueueCount };

		/** 回収項目 1 件。kind に応じて 1 つのフィールドだけが有効。 */
		struct DeferredItem final
		{
			enum class Kind : uint8_t
			{
				Object,        // D3D12 オブジェクト(Resource/PSO/Heap)+ 対になる D3D12MA::Allocation
				BindlessIndex, // CBV_SRV_UAV ヒープのスロット
				SamplerIndex,  // サンプラヒープのスロット
				Rtv,           // RTV アロケータの CPU 記述子
				Dsv,           // DSV アロケータの CPU 記述子(読み取り専用 DSV も同じアロケータ)
			};
			RetireFences fences{};
			Kind kind{ Kind::Object };
			uint32_t index{ InvalidBindlessIndex };
			CpuDescriptor descriptor{};
			TRefCountPtr<IUnknown> object{};
			TRefCountPtr<D3D12MA::Allocation> allocation{};
		};

		TRetireQueue<DeferredItem> _deferredItems{};
		RetireCallbackQueue _deferredCallbacks{};

		/**
		* 今 Destroy するものを回収できるフェンス値。提出済みの最後の値が基本だが、そのキューに**開いている
		* (未提出の)コンテキスト**があれば、それが参照している可能性があるので次の Signal 値まで延ばす
		* (以前の「提出済みの使用中だけ守る」契約の穴を塞ぐ)。
		*/
		[[nodiscard]] RetireFences CaptureRetireFences() const;
		[[nodiscard]] bool IsRetired(const RetireFences& fences);
		void DeferObject(TRefCountPtr<IUnknown>&& object, TRefCountPtr<D3D12MA::Allocation>&& allocation = {});
		void DeferBindlessIndex(uint32_t index);
		void DeferSamplerIndex(uint32_t index);
		void DeferRtv(const CpuDescriptor& descriptor);
		void DeferDsv(const CpuDescriptor& descriptor);

		/** 取得済み・未提出(ReturnContext 前)のコンテキスト数(キュー別)。EndFrame で 0 であることを検証する。 */
		uint32_t _openContextCount[kNumQueues]{};

		/**
		* スレッディング契約の実行時検証: Create/Destroy と view の遅延生成は単一スレッド
		* (Init を呼んだスレッド)のみ(クラスコメントの契約)。並列コマンド記録中に別スレッドから
		* 混入すると THandlePool の vector 再配置等で他スレッドが保持する参照を壊す(間欠クラッシュ)
		* ため、違反した瞬間に**犯人スレッド側で** assert する。
		* (メンバは既存レイアウトを崩さないよう末尾に置く)
		*/
		void AssertResourceOwnerThread() const;
		// Init で確定。持ち主の交代(TransferResourceOwnerToCurrentThread)と、記録ワーカーからの確認が別スレッドなので atomic。
		std::atomic<uint32_t> _resourceOwnerThreadId{ 0 };
	};
}
