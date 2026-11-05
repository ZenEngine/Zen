#include <ZnCore/Memory/Memory.h>

#include "MemoryBackend.h"
#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/BuildConfig.h>


#include <algorithm>
#include <atomic>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string_view>
#include <cstdint>
#include <cstddef>
#include <source_location>

#if ZEN_MEMORY_TRACKING
	#include <mutex>
	#include <shared_mutex>
#endif

namespace zen::Memory
{
	namespace
	{
		constexpr uint64_t AllocationMagic{ 0x5A454E4D454D4F52ull };

		struct alignas(std::max_align_t) AllocationHeader final
		{
			uint64_t magic;
			uint64_t id;
			size_t requestedSize;
			size_t alignment;
			void* backendPointer;
			Tag tag;
			const char* file;
			const char* function;
			uint32_t line;
			// リーク追跡(ZEN_MEMORY_TRACKING の構成で、有効にしたときだけ使う)。
			// linked は分割リストのロックの中でだけ書き換える(読むのはロックの外でもよい = atomic_ref で読む)。
			uint32_t linked;
			uint64_t trackedGeneration;
			AllocationHeader* previous;
			AllocationHeader* next;
		};

		std::atomic<uint64_t> GAllocationCount{ 0 };
		std::atomic<uint64_t> GAllocatedBytes{ 0 };
		std::atomic<uint64_t> GNextAllocationId{ 1 };
		std::atomic<uint64_t> GTotalAllocations{ 0 };
		std::atomic<const TraceHooks*> GTraceHooks{ nullptr };
		std::atomic<OutOfMemoryHandler> GOutOfMemoryHandler{ nullptr };
		std::atomic<void*> GOutOfMemoryContext{ nullptr };

		// 致命的な誤用(他所のポインタの解放・有効化を忘れたリーク検査など)は黙って続けずに止める。
		[[noreturn]] void FailLoud(std::u8string_view message) noexcept
		{
			PlatformMisc::WriteToStdErr(message);
			std::abort();
		}

#if ZEN_MEMORY_TRACKING
		// ===== リーク追跡(Docs/Design/MemoryProfiling.md §3「リーク追跡の有効化」)=====
		// 既定は無効。全確保を 1 本のロックに並ばせない(cook のホスト DLL が並列に動く Debug 構成で、旧実装の
		// 単一スピンロックが全確保を直列化していた。EditorPerfMeasurement.md §8.1)。
		//
		// 同期の確定点:
		//  - 状態(参照カウント・世代)は GStateLock で守る。確保は「たぶん有効」なら状態ロックを共有で取り、その中で
		//    状態を読み直してからつなぐ(ロック順 = 状態 → 分割)。開始・停止は排他(取れた時点で処理中の登録は終わっている)。
		//  - linked の変更は必ず分割リストのロックの中。解放はロックの中で読み直してから外す(表を捨てる側と同じロックで同期)。
		constexpr size_t ShardCount{ 64 };

		struct Shard final
		{
			std::shared_mutex lock;
			AllocationHeader* head{ nullptr };
		};

		// 定数初期化(他の翻訳単位の静的初期化から new が来ても、ここは既に使える状態にする)。
		constinit Shard GShards[ShardCount]{};
		constinit std::shared_mutex GStateLock{};
		uint32_t GTrackingRefCount{ 0 };              // GStateLock の中でだけ読み書き
		std::atomic<uint64_t> GTrackingGeneration{ 0 };
		std::atomic<bool> GTrackingMaybeOn{ false };  // 高速経路の判定用(確定は状態ロックの中で)

		[[nodiscard]] Shard& ShardOf(const AllocationHeader* header) noexcept
		{
			const uint64_t key{ static_cast<uint64_t>(reinterpret_cast<uintptr_t>(header)) >> 4 };
			return GShards[(key * 0x9E3779B97F4A7C15ull) >> (64 - 6)];
		}

		[[nodiscard]] std::atomic_ref<uint32_t> LinkedFlag(AllocationHeader* header) noexcept
		{
			return std::atomic_ref<uint32_t>{ header->linked };
		}

		void LinkIfTracking(AllocationHeader* header) noexcept
		{
			const std::shared_lock state{ GStateLock };
			if (GTrackingRefCount == 0)
			{
				return; // 「たぶん有効」を読んだ後に停止された
			}
			Shard& shard{ ShardOf(header) };
			const std::unique_lock lock{ shard.lock };
			header->trackedGeneration = GTrackingGeneration.load(std::memory_order_relaxed);
			header->previous = nullptr;
			header->next = shard.head;
			if (shard.head)
			{
				shard.head->previous = header;
			}
			shard.head = header;
			LinkedFlag(header).store(1, std::memory_order_release);
		}

		void UnlinkIfLinked(AllocationHeader* header) noexcept
		{
			Shard& shard{ ShardOf(header) };
			const std::unique_lock lock{ shard.lock };
			if (LinkedFlag(header).load(std::memory_order_relaxed) == 0)
			{
				return; // 表が捨てられた後(印はロックの中で下ろされている)
			}
			if (header->previous)
			{
				header->previous->next = header->next;
			}
			else
			{
				shard.head = header->next;
			}
			if (header->next)
			{
				header->next->previous = header->previous;
			}
			header->previous = nullptr;
			header->next = nullptr;
			LinkedFlag(header).store(0, std::memory_order_relaxed);
		}

		/// <summary>表を捨てる(状態ロックの排他を持って呼ぶ)。印は分割リストのロックの中で下ろす。</summary>
		void DiscardTrackedLocked() noexcept
		{
			for (Shard& shard : GShards)
			{
				const std::unique_lock lock{ shard.lock };
				for (AllocationHeader* header = shard.head; header; )
				{
					AllocationHeader* const next{ header->next };
					header->previous = nullptr;
					header->next = nullptr;
					LinkedFlag(header).store(0, std::memory_order_relaxed);
					header = next;
				}
				shard.head = nullptr;
			}
		}

		/// <summary>アンロードされる DLL を指す文字列を Core 所有の領域へ写す(写した領域は解放しない。追跡もしない)。</summary>
		[[nodiscard]] const char* CopyString(const char* text) noexcept
		{
			const size_t length{ std::strlen(text) };
			char* const copy{ static_cast<char*>(Backend::Allocate(length + 1)) };
			if (!copy)
			{
				return "<unloaded module>";
			}
			std::memcpy(copy, text, length + 1);
			return copy;
		}
#endif

		[[nodiscard]] size_t MemoryNormalizeAlignment(size_t alignment) noexcept
		{
			if (alignment < alignof(AllocationHeader))
			{
				alignment = alignof(AllocationHeader);
			}
			if ((alignment & (alignment - 1)) == 0)
			{
				return alignment;
			}

			size_t powerOfTwo{ 1 };
			while (powerOfTwo < alignment && powerOfTwo <= (std::numeric_limits<size_t>::max)() / 2)
			{
				powerOfTwo *= 2;
			}
			return powerOfTwo;
		}

		[[nodiscard]] AllocationHeader* HeaderFromPointer(const void* pointer) noexcept
		{
			return reinterpret_cast<AllocationHeader*>(
				reinterpret_cast<uintptr_t>(pointer) - sizeof(AllocationHeader));
		}
	}

	void* Allocate(
		size_t size,
		size_t alignment,
		const Tag tag,
		const std::source_location location) noexcept
	{
		if (size == 0)
		{
			size = 1;
		}
		alignment = MemoryNormalizeAlignment(alignment);
		if (size > (std::numeric_limits<size_t>::max)() - sizeof(AllocationHeader) - alignment)
		{
			ReportOutOfMemory("allocation size overflow", size, alignment, tag, location);
			return nullptr;
		}

		const size_t backendSize{ size + sizeof(AllocationHeader) + alignment - 1 };
		void* const backendPointer{ Backend::Allocate(backendSize) };
		if (!backendPointer)
		{
			ReportOutOfMemory("backend allocator returned null", size, alignment, tag, location);
			return nullptr;
		}

		const uintptr_t firstUserAddress{
			reinterpret_cast<uintptr_t>(backendPointer) + sizeof(AllocationHeader) };
		const uintptr_t userAddress{ (firstUserAddress + alignment - 1) & ~(alignment - 1) };
		AllocationHeader* const header{
			reinterpret_cast<AllocationHeader*>(userAddress - sizeof(AllocationHeader)) };

		header->magic = AllocationMagic;
		header->id = GNextAllocationId.fetch_add(1, std::memory_order_relaxed);
		header->requestedSize = size;
		header->alignment = alignment;
		header->backendPointer = backendPointer;
		header->tag = tag;
		header->file = location.file_name();
		header->function = location.function_name();
		header->line = location.line();
		header->linked = 0;
		header->trackedGeneration = 0;
		header->previous = nullptr;
		header->next = nullptr;
#if ZEN_MEMORY_TRACKING
		if (GTrackingMaybeOn.load(std::memory_order_relaxed))
		{
			LinkIfTracking(header);
		}
#endif

		GAllocationCount.fetch_add(1, std::memory_order_relaxed);
		GAllocatedBytes.fetch_add(size, std::memory_order_relaxed);
		GTotalAllocations.fetch_add(1, std::memory_order_relaxed);

		void* const pointer{ reinterpret_cast<void*>(userAddress) };
		if (const TraceHooks* hooks = GTraceHooks.load(std::memory_order_acquire);
			hooks && hooks->onAllocate)
		{
			hooks->onAllocate(pointer, size, tag);
		}
		return pointer;
	}

	void Deallocate(void* pointer) noexcept
	{
		if (!pointer)
		{
			return;
		}

		AllocationHeader* const header{ HeaderFromPointer(pointer) };
		if (header->magic != AllocationMagic)
		{
			FailLoud(u8"Memory::Deallocate received a pointer not owned by Zen memory.\n");
		}

		if (const TraceHooks* hooks = GTraceHooks.load(std::memory_order_acquire);
			hooks && hooks->onFree)
		{
			hooks->onFree(pointer, header->tag);
		}

#if ZEN_MEMORY_TRACKING
		if (LinkedFlag(header).load(std::memory_order_acquire) != 0)
		{
			UnlinkIfLinked(header);
		}
#endif
		GAllocationCount.fetch_sub(1, std::memory_order_relaxed);
		GAllocatedBytes.fetch_sub(header->requestedSize, std::memory_order_relaxed);
		void* const backendPointer{ header->backendPointer };
		header->magic = 0;
		Backend::Deallocate(backendPointer);
	}

	void* Reallocate(
		void* pointer,
		const size_t newSize,
		const size_t alignment,
		const Tag tag,
		const std::source_location location) noexcept
	{
		if (!pointer)
		{
			return Allocate(newSize, alignment, tag, location);
		}
		if (newSize == 0)
		{
			Deallocate(pointer);
			return nullptr;
		}

		// ヘッダを持つ構成は Allocate → コピー → Deallocate(統計・フック・追跡が通常の経路を通る。MemoryProfiling.md §3.1)。
		const size_t oldSize{ AllocationSize(pointer) };
		void* const replacement{ Allocate(newSize, alignment, tag, location) };
		if (!replacement)
		{
			return nullptr;
		}
		std::memcpy(replacement, pointer, oldSize < newSize ? oldSize : newSize);
		Deallocate(pointer);
		return replacement;
	}

	size_t AllocationSize(const void* pointer) noexcept
	{
		if (!pointer)
		{
			return 0;
		}
		const AllocationHeader* const header{ HeaderFromPointer(pointer) };
		return header->magic == AllocationMagic ? header->requestedSize : 0;
	}

	AllocatorBackend GetAllocatorBackend() noexcept
	{
		return Backend::GetKind();
	}

	Snapshot CaptureSnapshot() noexcept
	{
		uint64_t generation{ 0 };
#if ZEN_MEMORY_TRACKING
		{
			const std::shared_lock state{ GStateLock };
			generation = GTrackingRefCount > 0 ? GTrackingGeneration.load(std::memory_order_relaxed) : 0;
		}
#endif
		return Snapshot{
			.allocationCount = GAllocationCount.load(std::memory_order_relaxed),
			.allocatedBytes = GAllocatedBytes.load(std::memory_order_relaxed),
			.nextAllocationId = GNextAllocationId.load(std::memory_order_relaxed),
			.totalAllocations = GTotalAllocations.load(std::memory_order_relaxed),
			.leakTrackingGeneration = generation,
		};
	}

#if ZEN_MEMORY_TRACKING
	void SetLeakTracking(const bool enabled) noexcept
	{
		const std::unique_lock state{ GStateLock };
		if (enabled)
		{
			if (GTrackingRefCount++ == 0)
			{
				GTrackingGeneration.fetch_add(1, std::memory_order_relaxed);
				GTrackingMaybeOn.store(true, std::memory_order_release);
			}
			return;
		}
		if (GTrackingRefCount == 0)
		{
			FailLoud(u8"[Memory] SetLeakTracking(false) without a matching SetLeakTracking(true).\n");
		}
		if (--GTrackingRefCount == 0)
		{
			GTrackingMaybeOn.store(false, std::memory_order_release);
			DiscardTrackedLocked();
		}
	}

	uint64_t OutstandingAllocationsSince(const Snapshot& snapshot) noexcept
	{
		// 排他: 数えている間に開始・停止が交差しない(解放は分割リストのロックで並行してよい)。
		const std::unique_lock state{ GStateLock };
		if (snapshot.leakTrackingGeneration == 0 || GTrackingRefCount == 0
			|| snapshot.leakTrackingGeneration != GTrackingGeneration.load(std::memory_order_relaxed))
		{
			FailLoud(
				u8"[Memory] OutstandingAllocationsSince: the snapshot was not taken in the current leak-tracking session "
				u8"(enable it with Memory::SetLeakTracking / ScopedLeakTracking before CaptureSnapshot, and keep it enabled).\n");
		}
		uint64_t count{ 0 };
		for (Shard& shard : GShards)
		{
			const std::shared_lock lock{ shard.lock };
			for (const AllocationHeader* header = shard.head; header; header = header->next)
			{
				if (header->id >= snapshot.nextAllocationId)
				{
					++count;
				}
			}
		}
		return count;
	}

	void DumpLeaks() noexcept
	{
		// 出力(WriteToStdErr)は確保しうるので、分割リストのロックを持ったまま書かない(同じ分割を取りにいって止まる)。
		// 状態ロックの排他で新しい登録を止め、記録を追跡外の領域(バックエンド直)へ写してから、ロックの外で出す。
		struct Record final
		{
			uint64_t id;
			size_t size;
			Tag tag;
			const char* file;
			const char* function;
			uint32_t line;
		};
		Record* records{ nullptr };
		size_t recordCount{ 0 };
		bool enabled{ false };
		{
			const std::unique_lock state{ GStateLock };
			enabled = GTrackingRefCount > 0;
			size_t capacity{ 0 };
			for (Shard& shard : GShards)
			{
				const std::shared_lock lock{ shard.lock };
				for (const AllocationHeader* header = shard.head; header; header = header->next)
				{
					++capacity;
				}
			}
			// 登録は止めてあるので、2 回目の走査で増えることはない(解放で減るのはよい)。
			records = capacity > 0 ? static_cast<Record*>(Backend::Allocate(capacity * sizeof(Record))) : nullptr;
			for (Shard& shard : GShards)
			{
				const std::shared_lock lock{ shard.lock };
				for (const AllocationHeader* header = shard.head; header && records && recordCount < capacity; header = header->next)
				{
					records[recordCount++] = Record{
						header->id, header->requestedSize, header->tag, header->file, header->function, header->line };
				}
			}
		}
		if (!enabled)
		{
			PlatformMisc::WriteToStdErr(u8"[Memory] Leak tracking is not enabled (Memory::SetLeakTracking).\n");
			return;
		}

		char line[1024]{};
		const auto print = [&line](const int32_t length) noexcept
		{
			if (length > 0)
			{
				PlatformMisc::WriteToStdErr(std::u8string_view{
					reinterpret_cast<const char8_t*>(line),
					(std::min)(static_cast<size_t>(length), sizeof(line) - 1) });
			}
		};
		uint64_t bytes{ 0 };
		for (size_t index{ 0 }; index < recordCount; ++index)
		{
			const Record& record{ records[index] };
			bytes += record.size;
			print(static_cast<int32_t>(std::snprintf(
				line,
				sizeof(line),
				"  #%" PRIu64 ": %zu bytes, tag=%u at %s(%u) in %s\n",
				record.id,
				record.size,
				static_cast<uint32_t>(record.tag),
				record.file ? record.file : "<unknown>",
				record.line,
				record.function ? record.function : "<unknown>")));
		}
		print(static_cast<int32_t>(std::snprintf(
			line,
			sizeof(line),
			"[Memory] Outstanding tracked allocations: %zu, bytes: %" PRIu64 "\n",
			recordCount,
			bytes)));
		if (records)
		{
			Backend::Deallocate(records);
		}
	}

	void OnModuleUnloading(const void* imageBase, const size_t imageSize) noexcept
	{
		if (!imageBase || imageSize == 0)
		{
			return;
		}
		const uintptr_t begin{ reinterpret_cast<uintptr_t>(imageBase) };
		const uintptr_t end{ begin + imageSize };
		const auto inImage = [begin, end](const char* text) noexcept
		{
			const uintptr_t address{ reinterpret_cast<uintptr_t>(text) };
			return text && address >= begin && address < end;
		};
		// 排他: 写している間に追跡の開始・停止が交差しない。アンロードは稀なので全分割を走査してよい。
		const std::unique_lock state{ GStateLock };
		for (Shard& shard : GShards)
		{
			const std::unique_lock lock{ shard.lock };
			for (AllocationHeader* header = shard.head; header; header = header->next)
			{
				if (inImage(header->file))
				{
					header->file = CopyString(header->file);
				}
				if (inImage(header->function))
				{
					header->function = CopyString(header->function);
				}
			}
		}
	}
#endif

	void SetTraceHooks(const TraceHooks* hooks) noexcept
	{
		GTraceHooks.store(hooks, std::memory_order_release);
	}

	void SetOutOfMemoryHandler(const OutOfMemoryHandler handler, void* context) noexcept
	{
		GOutOfMemoryContext.store(context, std::memory_order_release);
		GOutOfMemoryHandler.store(handler, std::memory_order_release);
	}

	void ReportOutOfMemory(
		const char* reason,
		const size_t size,
		const size_t alignment,
		const Tag tag,
		const std::source_location location) noexcept
	{
		const OutOfMemoryInfo info{
			.reason = reason,
			.size = size,
			.alignment = alignment,
			.tag = tag,
			.file = location.file_name(),
			.function = location.function_name(),
			.line = location.line(),
		};

		if (const OutOfMemoryHandler handler{
			GOutOfMemoryHandler.load(std::memory_order_acquire) })
		{
			handler(info, GOutOfMemoryContext.load(std::memory_order_acquire));
		}

		char line[1024]{};
		const int32_t lineLength{ static_cast<int32_t>(std::snprintf(
			line,
			sizeof(line),
			"[Memory][OutOfMemory] %s: size=%zu, alignment=%zu, tag=%u at %s(%u) in %s\n",
			info.reason ? info.reason : "<unknown>",
			info.size,
			info.alignment,
			static_cast<uint32_t>(info.tag),
			info.file ? info.file : "<unknown>",
			info.line,
			info.function ? info.function : "<unknown>")) };
		if (lineLength > 0)
		{
			const size_t length{
				(std::min)(static_cast<size_t>(lineLength), sizeof(line) - 1) };
			PlatformMisc::LowLevelOutputDebugString(
				std::u8string_view{ reinterpret_cast<const char8_t*>(line), length });
		}
	}
}
