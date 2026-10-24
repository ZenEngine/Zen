#pragma once
#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <new>
#include <utility>
#include <vector>

namespace zen
{
	/**
	* 並行スロットマップ(ハンドル式)。**ゲームのフレーム境界で Free を一括回収する**前提に特化した設計。
	*
	* フレーム境界が「grace period(epoch)」になるため、ハザードポインタ/RCU 無しで以下が成り立つ:
	*  - **Get はロックフリー**: ページ式で要素アドレスが不変。`pages[i]` を atomic load して generation を照合するだけ。
	*  - **Allocate / Free はほぼ wait-free**: それぞれ単一の `fetch_add`(フリーカーソル / フリードカーソル)。
	*  - **Reclaim はフレーム境界で単一スレッド**: 他アクセスが無い安全点なのでロック不要。
	*
	* スレッディング契約:
	*  - フレーム中(Reclaim 以外): `Allocate` / `Get` / `Free` を複数スレッドから同時に呼んでよい。
	*  - `Reclaim` は **他のどの操作とも同時に呼ばない**(フレーム境界の単独実行)。
	*
	* 寿命のセマンティクス(フレーム整合): `Free` してもそのフレーム中は generation を据え置くため、
	* 同フレーム内の `Get` はまだ有効値を返す(物理メモリは Reclaim まで生存)。完全な即時無効化が必要なら
	* `Free` 時に generation を上げる版にできるが、既定はフレーム整合(最速)。
	*
	* generation の最下位ビットを生死フラグに使う(奇=生存 / 偶=空き)。
	*/
	template<typename T, std::size_t PageSizeLog2 = 10>
	class TConcurrentSlotMap final
	{
	public:
		static constexpr std::uint32_t PageSize = std::uint32_t{ 1 } << PageSizeLog2;
		static constexpr std::uint32_t SlotMask = PageSize - 1;

		struct Handle final
		{
			std::uint32_t index{ 0xFFFFFFFFu };
			std::uint32_t generation{ 0 };

			[[nodiscard]] constexpr bool IsValid() const noexcept { return index != 0xFFFFFFFFu; }
			[[nodiscard]] constexpr bool operator==(const Handle&) const noexcept = default;
		};

		explicit TConcurrentSlotMap(std::uint32_t maxPages = 4096, std::size_t initialFreeBudget = 65536)
			: _maxPages{ maxPages }
			, _pages{ new std::atomic<Page*>[maxPages] }
			, _initialFreeBudget{ initialFreeBudget }
		{
			for (std::uint32_t i{ 0 }; i < maxPages; ++i)
			{
				_pages[i].store(nullptr, std::memory_order_relaxed);
			}
			// フレーム中はサイズ不変なので、最初のフレーム用に初期容量を確保しておく(Reclaim で総容量まで拡張)。
			_freed.resize(initialFreeBudget, 0u);
		}

		~TConcurrentSlotMap()
		{
			const std::uint32_t high{ _highWater.load(std::memory_order_relaxed) };
			for (std::uint32_t i{ 0 }; i < high; ++i)
			{
				Slot& slot{ SlotAt(i) };
				if (slot.generation.load(std::memory_order_relaxed) & 1u) // 生存中
				{
					slot.Ptr()->~T();
				}
			}
			const std::uint32_t pageCount{ _pageCount.load(std::memory_order_relaxed) };
			for (std::uint32_t i{ 0 }; i < pageCount; ++i)
			{
				delete _pages[i].load(std::memory_order_relaxed);
			}
			delete[] _pages;
		}

		TConcurrentSlotMap(const TConcurrentSlotMap&) = delete;
		TConcurrentSlotMap& operator=(const TConcurrentSlotMap&) = delete;

		//------------------------------------------------------------------
		// フレーム中(多スレッド可)
		//------------------------------------------------------------------

		/** 要素を構築してハンドルを返す。複数スレッドから同時呼び出し可。 */
		template<typename... Args>
		[[nodiscard]] Handle Emplace(Args&&... args)
		{
			const std::uint32_t index{ ClaimIndex() };
			EnsureCapacity(index);

			Slot& slot{ SlotAt(index) };
			::new (slot.storage) T(std::forward<Args>(args)...);

			// このスロットを取ったのは自分だけ(カーソルが一意な index を配る)ので、この generation 更新は競合しない。
			const std::uint32_t generation{ slot.generation.load(std::memory_order_relaxed) + 1u }; // 偶→奇(生存)
			slot.generation.store(generation, std::memory_order_release); // 構築の可視性を release で保証
			return Handle{ index, generation };
		}

		/** ハンドルから要素へのポインタ。無効(失効/未割当)なら nullptr。ロックフリー。 */
		[[nodiscard]] T* Get(Handle handle) noexcept
		{
			if (!handle.IsValid() || handle.index >= _highWater.load(std::memory_order_acquire))
			{
				return nullptr;
			}
			Slot* const slot{ TrySlotAt(handle.index) };
			if (slot == nullptr || slot->generation.load(std::memory_order_acquire) != handle.generation)
			{
				return nullptr;
			}
			return slot->Ptr();
		}

		[[nodiscard]] const T* Get(Handle handle) const noexcept
		{
			return const_cast<TConcurrentSlotMap*>(this)->Get(handle);
		}

		[[nodiscard]] bool IsValid(Handle handle) noexcept { return Get(handle) != nullptr; }

		/**
		* 解放を予約する(実際の破棄/再利用は次の Reclaim)。複数スレッドから同時呼び出し可。
		* フレーム整合: このフレーム中は Get がまだ有効値を返す。
		*/
		void Free(Handle handle)
		{
			if (Get(handle) == nullptr) // 無効/失効/Reclaim 後の二重解放はここで弾く
			{
				return;
			}
			const std::size_t cursor{ _freedCursor.fetch_add(1, std::memory_order_acq_rel) };
			ZEN_ASSERT(cursor < _freed.size()); // Reclaim で容量分を確保済み(同フレーム alloc+free 超過は想定外)
			_freed[cursor] = handle.index;
		}

		//------------------------------------------------------------------
		// フレーム境界(単一スレッド・他アクセス無し)
		//------------------------------------------------------------------

		/** 予約された解放をまとめて処理し、次フレームの空きリストを構築する。 */
		void Reclaim()
		{
			const std::size_t freedCount{ _freedCursor.load(std::memory_order_relaxed) };

			// 1) 今フレーム解放分を破棄して空きにする(generation 偶数化)。二重解放は parity で冪等に弾く。
			_recycled.clear();
			for (std::size_t i{ 0 }; i < freedCount; ++i)
			{
				const std::uint32_t index{ _freed[i] };
				Slot& slot{ SlotAt(index) };
				const std::uint32_t generation{ slot.generation.load(std::memory_order_relaxed) };
				if (generation & 1u) // まだ生存 → 破棄
				{
					slot.Ptr()->~T();
					slot.generation.store(generation + 1u, std::memory_order_relaxed); // 奇→偶(空き)
					_recycled.push_back(index);
				}
			}

			// 2) 次フレームの空きリスト = 「未消費の旧空き」+「今回新たに空いた分」。
			const std::size_t consumed{ _freeCursor.load(std::memory_order_relaxed) };
			std::vector<std::uint32_t> nextFree;
			nextFree.reserve((_free.size() > consumed ? _free.size() - consumed : 0) + _recycled.size());
			for (std::size_t i{ consumed }; i < _free.size(); ++i)
			{
				nextFree.push_back(_free[i]);
			}
			for (const std::uint32_t index : _recycled)
			{
				nextFree.push_back(index);
			}
			_free.swap(nextFree);

			// 3) カーソルを巻き戻し、解放バッファを「次フレームで起こり得る最大解放数(=総スロット数)」まで拡張する
			//    (縮小はしない。フレーム中はサイズ不変に保つ)。
			_freeCursor.store(0, std::memory_order_relaxed);
			_freedCursor.store(0, std::memory_order_relaxed);
			const std::size_t want{ std::max<std::size_t>(_capacity.load(std::memory_order_relaxed), _initialFreeBudget) };
			if (_freed.size() < want)
			{
				_freed.resize(want, 0u);
			}
		}

		/** 現在割り当て中の要素数(Reclaim 時点の概算。デバッグ/計測用)。 */
		[[nodiscard]] std::uint32_t AliveCountSlow() const noexcept
		{
			std::uint32_t alive{ 0 };
			const std::uint32_t high{ _highWater.load(std::memory_order_relaxed) };
			for (std::uint32_t i{ 0 }; i < high; ++i)
			{
				if (SlotAt(i).generation.load(std::memory_order_relaxed) & 1u) { ++alive; }
			}
			return alive;
		}

	private:
		struct Slot final
		{
			alignas(T) std::byte storage[sizeof(T)];
			std::atomic<std::uint32_t> generation{ 0 }; // 0=未使用, 奇=生存, 偶(>0)=空き
			[[nodiscard]] T* Ptr() noexcept { return reinterpret_cast<T*>(storage); }
		};

		struct Page final
		{
			Slot slots[PageSize];
		};

		[[nodiscard]] std::uint32_t ClaimIndex()
		{
			const std::size_t cursor{ _freeCursor.fetch_add(1, std::memory_order_acq_rel) };
			if (cursor < _free.size())
			{
				return _free[cursor]; // フレーム中は不変の配列を読むだけ(安全)
			}
			return _highWater.fetch_add(1, std::memory_order_acq_rel); // 空き尽き → 新規スロット
		}

		void EnsureCapacity(std::uint32_t index)
		{
			if (index < _capacity.load(std::memory_order_acquire))
			{
				return;
			}
			// 稀: 新規ページ追加。フレーム中の追加はここだけ短くロックする(Get/Emplace の高速路は触れない)。
			std::lock_guard<std::mutex> guard{ _growMutex };
			while (index >= _capacity.load(std::memory_order_relaxed))
			{
				const std::uint32_t pageCount{ _pageCount.load(std::memory_order_relaxed) };
				ZEN_ASSERT(pageCount < _maxPages);
				_pages[pageCount].store(new Page(), std::memory_order_release);
				_pageCount.store(pageCount + 1u, std::memory_order_release);
				_capacity.store((pageCount + 1u) * PageSize, std::memory_order_release);
			}
		}

		[[nodiscard]] Slot& SlotAt(std::uint32_t index) const noexcept
		{
			Page* const page{ _pages[index >> PageSizeLog2].load(std::memory_order_acquire) };
			return page->slots[index & SlotMask];
		}

		[[nodiscard]] Slot* TrySlotAt(std::uint32_t index) const noexcept
		{
			const std::uint32_t pageIndex{ index >> PageSizeLog2 };
			if (pageIndex >= _pageCount.load(std::memory_order_acquire))
			{
				return nullptr;
			}
			Page* const page{ _pages[pageIndex].load(std::memory_order_acquire) };
			return page == nullptr ? nullptr : &page->slots[index & SlotMask];
		}

		// ページ表(アドレス安定・追加のみ)。Get は atomic load で参照する。
		std::uint32_t _maxPages;
		std::atomic<Page*>* _pages;
		std::size_t _initialFreeBudget;
		std::atomic<std::uint32_t> _pageCount{ 0 };
		std::atomic<std::uint32_t> _capacity{ 0 }; // = _pageCount * PageSize

		// 割り当て: 境界で作る空きリストをカーソルで消費 → 尽きたら highWater。
		std::vector<std::uint32_t> _free;          // フレーム中は不変
		std::atomic<std::size_t> _freeCursor{ 0 };
		std::atomic<std::uint32_t> _highWater{ 0 };

		// 解放: フレーム中はカーソルで index を積むだけ。Reclaim で処理。
		std::vector<std::uint32_t> _freed;         // フレーム中はサイズ不変(Reclaim で確保)
		std::atomic<std::size_t> _freedCursor{ 0 };
		std::vector<std::uint32_t> _recycled;      // Reclaim 内の作業用

		std::mutex _growMutex; // ページ追加の稀な経路のみ
	};
}
