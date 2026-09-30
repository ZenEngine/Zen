#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include "RenderGraphHandle.h"
#include "RenderGraphPass.h"
#include "RenderGraphRegistry.h"
#include "RenderGraphPool.h"

#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <atomic>
#include <cstddef>
#include <memory_resource>
#include <type_traits>
#include <utility>

namespace zen
{
	class TaskSystem;
	class RenderGraphProfiler;
	class RenderGraphBuilder;   // 基底(Read/Write/ReadWrite/buffer)
	class ComputePassBuilder;   // compute/copy パス用(基底 + 将来の dispatch 系)
	class RasterPassBuilder;    // raster パス用(基底 + UseColorTarget/UseDepthTarget)

	/**
	* フレームごとに構築・破棄されるRenderGraph。
	*
	* 使い方:
	*   1. CreateTexture/ImportTextureで仮想リソースを宣言する。
	*   2. CreateSRV/CreateUAV/CreateRTV/CreateDSVでビュー(サブリソース範囲)を作る。
	*   3. AddRasterPass/AddComputePass/AddAsyncComputePassでパスとそのアクセスをビュー単位で宣言する。
	*   4. Compile()でカリング・物理リソース割り当て・バリア導出を行う。
	*   5. Execute()でコマンドの記録とサブミットを行う(Presentとプールのエージングは呼び出し側)。
	*
	* 設計:
	* - テクスチャハンドルは**リソースの同一性**を表す(version-less)。アクセスはビュー
	*   (SRV/UAV/RTV/DSV = 元テクスチャ + サブリソース範囲)単位で宣言し、依存関係は
	*   **サブリソース範囲の重なり**で追跡される(mip0 への書き込みと mip1 の読み取りは独立)。
	* - 書き込み順序は宣言順(immediate-mode 構築)。内部ではバージョン(SSA 世代)が
	*   サブリソース範囲付きで積まれ、読み取りは範囲を最新被覆するバージョン群へ束縛される。
	* - 「論理リソースの現在のハンドル」(物理差し替えを伴う SceneColor 等)はグラフの外=パイプラインの
	*   成果ストア(Renderer の RenderFrame)が持つ。グラフ自身は key-value ストアを持たない。
	* - 出力が消費されないパスは参照カウントでカリングされる(サブリソース単位の依存を尊重)。
	* - バリアは宣言されたPipelineAccessから自動導出される。レイアウト遷移が必要なテクスチャだけ
	*   TextureBarrier(サブリソース範囲付き)になり、それ以外はパス単位でマージされた
	*   グローバルバリア1つに畳まれる。範囲全体が同一状態なら 1 バリアに融合される。
	* - 同一キュー上で1パス以上離れた遷移はSplit Barrier(Begin/End)に分割される。
	* - トランジェントテクスチャはGPUヒープの時分割で配置され、寿命が重ならないリソース同士は
	*   同じメモリにエイリアスされる(最初の使用時に全サブリソースのdiscardバリアで有効化)。
	* - 宣言の誤り(範囲外ビュー・同一パス内のサブリソース衝突等)は検証エラーとして記録される
	*   (ValidationErrorCount。テストが検査できるようアサートでなくログ+クランプ)。
	*
	* 非同期コンピュート:
	* - AddAsyncComputePassのパスはコンピュートキューの「バッチ」(連続する非同期パス群)として
	*   独立したサブミットになり、依存するバッチ間にのみGPU待機(SyncPoint)が挿入される。
	* - 非同期パスが宣言できるアクセスはIsComputeQueueCompatibleを満たすものだけ。
	*   グラフィックス専用ステート(Rtv等)からの遷移は、直前のグラフィックスバッチ末尾に自動で移される。
	* - フレーム終端で、グラフィックスキューが最後のコンピュートバッチを待つ(ジョイン)。
	*   これによりフレームを跨ぐメモリエイリアスも安全になる。
	*/
	class ZNRENDERCORE_API RenderGraph final
	{
	public:
		/** profilerを渡すと、パスごとのGPU時間が計測される(JSONダンプのgpuTimingsにも含まれる)。 */
		/**
		* taskSystem を渡すと Execute がバッチ単位の並列コマンド記録を行う(r.ParallelRecording で切替可)。
		* null なら従来どおり逐次記録。
		*/
		RenderGraph(rhi::Device& device, RenderGraphResourcePool& pool, RenderGraphProfiler* profiler = nullptr,
			TaskSystem* taskSystem = nullptr);
		~RenderGraph();

		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		//------------------------------------------------------------------
		// リソース宣言
		//------------------------------------------------------------------

		/** グラフが寿命管理するトランジェントテクスチャを宣言する。 */
		[[nodiscard]] RGTextureHandle CreateTexture(const char8_t* name, const rhi::TextureDesc& desc);

		/**
		* グラフ管理外のテクスチャ(バックバッファ等)をインポートする。
		* @param currentAccess 現在のアクセス状態(全サブリソース一様の前提)。不明・内容破棄でよい場合はUndefined。
		* @param finalAccess   グラフ終了時に遷移させる状態(例: Present)。Undefinedなら遷移しない。
		*/
		[[nodiscard]] RGTextureHandle ImportTexture(const char8_t* name, rhi::TextureHandle texture, const rhi::TextureDesc& desc,
			rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess);

		/** 宣言済みテクスチャの desc(構築時に読める。パス側が入力と同じフォーマット/サイズで出力を作るため)。 */
		[[nodiscard]] const rhi::TextureDesc& GetTextureDesc(const RGTextureHandle handle) const { return _textures[handle.index].desc; }
		[[nodiscard]] RGBufferHandle CreateBuffer(const char8_t* name, const rhi::BufferDesc& desc);
		[[nodiscard]] RGBufferHandle ImportBuffer(const char8_t* name, rhi::BufferHandle buffer, const rhi::BufferDesc& desc,
			rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess);

		//------------------------------------------------------------------
		// ビュー宣言(アクセス宣言はビュー単位で行う)
		//------------------------------------------------------------------

		/**
		* SRV(任意の mip/slice 範囲。既定 = 全サブリソース)。colorSpace で sRGB 再解釈を上書きできる。
		* dimension を指定すると次元を上書きできる(非配列テクスチャの Texture2DArray ビュー等。SPD 用)。
		*/
		[[nodiscard]] RGTextureSRV CreateSRV(RGTextureHandle texture,
			const RGTextureSubresourceRange& range = {},
			rhi::TextureViewColorSpace colorSpace = rhi::TextureViewColorSpace::Default,
			rhi::TextureViewDimension dimension = rhi::TextureViewDimension::Default);

		/**
		* UAV(単一 mip 必須。既定 = mip0 全 slice)。dimension で次元上書き可(非配列テクスチャの
		* RWTexture2DArray ビュー等。SPD の per-mip 出力)。
		*/
		[[nodiscard]] RGTextureUAV CreateUAV(RGTextureHandle texture,
			const RGTextureSubresourceRange& range = RGTextureSubresourceRange::Mip(0),
			rhi::TextureViewDimension dimension = rhi::TextureViewDimension::Default);

		/** RTV(単一 mip 必須。既定 = mip0 全 slice。cube 面は Slice 指定)。 */
		[[nodiscard]] RGTextureRTV CreateRTV(RGTextureHandle texture,
			const RGTextureSubresourceRange& range = RGTextureSubresourceRange::Mip(0));

		/** DSV(単一 mip 必須。既定 = mip0 全 slice)。 */
		[[nodiscard]] RGTextureDSV CreateDSV(RGTextureHandle texture,
			const RGTextureSubresourceRange& range = RGTextureSubresourceRange::Mip(0));

		/** 宣言検証エラーの累計(範囲外ビュー・同一パス内サブリソース衝突等)。0 以外は宣言バグ。 */
		[[nodiscard]] uint32_t ValidationErrorCount() const noexcept { return _validationErrors; }

		/**
		* Compile 後: このテクスチャに **cull されなかった書き手**が 1 つ以上あるか(= 実行すれば内容が確定する)。
		* 履歴テクスチャの「実行後 commit」(書かれなかった cur を次フレームの prev にしない)に使う。
		*/
		[[nodiscard]] bool WasWritten(RGTextureHandle handle) const;

		/**
		* Execute の末尾(全バッチ提出後)に呼ばれるコールバックを登録する。Compile だけで破棄されたグラフでは
		* 呼ばれない = 「提出されたときだけ状態を進める」種類の commit(履歴のパリティ確定等)を書く場所。
		* 呼び出しは Execute のスレッド(単一)上。コールバックは登録した対象がグラフより長寿であること。
		*/
		using PostExecuteCallback = InplaceFunction<void(const RenderGraph&), 64>;
		void AddPostExecute(PostExecuteCallback callback) { _postExecute.push_back(std::move(callback)); }

		//------------------------------------------------------------------
		// パス追加
		//------------------------------------------------------------------

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddRasterPass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<RasterPassBuilder, PassData>(name, RGPassType::Raster, false, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddComputePass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			// 非同期スコープ内(AsyncComputeScope)では compute キューへ回す(呼び出し側の改修なしで
			// 既存のコンピュートチェーンを丸ごと async 化できる)。アクセス互換性は setup 時に assert される。
			return AddPassInternal<ComputePassBuilder, PassData>(name, RGPassType::Compute, _asyncComputeDefault, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		/**
		* スコープ内の AddComputePass / AddCopyPass を**非同期(compute キュー)**として積む RAII。
		* 用途: シャドウのカリング/受光面 HZB 等、グラフィックスと並走できるコンピュートチェーンを
		* 呼び出し側ごと async 化する(GDC2026 Anvil p87: シャドウ SW ラスタを async へ移して -1ms)。
		* 依存(wait edge)はリソース追跡が張る = スコープ内のパスが読む永続リソースは**必ず** builder で
		* 宣言すること(bindless 直読みの未宣言リソースには edge が出ない = 並走で壊れる)。
		*/
		class AsyncComputeScope final
		{
		public:
			explicit AsyncComputeScope(RenderGraph& graph, const bool enable = true) noexcept
				: _graph{ graph }, _previous{ graph._asyncComputeDefault }
			{
				graph._asyncComputeDefault = enable;
			}
			~AsyncComputeScope() noexcept { _graph._asyncComputeDefault = _previous; }
			AsyncComputeScope(const AsyncComputeScope&) = delete;
			AsyncComputeScope& operator=(const AsyncComputeScope&) = delete;
		private:
			RenderGraph& _graph;
			bool _previous;
		};

		/**
		* このグラフ実体の一意 ID(プロセス内単調)。フレーム毎にスタックへ作られる RenderGraph はアドレスが
		* 再利用されるため、「同じグラフか」の判定はポインタでなくこれで行う(GpuSceneArray の
		* 「1 グラフ 1 import」ガード等)。
		*/
		[[nodiscard]] uint64_t Id() const noexcept { return _id; }

		/** コンピュートキューで非同期実行されるパス。アクセスはIsComputeQueueCompatibleを満たすこと。 */
		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddAsyncComputePass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<ComputePassBuilder, PassData>(name, RGPassType::Compute, true, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		//------------------------------------------------------------------
		// フレームメモリ(CPU)
		//------------------------------------------------------------------

		/**
		* グラフのモノトニックアロケータから未初期化の T 配列を確保する。寿命は **このグラフ破棄まで**
		* (= Execute 完了後)。デストラクタは呼ばれないため trivially destructible のみ。
		* PassData に Span<T> を持たせ、外部オブジェクトの寿命に暗黙依存せず draw list 等を運ぶのに使う。
		*/
		template<typename T>
		[[nodiscard]] Span<T> AllocateFrameArray(size_t count)
		{
			static_assert(std::is_trivially_destructible_v<T>, "frame array element must be trivially destructible(モノトニック上で dtor 未呼出)");
			if (count == 0) { return {}; }
			T* data{ _allocator.allocate_object<T>(count) };
			return Span<T>{ data, count };
		}

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddCopyPass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<ComputePassBuilder, PassData>(name, RGPassType::Copy, _asyncComputeDefault, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		/** コンピュートキューで非同期実行されるコピーパス。 */
		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddAsyncCopyPass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<ComputePassBuilder, PassData>(name, RGPassType::Copy, true, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		//------------------------------------------------------------------
		// コンパイル・実行
		//------------------------------------------------------------------

		/** カリング、バッチ分割、物理リソース割り当て、バリア導出を行う。 */
		void Compile();

		/**
		* コマンドを記録し、バッチ単位でサブミットする。
		* 返り値はグラフィックスキューの最後のSyncPoint(Present前の待機等に使える)。
		*/
		rhi::SyncPoint Execute();

		/**
		* コンパイル結果(passes/resources/views/edges + barriers/lifetimes/aliases/queueSyncs)をJSONに書き出す。
		* Compile()の後に呼ぶこと。RenderGraphViewerツールでHTML可視化できる。
		*/
		bool ExportJson(const char8_t* filePath) const;

		/**
		* 実機デバッグ UI 用のスナップショットを充填する(名前はコピー = グラフ破棄後も安全)。
		* Compile() の後に呼ぶこと。out は clear→再充填(vector 容量は呼び出し間で再利用される)。
		*/
		void BuildDebugSnapshot(struct RenderGraphDebugSnapshot& out) const;

	private:
		friend class ZNRENDERCORE_API RenderGraphBuilder;
		friend class ZNRENDERCORE_API RasterPassBuilder; // UseColorTarget/UseDepthTarget が _textureViews を参照する
		friend class RenderGraphRegistry;

		static constexpr uint16_t InvalidIndex16{ 0xFFFF };
		static constexpr uint32_t InvalidPoolAllocationId{ 0xFFFFFFFFu };

		enum class Lifecycle : uint8_t
		{
			Building,
			Compiled,
			Executed,
		};

		[[nodiscard]] bool IsBuilding() const noexcept { return _lifecycle == Lifecycle::Building; }
		[[nodiscard]] bool HasBeenCompiled() const noexcept { return _lifecycle != Lifecycle::Building; }

		/** ビュー種別(テクスチャビューのレコードが持つ)。 */
		enum class RGViewType : uint8_t
		{
			Srv = 0,
			Uav,
			Rtv,
			Dsv,
		};

		/** テクスチャビューのレコード。範囲は desc に対して解決・検証済みの具体値。 */
		struct TextureViewRecord final
		{
			uint16_t textureIndex{ InvalidIndex16 };
			RGViewType type{ RGViewType::Srv };
			rhi::TextureViewColorSpace colorSpace{ rhi::TextureViewColorSpace::Default };
			rhi::TextureViewDimension dimension{ rhi::TextureViewDimension::Default };
			uint16_t baseMip{ 0 };
			uint16_t mipCount{ 0 };
			uint16_t baseSlice{ 0 };
			uint16_t sliceCount{ 0 };
		};

		/** リソースバージョン1つ分の依存情報。テクスチャは書き込み範囲(解決済み)を持つ。 */
		struct VersionInfo final
		{
			uint16_t producerPassIndex{ InvalidIndex16 };
			uint16_t readerCount{ 0 };
			/** このバージョンを読む全パスのアクセスの和集合。読み取り遷移はこの状態へ一括で行う。 */
			rhi::PipelineAccess readUnion{ rhi::PipelineAccess::Undefined };
			/** 書き込み範囲(テクスチャのみ)。バージョン0 = 全サブリソース(初期状態)。 */
			uint16_t baseMip{ 0 };
			uint16_t mipCount{ 0 };
			uint16_t baseSlice{ 0 };
			uint16_t sliceCount{ 0 };
		};

		struct ResourceTrackingState final
		{
			/** バッファの現在アクセス(テクスチャは per-subresource の subAccess を使う)。 */
			rhi::PipelineAccess currentAccess{ rhi::PipelineAccess::Undefined };
			/** このリソースが受けた全アクセスの和集合(プール返却時のエイリアス同期用)。 */
			rhi::PipelineAccess accessUnion{ rhi::PipelineAccess::Undefined };
			uint16_t lastTouchPassIndex{ InvalidIndex16 };
			uint16_t lastBatchIndex{ InvalidIndex16 };
			uint16_t firstUsePassIndex{ InvalidIndex16 };
			uint16_t lastUsePassIndex{ InvalidIndex16 };
			/** 最初の使用時にdiscardバリアが必要(トランジェントのエイリアス有効化)。 */
			bool pendingDiscard{ false };
		};

		/** トランジェントテクスチャのヒープ配置(デバッグ・可視化用)。 */
		struct PlacementInfo final
		{
			uint16_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			uint64_t sizeInBytes{ 0 };
			bool valid{ false };
		};

		struct TextureRecord final
		{
			const char8_t* name{ nullptr };
			rhi::TextureDesc desc{};
			rhi::TextureHandle physical{};
			rhi::PipelineAccess importedFinalAccess{ rhi::PipelineAccess::Undefined };
			bool imported{ false };
			bool acquiredFromPool{ false };
			uint32_t poolAllocationId{ InvalidPoolAllocationId };
			ResourceTrackingState state{};
			PlacementInfo placement{};
			std::pmr::vector<VersionInfo> versions;
			/** per-subresource の現在アクセス(index = slice * numMipLevels + mip)。 */
			std::pmr::vector<rhi::PipelineAccess> subAccess;

			explicit TextureRecord(std::pmr::polymorphic_allocator<> allocator)
				: versions{ allocator }
				, subAccess{ allocator }
			{
			}

			[[nodiscard]] uint16_t SubresourceIndex(uint16_t mip, uint16_t slice) const noexcept
			{
				return static_cast<uint16_t>(slice * desc.numMipLevels + mip);
			}

			/** slice ドメイン。3D テクスチャのサブリソースは mip のみ(depth は slice ではない)なので 1。 */
			[[nodiscard]] uint16_t SliceCount() const noexcept
			{
				return desc.dimension == rhi::TextureDimension::Texture3D ? uint16_t{ 1 } : desc.depthOrArraySize;
			}
		};

		struct BufferRecord final
		{
			const char8_t* name{ nullptr };
			rhi::BufferDesc desc{};
			rhi::BufferHandle physical{};
			rhi::PipelineAccess importedFinalAccess{ rhi::PipelineAccess::Undefined };
			bool imported{ false };
			bool acquiredFromPool{ false };
			ResourceTrackingState state{};
			std::pmr::vector<VersionInfo> versions;

			explicit BufferRecord(std::pmr::polymorphic_allocator<> allocator) : versions{ allocator } {}
		};

		/** 同一キューで連続するパスのまとまり。1バッチ = 1コマンドコンテキスト = 1サブミット。 */
		struct Batch final
		{
			rhi::CommandQueueType queue{ rhi::CommandQueueType::Graphics };
			std::pmr::vector<uint16_t> passIndices;
			/** このバッチのサブミット前にGPUで待機するバッチ。 */
			std::pmr::vector<uint16_t> waitBatches;
			/** バッチ末尾で発行する、後続の非同期パスへの引き渡し遷移。 */
			std::pmr::vector<rhi::TextureBarrier> handoffTextureBarriers;
			rhi::GlobalBarrier handoffGlobalBarrier{};
			bool hasHandoffGlobalBarrier{ false };
			rhi::SyncPoint syncPoint{};

			explicit Batch(std::pmr::polymorphic_allocator<> allocator)
				: passIndices{ allocator }
				, waitBatches{ allocator }
				, handoffTextureBarriers{ allocator }
			{
			}
		};

		template<typename BuilderType, typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddPassInternal(const char8_t* name, RGPassType type, bool asyncCompute, SetupFn&& setup, ExecuteFn&& execute);

		/** ビュー生成の共通経路(範囲解決+検証。エラーはログ+クランプで継続)。 */
		uint16_t CreateTextureViewInternal(RGTextureHandle texture, RGViewType type,
			const RGTextureSubresourceRange& range, rhi::TextureViewColorSpace colorSpace,
			rhi::TextureViewDimension dimension);

		/** 同一パス内のサブリソース衝突検証(setup 完了後に呼ぶ)。 */
		void ValidatePassAccesses(const RenderGraphPass& pass);

		void AddValidationError(const char8_t* message, const char8_t* resourceName);

		void CullPasses();
		void ComputeLastUses();
		void BuildBatches();
		void CompileBarriers();
		/**
		* Split Barrier の合法性解決: begin と end の**間にグローバルバリアを発行するパス**があるペアは
		* 通常バリア(end パスで一括遷移)へ降格する。D3D12 の split ペアは間に同一サブリソースへの
		* バリアを許さず、グローバルバリアは全リソース対象なので必ず分断される(GBV の
		* 「End-only barrier is not paired」)。split 化の時点では後続パスのグローバルバリアが未確定の
		* ため、全パスのコンパイル後にここで解決する。
		*/
		void ResolveSplitBarrierConflicts();
		void CompileEpilogue();
		void ExecutePass(RenderGraphPass& pass, rhi::CommandContext& commandContext);
		void MaterializeViews(); // Execute 冒頭(fork 前): 全ビュー/RTV/DSV を単一スレッドで実体化(並列記録の前提)
		/**
		* バッチ内の連続パス区間 [firstPass, firstPass+passCount) を context へ記録する
		* (emitHandoff = バッチ末尾の区間のみ true: handoff バリアを併記)。並列時は worker で走る。
		* 同一キューへ区間順に Submit すれば単一コンテキストと同じコマンド列になるため、
		* バッチ内バリア/実行順は分割しても不変。
		*/
		void RecordSegment(Batch& batch, uint16_t firstPass, uint16_t passCount,
			rhi::CommandContext& context, bool emitHandoff);
		void ReleaseTransients();

		void AddWaitEdge(uint16_t batchIndex, uint16_t waitOnBatchIndex);
		void AddGlobalTransition(RenderGraphPass& pass, rhi::PipelineAccess before, rhi::PipelineAccess after);

		rhi::Device& _device;
		RenderGraphResourcePool& _pool;
		RenderGraphProfiler* _profiler{ nullptr };
		TaskSystem* _taskSystem{ nullptr }; // 並列記録の供給元(非所有。null=逐次)

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 }; // 1MB。足りなければ内部で拡張される。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };

		/** split 化したバリアのペア記録(ResolveSplitBarrierConflicts の降格判定用。compile 限定寿命)。 */
		struct PendingSplitBarrier final
		{
			uint16_t beginPassIndex{ 0 };
			uint16_t endPassIndex{ 0 };
			rhi::TextureBarrier barrier{};
		};
		std::pmr::vector<PendingSplitBarrier> _pendingSplitBarriers{ &_memoryResource };

		std::pmr::vector<TextureRecord> _textures{ &_memoryResource };
		std::pmr::vector<BufferRecord> _buffers{ &_memoryResource };
		std::pmr::vector<TextureViewRecord> _textureViews{ &_memoryResource };
		std::pmr::vector<RenderGraphPass*> _passes{ &_memoryResource };
		std::pmr::vector<PostExecuteCallback> _postExecute{ &_memoryResource };
		std::pmr::vector<Batch> _batches{ &_memoryResource };

		// インポートリソースをfinalAccessへ戻すための終端バリア。
		// 記録先(レーン)はリソースを最後に使ったキューで決まる(Execute。末尾が async compute のグラフでバリアだけの独立提出を作らない):
		//  AfterGraphics = 最後のグラフィックスバッチの末尾 / AfterCompute = 最後のコンピュートバッチの末尾(遷移がコンピュートキューで合法なもの)/
		//  AfterAll = 全キューの合流後(コンピュートで最後に使い、コンピュートキューでは遷移できないもの)。
		enum class EpilogueLane : uint8_t
		{
			AfterGraphics,
			AfterCompute,
			AfterAll,
			Count,
		};
		std::pmr::vector<rhi::TextureBarrier> _epilogueTextureBarriers{ &_memoryResource };
		std::pmr::vector<EpilogueLane> _epilogueTextureLanes{ &_memoryResource }; // _epilogueTextureBarriers と同じ並び
		rhi::GlobalBarrier _epilogueGlobalBarrier{};  // 全レーンの和(ダンプ用)
		bool _hasEpilogueGlobalBarrier{ false };
		rhi::GlobalBarrier _epilogueLaneGlobal[static_cast<size_t>(EpilogueLane::Count)]{};
		bool _hasEpilogueLaneGlobal[static_cast<size_t>(EpilogueLane::Count)]{};

		uint32_t _validationErrors{ 0 };

		// AsyncComputeScope が立てる: true の間は AddComputePass / AddCopyPass が compute キューへ積まれる。
		bool _asyncComputeDefault{ false };

		[[nodiscard]] static uint64_t NextGraphId() noexcept
		{
			static std::atomic<uint64_t> counter{ 0 };
			return counter.fetch_add(1, std::memory_order_relaxed) + 1; // 0 = 無効(未割り当て)予約
		}
		const uint64_t _id{ NextGraphId() };
		// このグラフインスタンスの世代(構築ごとに採番)。RGBufferAccess トークンに焼き込み、
		// 別フレーム/別グラフの stale トークンを registry 解決時に検出する。
		uint32_t _generation{ 0 };
		Lifecycle _lifecycle{ Lifecycle::Building };
	};

	/**
	* パスのリソースアクセスを**ビュー単位**で宣言する共通ビルダー(基底)。
	* Read/Write/ReadWrite は宣言したアクセスに対応するバリアの自動発行を保証する。
	* ステージ(SrvPixel/SrvCompute 等)はパス種別から推論される(明示 overload で上書き可能)。
	* カラー/デプスターゲットは raster パス専用なので RasterPassBuilder(派生)にのみ存在する。
	*/
	class RenderGraphBuilder
	{
	public:
		RenderGraphBuilder(RenderGraph& renderGraph, RenderGraphPass& pass, uint16_t passIndex)
			: _renderGraph{ renderGraph }
			, _pass{ pass }
			, _passIndex{ passIndex }
		{
		}

		RenderGraphBuilder(const RenderGraphBuilder&) = delete;
		RenderGraphBuilder& operator=(const RenderGraphBuilder&) = delete;

		/** SRV 読み取りを宣言する。ステージはパス種別から推論(Compute→SrvCompute / Raster→SrvPixel)。 */
		RGTextureSRV Read(RGTextureSRV srv);
		/** SRV 読み取り(ステージ明示。SrvNonPixel 等)。 */
		RGTextureSRV Read(RGTextureSRV srv, rhi::PipelineAccess access);
		/**
		* テクスチャ書き込みをアクセス明示で宣言する(CopyDst 等の**非シェーダ書き込み**。
		* CopyBufferToTexture の転送先 = UAV を作れない BC フォーマット等)。ビューは追跡する
		* サブリソース範囲の指定にだけ使う(シェーダから参照しなくてよい)。全上書き扱い。
		*/
		RGTextureSRV Write(RGTextureSRV srv, rhi::PipelineAccess access);
		/**
		* テクスチャの**非シェーダ read-modify-write** をアクセス明示で宣言する(CopySrc の readback 等)。
		* 生産者への依存を保ったまま新しい版を切る = 同じ版を SRV で読む他パスと遷移が合成されない
		* (同一版の読み手は readUnion で 1 遷移にまとまるため、CopySrc と ShaderRead を同居させると
		* レイアウトが衝突してデバイスロストする)。Write(srv, access) と違い旧生産者を cull しない。
		*/
		RGTextureSRV ReadWrite(RGTextureSRV srv, rhi::PipelineAccess access);
		/** buffer 読み取りを宣言し、read アクセストークンを返す(GetSrvIndex/GetBuffer で解決)。 */
		RGBufferReadAccess Read(RGBufferHandle handle, rhi::PipelineAccess access);

		/**
		* UAV 書き込みを宣言する(旧内容を読まない**全上書き**)。ステージはパス種別から推論
		* (Compute→UavCompute / Raster→UavGraphics)。書き込み範囲を完全被覆する前段の生産者は
		* (他に読者が無ければ)カリングされる。
		*/
		RGTextureUAV Write(RGTextureUAV uav);
		RGTextureUAV Write(RGTextureUAV uav, rhi::PipelineAccess access);
		/**
		* UAV の read-modify-write を宣言する(旧内容に**依存する**。atomic / 累積 / in-place 変換など)。
		* 前段の生産者を保持する(= 全上書きでないので旧内容を読む前提)。
		*/
		RGTextureUAV ReadWrite(RGTextureUAV uav);
		RGTextureUAV ReadWrite(RGTextureUAV uav, rhi::PipelineAccess access);

		/** buffer 書き込み(全上書き)。read-modify-write は ReadWrite を使う。write トークンを返す。 */
		RGBufferWriteAccess Write(RGBufferHandle handle, rhi::PipelineAccess access);
		RGBufferWriteAccess ReadWrite(RGBufferHandle handle, rhi::PipelineAccess access);

		/** 出力が消費されなくてもパスをカリングさせない。 */
		void SideEffect() { _pass._hasSideEffect = true; }

		/** このパスが compute キュー(async)へ積まれるか。宣言できるアクセスが IsComputeQueueCompatible に限られる。 */
		[[nodiscard]] bool IsAsyncCompute() const noexcept { return _pass._asyncCompute; }

	protected:
		void ValidateAccess([[maybe_unused]] rhi::PipelineAccess access) const
		{
			// 非同期コンピュートパスはコンピュートキュー互換のアクセスしか宣言できない。
			ZEN_EXPECTS(!_pass._asyncCompute || rhi::IsComputeQueueCompatible(access));
		}

		/** テクスチャアクセス宣言の共通経路(バージョン束縛+アクセス記録)。 */
		void DeclareTextureAccess(uint16_t viewIndex, rhi::PipelineAccess access, bool write,
			bool overwrite = false);
		RGBufferWriteAccess WriteBufferInternal(RGBufferHandle handle, rhi::PipelineAccess access, bool overwrite);

		[[nodiscard]] rhi::PipelineAccess DefaultSrvAccess() const noexcept;
		[[nodiscard]] rhi::PipelineAccess DefaultUavAccess() const noexcept;

		RenderGraph& _renderGraph;
		RenderGraphPass& _pass;
		uint16_t _passIndex;
	};

	/** compute / copy パスのビルダー(基底のまま。将来の dispatch 系ヘルパの置き場)。 */
	class ComputePassBuilder final : public RenderGraphBuilder
	{
	public:
		using RenderGraphBuilder::RenderGraphBuilder;
	};

	/** raster パスのビルダー。カラー/デプスターゲットの宣言を持つ(compute パスからは呼べない)。 */
	class RasterPassBuilder final : public RenderGraphBuilder
	{
	public:
		using RenderGraphBuilder::RenderGraphBuilder;

		/** カラーターゲットとして使用する。返り値は元テクスチャの identity ハンドル。 */
		RGTextureHandle UseColorTarget(RGTextureRTV rtv, rhi::RenderTargetAction action,
			const LinearColor& clearColor = {});

		/** デプスターゲットとして使用する。readOnly は深度テストのみ(DsvRead)。 */
		RGTextureHandle UseDepthTarget(RGTextureDSV dsv, rhi::DepthStencilTargetAction action,
			float clearDepth = 0.0f, bool readOnly = false);
	};

	template<typename BuilderType, typename PassData, typename SetupFn, typename ExecuteFn>
	inline const PassData& RenderGraph::AddPassInternal(const char8_t* name, RGPassType type, bool asyncCompute, SetupFn&& setup, ExecuteFn&& execute)
	{
		static_assert(std::is_invocable_v<SetupFn, BuilderType&, PassData&>,
			"Setup lambda must take the pass-type builder (RasterPassBuilder& for raster, ComputePassBuilder& for compute/copy).");
		static_assert(sizeof(ExecuteFn) < 2048, "Execute() lambda is capturing too much data.");
		// モノトニックアロケータ上に確保されデストラクタが呼ばれないため、自明に破棄可能であること。
		static_assert(std::is_trivially_destructible_v<PassData>, "PassData must be trivially destructible.");
		static_assert(std::is_trivially_destructible_v<ExecuteFn>, "Execute lambda captures must be trivially destructible.");

		ZEN_EXPECTS(IsBuilding());
		ZEN_EXPECTS(type != RGPassType::Raster || !asyncCompute); // Rasterは非同期にできない。

		auto* executor{ _allocator.new_object<TRenderGraphLambdaExecutor<PassData, ExecuteFn>>(std::forward<ExecuteFn>(execute)) };
		RenderGraphPass* pass{ _allocator.new_object<RenderGraphPass>(name, type, asyncCompute, _allocator) };
		pass->_executor = executor;

		// pass index も InvalidIndex16(0xFFFF)と衝突させない(lastTouchPassIndex 等の番兵と両立)。
		ZEN_ASSERT(_passes.size() < 0xFFFFu);
		const uint16_t passIndex{ static_cast<uint16_t>(_passes.size()) };
		_passes.push_back(pass);

		BuilderType builder{ *this, *pass, passIndex };
		setup(builder, executor->GetPassData());

		ValidatePassAccesses(*pass);

		return executor->GetPassData();
	}
}
