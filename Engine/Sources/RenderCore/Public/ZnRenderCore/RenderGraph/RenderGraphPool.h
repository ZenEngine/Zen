#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRhi/RhiFwd.h>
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
		*/
		void ReleaseTexture(uint32_t allocationId, rhi::PipelineAccess accessUnion);

		[[nodiscard]] AcquiredBuffer AcquireBuffer(const rhi::BufferDesc& desc, const char8_t* name);
		void ReleaseBuffer(rhi::BufferHandle handle, rhi::PipelineAccess lastAccess);

		/** フレーム終わりに呼ぶ。キャッシュのエージングとアクセス履歴の繰り越しを行う。 */
		void EndFrame();

		//------------------------------------------------------------------
		// デバッグ・可視化(RenderGraphDebugWindow のヒープレイアウト表示用)
		//------------------------------------------------------------------

		[[nodiscard]] uint32_t DebugHeapCount() const noexcept { return static_cast<uint32_t>(_heaps.size()); }
		[[nodiscard]] uint64_t DebugHeapSizeInBytes(uint32_t heapIndex) const noexcept
		{
			return heapIndex < _heaps.size()
				? static_cast<uint64_t>(_heaps[heapIndex].sizeInPages) * PageSizeInBytes : 0;
		}
		/** Compile-only 経路を含むプール返却漏れの診断用。 */
		[[nodiscard]] uint32_t DebugInUseBufferCount() const noexcept;

	private:
		static constexpr uint64_t PageSizeInBytes{ 64 * 1024 }; // D3D12のPlacedアライメント単位。
		static constexpr uint32_t DefaultHeapPages{ 2048 };     // 128MB
		static constexpr uint32_t FramesUntilEviction{ 16 };

		struct TransientHeap final
		{
			rhi::HeapHandle heap{};
			std::unique_ptr<OffsetAllocator::Allocator> allocator{}; // ページ単位で管理。
			uint32_t sizeInPages{ 0 };
			/** 今フレームこれまでにこのヒープ上で行われたアクセスの和集合。 */
			rhi::PipelineAccess frameAccessUnion{ rhi::PipelineAccess::Undefined };
			/** 前フレーム以前のアクセスの和集合(フレームを跨ぐエイリアスの同期用)。 */
			rhi::PipelineAccess lastFrameAccessUnion{ rhi::PipelineAccess::Undefined };
		};

		struct TextureAllocation final
		{
			uint16_t heapIndex{ 0 };
			OffsetAllocator::Allocation allocation{};
			bool active{ false };
		};

		struct PlacedTextureEntry final
		{
			rhi::TextureDesc desc{};
			uint16_t heapIndex{ 0 };
			uint64_t offsetInBytes{ 0 };
			rhi::TextureHandle handle{};
			uint32_t framesSinceUse{ 0 };
		};

		struct BufferEntry final
		{
			rhi::BufferDesc desc{};
			rhi::BufferHandle handle{};
			rhi::PipelineAccess lastAccess{ rhi::PipelineAccess::Undefined };
			uint32_t framesSinceUse{ 0 };
			bool inUse{ false };
		};

		[[nodiscard]] rhi::TextureHandle GetOrCreatePlacedTexture(const rhi::TextureDesc& desc, const char8_t* name, uint16_t heapIndex, uint64_t offsetInBytes);

		rhi::Device& _device;
		std::vector<TransientHeap> _heaps{};
		std::vector<TextureAllocation> _allocations{};
		std::vector<uint32_t> _freeAllocationIds{};
		std::vector<PlacedTextureEntry> _placedTextures{};
		std::vector<BufferEntry> _buffers{};
	};
}
