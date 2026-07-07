#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include "RenderGraphHandle.h"
#include "RenderGraphBlackboard.h"
#include "RenderGraphPass.h"
#include "RenderGraphRegistry.h"
#include "RenderGraphPool.h"

#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <memory_resource>
#include <type_traits>
#include <utility>

namespace zen
{
	class RenderGraphProfiler;

	/**
	* フレームごとに構築・破棄されるRenderGraph。
	*
	* 使い方:
	*   1. CreateTexture/ImportTextureで仮想リソースを宣言する。
	*   2. AddRasterPass/AddComputePass/AddAsyncComputePassでパスとそのアクセスを宣言する。
	*   3. Compile()でカリング・物理リソース割り当て・バリア導出を行う。
	*   4. Execute()でコマンドの記録とサブミットを行う(Presentとプールのエージングは呼び出し側)。
	*
	* 設計:
	* - ハンドルは**リソースの同一性**を表す(version-less 意味論)。Read/Write は宣言時点の最新
	*   バージョンへ自動束縛され、依存関係は内部のバージョン単位で追跡される(WAW は宣言順で連鎖)。
	*   write が返す新ハンドルは同じリソースを指すため、連鎖させてもさせなくても等価。
	* - 「論理リソースの現在のハンドル」(物理差し替えを伴う SceneColor 等)は Blackboard() で共有する。
	* - 出力が消費されないパスは参照カウントでカリングされる。
	* - バリアは宣言されたPipelineAccessから自動導出される。レイアウト遷移が必要なテクスチャだけ
	*   TextureBarrierになり、それ以外はパス単位でマージされたグローバルバリア1つに畳まれる。
	* - 同一キュー上で1パス以上離れた遷移はSplit Barrier(Begin/End)に分割される。
	* - トランジェントテクスチャはGPUヒープの時分割で配置され、寿命が重ならないリソース同士は
	*   同じメモリにエイリアスされる(最初の使用時にdiscardバリアで有効化)。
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
		RenderGraph(rhi::Device& device, RenderGraphResourcePool& pool, RenderGraphProfiler* profiler = nullptr);

		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		//------------------------------------------------------------------
		// リソース宣言
		//------------------------------------------------------------------

		/** グラフが寿命管理するトランジェントテクスチャを宣言する。 */
		[[nodiscard]] RGTextureHandle CreateTexture(const char8_t* name, const rhi::TextureDesc& desc);

		/**
		* グラフ管理外のテクスチャ(バックバッファ等)をインポートする。
		* @param currentAccess 現在のアクセス状態。不明・内容破棄でよい場合はUndefined。
		* @param finalAccess   グラフ終了時に遷移させる状態(例: Present)。Undefinedなら遷移しない。
		*/
		[[nodiscard]] RGTextureHandle ImportTexture(const char8_t* name, rhi::TextureHandle texture, const rhi::TextureDesc& desc,
			rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess);

		[[nodiscard]] RGBufferHandle CreateBuffer(const char8_t* name, const rhi::BufferDesc& desc);
		[[nodiscard]] RGBufferHandle ImportBuffer(const char8_t* name, rhi::BufferHandle buffer, const rhi::BufferDesc& desc,
			rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess);

		//------------------------------------------------------------------
		// パス追加
		//------------------------------------------------------------------

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddRasterPass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Raster, false, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddComputePass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Compute, false, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		/** コンピュートキューで非同期実行されるパス。アクセスはIsComputeQueueCompatibleを満たすこと。 */
		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddAsyncComputePass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Compute, true, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		//------------------------------------------------------------------
		// Blackboard(フレーム寿命の論理リソース共有)
		//------------------------------------------------------------------

		[[nodiscard]] RenderGraphBlackboard& Blackboard() noexcept { return _blackboard; }
		[[nodiscard]] const RenderGraphBlackboard& Blackboard() const noexcept { return _blackboard; }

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
			return AddPassInternal<PassData>(name, RGPassType::Copy, false, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
		}

		/** コンピュートキューで非同期実行されるコピーパス。 */
		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddAsyncCopyPass(const char8_t* name, SetupFn&& setup, ExecuteFn&& execute)
		{
			return AddPassInternal<PassData>(name, RGPassType::Copy, true, std::forward<SetupFn>(setup), std::forward<ExecuteFn>(execute));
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
		* コンパイル結果(passes/resources/edges + barriers/lifetimes/aliases/queueSyncs)をJSONに書き出す。
		* Compile()の後に呼ぶこと。RenderGraphViewerツールでHTML可視化できる。
		*/
		bool ExportJson(const char8_t* filePath) const;

	private:
		friend class ZNRENDERCORE_API RenderGraphBuilder;
		friend class RenderGraphRegistry;

		static constexpr uint16_t InvalidIndex16{ 0xFFFF };

		/** リソースバージョン1つ分の依存情報。 */
		struct VersionInfo final
		{
			uint16_t producerPassIndex{ InvalidIndex16 };
			uint16_t readerCount{ 0 };
			/** このバージョンを読む全パスのアクセスの和集合。最初の読み取りで一括遷移する。 */
			rhi::PipelineAccess readUnion{ rhi::PipelineAccess::Undefined };
			bool readTransitionDone{ false };
		};

		struct ResourceTrackingState final
		{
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
			uint32_t poolAllocationId{ 0xFFFFFFFFu };
			uint16_t latestVersion{ 0 };
			ResourceTrackingState state{};
			PlacementInfo placement{};
			std::pmr::vector<VersionInfo> versions;

			explicit TextureRecord(std::pmr::polymorphic_allocator<> allocator) : versions{ allocator } {}
		};

		struct BufferRecord final
		{
			const char8_t* name{ nullptr };
			rhi::BufferDesc desc{};
			rhi::BufferHandle physical{};
			rhi::PipelineAccess importedFinalAccess{ rhi::PipelineAccess::Undefined };
			bool imported{ false };
			bool acquiredFromPool{ false };
			uint16_t latestVersion{ 0 };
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

		template<typename PassData, typename SetupFn, typename ExecuteFn>
		const PassData& AddPassInternal(const char8_t* name, RGPassType type, bool asyncCompute, SetupFn&& setup, ExecuteFn&& execute);

		void CullPasses();
		void ComputeLastUses();
		void BuildBatches();
		void CompileBarriers();
		void CompileEpilogue();
		void ExecutePass(RenderGraphPass& pass, rhi::CommandContext& commandContext);
		void ReleaseTransients();

		void AddWaitEdge(uint16_t batchIndex, uint16_t waitOnBatchIndex);
		void AddGlobalTransition(RenderGraphPass& pass, rhi::PipelineAccess before, rhi::PipelineAccess after);

		rhi::Device& _device;
		RenderGraphResourcePool& _pool;
		RenderGraphProfiler* _profiler{ nullptr };

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 }; // 1MB。足りなければ内部で拡張される。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };

		RenderGraphBlackboard _blackboard{}; // 論理リソースの現在ハンドル共有(フレーム寿命=グラフと同じ)

		std::pmr::vector<TextureRecord> _textures{ &_memoryResource };
		std::pmr::vector<BufferRecord> _buffers{ &_memoryResource };
		std::pmr::vector<RenderGraphPass*> _passes{ &_memoryResource };
		std::pmr::vector<Batch> _batches{ &_memoryResource };

		// インポートリソースをfinalAccessへ戻すための終端バリア。
		std::pmr::vector<rhi::TextureBarrier> _epilogueTextureBarriers{ &_memoryResource };
		rhi::GlobalBarrier _epilogueGlobalBarrier{};
		bool _hasEpilogueGlobalBarrier{ false };

		bool _compiled{ false };
	};

	/**
	* Setupラムダに渡されるビルダー。パスのリソースアクセスを宣言する。
	* Read/Writeは宣言したアクセスに対応するバリアの自動発行を保証する。
	*/
	class RenderGraphBuilder final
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

		/** 読み取りアクセスを宣言する。accessはSrvPixel/SrvCompute/CopySrc等のRead系であること。 */
		RGTextureHandle Read(RGTextureHandle handle, rhi::PipelineAccess access);
		RGBufferHandle Read(RGBufferHandle handle, rhi::PipelineAccess access);

		/** 書き込みアクセスを宣言する。新しいバージョンのハンドルを返す。 */
		[[nodiscard]] RGTextureHandle Write(RGTextureHandle handle, rhi::PipelineAccess access);
		[[nodiscard]] RGBufferHandle Write(RGBufferHandle handle, rhi::PipelineAccess access);

		/** カラーターゲットとして使用する(Rasterパス専用)。新しいバージョンのハンドルを返す。 */
		[[nodiscard]] RGTextureHandle UseColorTarget(RGTextureHandle handle, rhi::RenderTargetAction action,
			const LinearColor& clearColor = {}, uint8_t mipLevel = 0);

		/** デプスターゲットとして使用する(Rasterパス専用)。 */
		[[nodiscard]] RGTextureHandle UseDepthTarget(RGTextureHandle handle, rhi::DepthStencilTargetAction action,
			float clearDepth = 0.0f, bool readOnly = false);

		/** 出力が消費されなくてもパスをカリングさせない。 */
		void SideEffect() { _pass._hasSideEffect = true; }

	private:
		void ValidateAccess([[maybe_unused]] rhi::PipelineAccess access) const
		{
			// 非同期コンピュートパスはコンピュートキュー互換のアクセスしか宣言できない。
			ZEN_EXPECTS(!_pass._asyncCompute || rhi::IsComputeQueueCompatible(access));
		}

		RenderGraph& _renderGraph;
		RenderGraphPass& _pass;
		uint16_t _passIndex;
	};

	template<typename PassData, typename SetupFn, typename ExecuteFn>
	inline const PassData& RenderGraph::AddPassInternal(const char8_t* name, RGPassType type, bool asyncCompute, SetupFn&& setup, ExecuteFn&& execute)
	{
		static_assert(std::is_invocable_v<SetupFn, RenderGraphBuilder&, PassData&>,
			"Setup must be callable as setup(RenderGraphBuilder&, PassData&)");
		static_assert(sizeof(ExecuteFn) < 2048, "Execute() lambda is capturing too much data.");
		// モノトニックアロケータ上に確保されデストラクタが呼ばれないため、自明に破棄可能であること。
		static_assert(std::is_trivially_destructible_v<PassData>, "PassData must be trivially destructible.");
		static_assert(std::is_trivially_destructible_v<ExecuteFn>, "Execute lambda captures must be trivially destructible.");

		ZEN_EXPECTS(!_compiled);
		ZEN_EXPECTS(type != RGPassType::Raster || !asyncCompute); // Rasterは非同期にできない。

		auto* executor{ _allocator.new_object<TRenderGraphLambdaExecutor<PassData, ExecuteFn>>(std::forward<ExecuteFn>(execute)) };
		RenderGraphPass* pass{ _allocator.new_object<RenderGraphPass>(name, type, asyncCompute, _allocator) };
		pass->_executor = executor;

		const uint16_t passIndex{ static_cast<uint16_t>(_passes.size()) };
		_passes.push_back(pass);

		RenderGraphBuilder builder{ *this, *pass, passIndex };
		setup(builder, executor->GetPassData());

		return executor->GetPassData();
	}
}
