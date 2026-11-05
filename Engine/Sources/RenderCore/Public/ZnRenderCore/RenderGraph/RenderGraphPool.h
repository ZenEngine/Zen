#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnCore/Strings/String.h>
#include <offsetAllocator.hpp>
#include <memory>
#include <vector>

namespace zen
{
	/**
	* RenderGraphのトランジェントリソース用の永続アロケータ。
	*
	* テクスチャ: GPUヒープをOffsetAllocatorで時分割し、Placedリソースとして配置する。
	*   フレーム内で寿命が重ならないリソースは同じメモリにエイリアスされる。
	*   Placedテクスチャ自体は(ヒープ, オフセット, Desc)でキャッシュされ、定常状態では生成コストゼロ。
	*   ヒープは RT/UAV の置き場なので常駐優先度 High で作る(VRAM 不足時に退避されにくくする)。
	*   割り当てが FramesUntilHeapRelease フレーム続けて無いヒープは破棄する(リサイズ等で増えたヒープが残り続けて
	*   VRAM 予算を圧迫しないように)。破棄したヒープの index は空きスロットとして次の新規ヒープが再利用する。
	*
	* バッファ: Descマッチの単純なプール(エイリアシング対象外)。
	*/
	class ZNRENDERCORE_API RenderGraphResourcePool final
	{
	public:
		explicit RenderGraphResourcePool(rhi::Device& device);
		~RenderGraphResourcePool();

		RenderGraphResourcePool(const RenderGraphResourcePool&) = delete;
		RenderGraphResourcePool& operator=(const RenderGraphResourcePool&) = delete;

		struct TransientTexture final
		{
			rhi::TextureHandle handle{};
			/**
			* このメモリを共有していた可能性のある先行アクセスの和集合。
			* 最初の使用時にdiscard付きTextureBarrierのbeforeとして使うこと。
			* Undefinedなら未使用領域(同期不要)。
			*/
			rhi::PipelineAccess aliasingBefore{ rhi::PipelineAccess::Undefined };
			uint32_t allocationId{ 0xFFFFFFFFu };

			/**
			* この割り当てと**範囲(ページ)が重なる**メモリを**今グラフ内で**解放した最後のバッチ index
			* ([0]=Graphics, [1]=Compute。0xFFFF = なし)。同じヒープでも範囲が重ならない解放は含めない
			* (含めると待ち点が不要に早まる。Docs/Design/RenderGraphQueueWaitPoints.md)。
			* 取得側バッチと**別キュー**の解放バッチがあれば、コンパイルが wait edge を張ること(エイリアスは
			* 同一キュー内ならサブミット順で安全だが、キューを跨ぐと GPU が並走して前リソースの使用中メモリへ
			* 書き込みうる)。グラフを跨ぐ分は Execute 末尾のフレームジョイン+先頭コンピュートのタイムライン待ちが吸収する。
			*/
			uint16_t releaseBatch[2]{ 0xFFFF, 0xFFFF };

			// 配置情報(デバッグ・可視化用)。
			uint16_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			uint64_t sizeInBytes{ 0 };
		};

		struct AcquiredBuffer final
		{
			rhi::BufferHandle handle{};
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
		};

		/** トランジェントテクスチャのメモリを割り当て、Placedテクスチャを返す。 */
		[[nodiscard]] TransientTexture AcquireTexture(const rhi::TextureDesc& desc, const char8_t* name);

		/**
		* メモリ範囲を解放する(以降のAcquireがこの範囲にエイリアスできるようになる)。
		* accessUnionにはこのリソースが受けた全アクセスの和集合を渡すこと。
		* releaseQueue/releaseBatchIndex = 最終使用バッチ(コンパイル中の解放のみ。0xFFFF = 追跡外 =
		* Execute 後のクリーンアップ等)。0xFFFF でなければ解放した範囲 {heap, ページ範囲, queue, batch} を
		* 今グラフの解放一覧へ積み、範囲の重なる後続の Acquire が releaseBatch(別キューなら wait edge)として受け取る。
		*/
		void ReleaseTexture(uint32_t allocationId, rhi::PipelineAccess accessUnion,
			rhi::CommandQueueType releaseQueue = rhi::CommandQueueType::Graphics,
			uint16_t releaseBatchIndex = 0xFFFF);

		/** グラフのコンパイル冒頭で呼ぶ(解放範囲の一覧はグラフローカルなバッチ index を持つためグラフ毎にリセット)。 */
		void ResetReleaseBatches();

		[[nodiscard]] AcquiredBuffer AcquireBuffer(const rhi::BufferDesc& desc, const char8_t* name);
		void ReleaseBuffer(rhi::BufferHandle handle, rhi::PipelineAccess lastAccess);

		/** フレーム終わりに呼ぶ。キャッシュのエージング・アクセス履歴の繰り越し・使われないヒープの破棄を行う。 */
		void EndFrame();

		/**
		* 「最初の使用が読み取り」の一時テクスチャを名前で記録し、初回だけ true を返す(グラフは毎フレーム作り直されるので、
		* 1 回だけ警告するための記憶はプールが持つ)。エイリアスしたページは DISCARD で再利用されるため、未書き込みの読みはゴミを読む。
		*/
		[[nodiscard]] bool NoteReadBeforeWriteTransient(const char8_t* name);

		//------------------------------------------------------------------
		// デバッグ・可視化(RenderGraphDebugWindow のヒープレイアウト表示用)
		//------------------------------------------------------------------

		/** ヒープのスロット数(破棄済みの空きスロットを含む。空きスロットのサイズは 0)。 */
		[[nodiscard]] uint32_t DebugHeapCount() const noexcept { return static_cast<uint32_t>(_heaps.size()); }
		/** 生存しているヒープの数。 */
		[[nodiscard]] uint32_t DebugLiveHeapCount() const noexcept;
		[[nodiscard]] uint64_t DebugHeapSizeInBytes(uint32_t heapIndex) const noexcept
		{
			return heapIndex < _heaps.size()
				? static_cast<uint64_t>(_heaps[heapIndex].sizeInPages) * PageSizeInBytes : 0;
		}
		/** Compile-only 経路を含むプール返却漏れの診断用。 */
		[[nodiscard]] uint32_t DebugInUseBufferCount() const noexcept;

		/**
		* メモリの内訳(GPU メモリのダンプ・VRAM ビュー用。Docs/Design/GpuMemoryView.md)。値は「直近に終わったフレーム」
		* (EndFrame 時点)のもの。ヒープの数字は 3 系統を分けて持つ:
		*   - sizeBytes        = 実際に確保しているヒープの大きさ(VRAM を占める量)
		*   - peakUsedBytes    = そのフレームで同時に生きていたテクスチャの最大(寿命を重ねて詰めた後)
		*   - そのフレームで取得したテクスチャ(textures)の sizeBytes の合計 = エイリアシングが無かった場合の量
		*     (論理サイズ。重なるので合計は実メモリではない)
		* placedTextures は Placed テクスチャの見出しのキャッシュ(同じ場所・同じ desc なら別の論理リソースでも 1 件を共有し、
		* 使われなくなっても FramesUntilEviction までは残る)なので、論理サイズの集計には textures を使う。
		*/
		struct HeapMemoryStats final
		{
			uint32_t heapIndex{ 0 };
			uint64_t sizeBytes{ 0 };
			uint64_t peakUsedBytes{ 0 };
			uint32_t liveAllocations{ 0 };
			uint32_t idleFrames{ 0 };        // 割り当ての無いフレームが続いた数(FramesUntilHeapRelease で破棄)
		};
		struct PlacedTextureMemoryStats final
		{
			String name{};
			uint32_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			uint64_t sizeBytes{ 0 };          // 配置要件のサイズ(論理サイズ)
			uint32_t framesSinceUse{ 0 };     // 使っていないフレーム数(EndFrame で 1 増える = 1 なら直近に終わったフレームで使った。FramesUntilEviction で見出しを破棄)
		};
		/** 直近に終わったフレームで取得したテクスチャ 1 回分(取得 1 回 = 1 件。名前は取得時のもの)。 */
		struct TransientTextureMemoryStats final
		{
			String name{};
			uint32_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			uint64_t sizeBytes{ 0 };          // 配置要件のサイズ(論理サイズ)
		};
		struct BufferMemoryStats final
		{
			String name{};
			uint64_t sizeBytes{ 0 };
			bool inUse{ false };
			uint32_t framesSinceUse{ 0 };
		};
		struct MemoryStats final
		{
			std::vector<HeapMemoryStats> heaps{};             // 生きているヒープだけ
			std::vector<TransientTextureMemoryStats> textures{};      // 直近に終わったフレームの取得(論理リソース)
			std::vector<PlacedTextureMemoryStats> placedTextures{};  // Placed テクスチャの見出しのキャッシュ
			std::vector<BufferMemoryStats> buffers{};         // バッファはエイリアシングしない(desc 一致で使い回す)
			uint32_t framesUntilHeapRelease{ 0 };
			uint32_t framesUntilEviction{ 0 };
		};
		[[nodiscard]] MemoryStats CollectMemoryStats() const;

	private:
		static constexpr uint64_t PageSizeInBytes{ 64 * 1024 }; // D3D12のPlacedアライメント単位。
		static constexpr uint32_t DefaultHeapPages{ 2048 };     // 128MB
		static constexpr uint32_t FramesUntilEviction{ 16 };
	public:
		/** 割り当ての無いフレームがこれだけ続いたヒープを破棄する(Placed テクスチャの破棄より長く取る)。 */
		static constexpr uint32_t FramesUntilHeapRelease{ 64 };
	private:

		struct TransientHeap final
		{
			rhi::HeapHandle heap{};
			std::unique_ptr<OffsetAllocator::Allocator> allocator{}; // ページ単位で管理。
			uint32_t sizeInPages{ 0 };
			/** 今フレームこれまでにこのヒープ上で行われたアクセスの和集合。 */
			rhi::PipelineAccess frameAccessUnion{ rhi::PipelineAccess::Undefined };
			/** 前フレーム以前のアクセスの和集合(フレームを跨ぐエイリアスの同期用)。 */
			rhi::PipelineAccess lastFrameAccessUnion{ rhi::PipelineAccess::Undefined };
			/** 未解放の割り当て数。 */
			uint32_t liveAllocations{ 0 };
			/** 割り当ての無いフレームが続いた数(FramesUntilHeapRelease で破棄)。 */
			uint32_t idleFrames{ 0 };
			/** 今フレームに割り当てがあったか。 */
			bool usedThisFrame{ false };
			/** 生きている割り当てのページ数(ReleaseTexture で減る)。 */
			uint32_t usedPages{ 0 };
			/** 今フレームの usedPages の最大 / 直近に終わったフレームの最大(CollectMemoryStats が返す)。 */
			uint32_t peakPagesThisFrame{ 0 };
			uint32_t peakPagesLastFrame{ 0 };

			[[nodiscard]] bool IsLive() const noexcept { return heap.IsValid(); }
		};

		struct TextureAllocation final
		{
			uint16_t heapIndex{ 0 };
			OffsetAllocator::Allocation allocation{};
			uint32_t numPages{ 0 };
			bool active{ false };
		};

		/**
		* 今グラフ内で解放したメモリ範囲 1 件(ReleaseTexture でバッチ index 付きの解放だけ積む。ResetReleaseBatches で空に戻る)。
		* 範囲はページ単位(割り当ての粒度。ページが重ならなければバイト範囲も重ならない)。
		*/
		struct ReleasedRange final
		{
			uint16_t heapIndex{ 0 };
			uint32_t firstPage{ 0 };
			uint32_t numPages{ 0 };
			rhi::CommandQueueType queue{ rhi::CommandQueueType::Graphics };
			uint16_t batchIndex{ 0xFFFF };
		};

		struct PlacedTextureEntry final
		{
			rhi::TextureDesc desc{};
			uint16_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			rhi::TextureHandle handle{};
			uint32_t framesSinceUse{ 0 };
			uint64_t sizeInBytes{ 0 }; // 配置要件のサイズ(診断用)
			String name{};             // 生成時の名前(診断用)
		};

		struct BufferEntry final
		{
			rhi::BufferDesc desc{};
			rhi::BufferHandle handle{};
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
			uint32_t framesSinceUse{ 0 };
			bool inUse{ false };
			String name{}; // 生成時の名前(診断用)
		};

		/** フレーム内の取得 1 回分(診断用)。名前は nameChars の [nameOffset, nameOffset + nameLength)(毎フレームの確保を避ける)。 */
		struct FrameAcquisition final
		{
			uint32_t nameOffset{ 0 };
			uint32_t nameLength{ 0 };
			uint16_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			uint64_t sizeInBytes{ 0 };
		};
		struct FrameAcquisitionLog final
		{
			std::vector<FrameAcquisition> entries{};
			std::vector<char8_t> nameChars{};
		};

		[[nodiscard]] rhi::TextureHandle GetOrCreatePlacedTexture(const rhi::TextureDesc& desc, const char8_t* name, uint16_t heapIndex,
			uint64_t offsetInBytes, uint64_t sizeInBytes);

		rhi::Device& _device;
		std::vector<TransientHeap> _heaps{};
		std::vector<TextureAllocation> _allocations{};
		std::vector<uint32_t> _freeAllocationIds{};
		/** 今グラフ内の解放範囲(グラフのコンパイル中だけ育つ。容量は使い回す)。 */
		std::vector<ReleasedRange> _releasedRanges{};
		std::vector<PlacedTextureEntry> _placedTextures{};
		std::vector<BufferEntry> _buffers{};
		/** 今フレームの取得 / 直近に終わったフレームの取得(EndFrame で入れ替える。CollectMemoryStats は後者を返す)。 */
		FrameAcquisitionLog _thisFrameAcquisitions{};
		FrameAcquisitionLog _lastFrameAcquisitions{};
		/** 警告済みの「最初の使用が読み取り」の一時テクスチャ名(少数。線形探索)。 */
		std::vector<String> _warnedReadBeforeWriteTransients{};
	};
}
