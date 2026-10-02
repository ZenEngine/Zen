#pragma once

#include <ZnCore/BuildConfig.h>
#include <ZnCore/CoreApi.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <new>
#include <source_location>

namespace zen::Memory
{
	enum class AllocatorBackend : uint8_t
	{
		System,
		Mimalloc,
	};

	enum class Tag : uint16_t
	{
		Unknown,
		Core,
		Containers,
		Strings,
		FileSystem,
		Rhi,
		RenderCore,
		Renderer,
		Ui,
		Game,
		Physics,  // Jolt(JPH::Allocate 等のフック経由)
		Mesh,     // MeshCook(meshoptimizer のアロケータフック経由)
		Count,
	};

	struct Snapshot final
	{
		uint64_t allocationCount;  // 生きている確保の数(確保 − 解放)
		uint64_t allocatedBytes;   // 生きている確保の要求バイト数
		uint64_t nextAllocationId; // この時点の確保 ID の境目(リーク検査の「時点」)
		// 累積の確保回数(単調増加)。「この区間で確保しない」の検査はこれで行う(残数の比較では確保 + 即解放を見逃す)。
		uint64_t totalAllocations;
		// 取ったときのリーク追跡の世代(無効なら 0)。OutstandingAllocationsSince はこれが今の世代と一致するときだけ数える。
		uint64_t leakTrackingGeneration;
	};

	struct TraceHooks final
	{
		void (*onAllocate)(const void* pointer, size_t size, Tag tag) noexcept;
		void (*onFree)(const void* pointer, Tag tag) noexcept;
	};

	struct OutOfMemoryInfo final
	{
		const char* reason;
		size_t size;
		size_t alignment;
		Tag tag;
		const char* file;
		const char* function;
		uint32_t line;
	};

	using OutOfMemoryHandler = void (*)(const OutOfMemoryInfo& info, void* context) noexcept;

	// 既定整列は素の operator new と同じ契約(__STDCPP_DEFAULT_NEW_ALIGNMENT__=16)。
	// MSVC x64 の alignof(std::max_align_t) は 8 で、最適化ビルドは new の戻り値に
	// 16バイト整列を前提とした movaps を出すため、8 では整列違反でクラッシュする。
	[[nodiscard]] ZNCORE_API void* Allocate(
		size_t size,
		size_t alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__,
		Tag tag = Tag::Unknown,
		std::source_location location = std::source_location::current()) noexcept;

	ZNCORE_API void Deallocate(void* pointer) noexcept;

	[[nodiscard]] ZNCORE_API void* Reallocate(
		void* pointer,
		size_t newSize,
		size_t alignment = __STDCPP_DEFAULT_NEW_ALIGNMENT__,
		Tag tag = Tag::Unknown,
		std::source_location location = std::source_location::current()) noexcept;

	[[nodiscard]] ZNCORE_API size_t AllocationSize(const void* pointer) noexcept;
	[[nodiscard]] ZNCORE_API AllocatorBackend GetAllocatorBackend() noexcept;
	[[nodiscard]] ZNCORE_API Snapshot CaptureSnapshot() noexcept;

#if ZEN_MEMORY_TRACKING
	// ===== リーク追跡(Debug / Asan のみ。Docs/Design/MemoryProfiling.md §3「リーク追跡の有効化」)=====
	// 既定は無効(全確保を 1 本のロックに並ばせないため)。有効にした後の確保だけを、ポインタで分割したリストにつなぐ。
	// 入れ子は参照カウント。0 → 1 で世代が進み、1 → 0 で表を捨てる。

	/// <summary>リーク追跡を有効(true)/ 無効(false)にする。true と false は対で呼ぶ(参照カウント)。</summary>
	ZNCORE_API void SetLeakTracking(bool enabled) noexcept;

	/// <summary>
	/// スナップショット以降に確保され、まだ解放されていない数。スナップショットを取ったときから今まで
	/// 同じ追跡の世代で有効だったときだけ数える。無効のときに取った / 間で停止・再開始をまたいだスナップショットでは
	/// 0 を返さずに abort する(有効化を忘れた検査を通さない)。
	/// </summary>
	[[nodiscard]] ZNCORE_API uint64_t OutstandingAllocationsSince(const Snapshot& snapshot) noexcept;

	/// <summary>追跡中の残っている確保を標準エラーへ出す。</summary>
	ZNCORE_API void DumpLeaks() noexcept;

	/// <summary>
	/// モジュール(DLL)のアンロード直前に呼ぶ。追跡中の記録が指すファイル名・関数名がその DLL の中を指していれば、
	/// Core 所有の領域へ写す(アンロード後のレポートで無効な文字列を読まない)。
	/// </summary>
	ZNCORE_API void OnModuleUnloading(const void* imageBase, size_t imageSize) noexcept;

	/// <summary>テストの間だけリーク追跡を有効にする(RAII)。</summary>
	class ScopedLeakTracking final
	{
	public:
		ScopedLeakTracking() noexcept { SetLeakTracking(true); }
		~ScopedLeakTracking() { SetLeakTracking(false); }
		ScopedLeakTracking(const ScopedLeakTracking&) = delete;
		ScopedLeakTracking& operator=(const ScopedLeakTracking&) = delete;
	};
#endif

	ZNCORE_API void SetTraceHooks(const TraceHooks* hooks) noexcept;
	ZNCORE_API void SetOutOfMemoryHandler(OutOfMemoryHandler handler, void* context = nullptr) noexcept;
	ZNCORE_API void ReportOutOfMemory(
		const char* reason,
		size_t size,
		size_t alignment,
		Tag tag,
		std::source_location location = std::source_location::current()) noexcept;
}

#define ZEN_ALLOC(Size, Alignment, MemoryTag) \
	::zen::Memory::Allocate(Size, Alignment, MemoryTag, std::source_location::current())

#define ZEN_FREE(Pointer) ::zen::Memory::Deallocate(Pointer)

// 最終バイナリ(EXE/DLL)ごとに 1 回だけ展開される global new/delete → zen::Memory の定義。
// **直接書かない**: ZEN_IMPLEMENT_MODULE(DLL ビルド時のみ展開)/ ZEN_IMPLEMENT_APPLICATION(EXE)が
// 内包する(ZnCore/Modules/ModuleManager.h)。ここに手書きすると二重定義(LNK2005)になる。
#define ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES() \
	void* operator new(std::size_t size) \
	{ \
		if (void* pointer = ::zen::Memory::Allocate(size)) return pointer; \
		std::terminate(); \
	} \
	void* operator new[](std::size_t size) \
	{ \
		if (void* pointer = ::zen::Memory::Allocate(size)) return pointer; \
		std::terminate(); \
	} \
	void* operator new(std::size_t size, const std::nothrow_t&) noexcept \
	{ \
		return ::zen::Memory::Allocate(size); \
	} \
	void* operator new[](std::size_t size, const std::nothrow_t&) noexcept \
	{ \
		return ::zen::Memory::Allocate(size); \
	} \
	void* operator new(std::size_t size, std::align_val_t alignment) \
	{ \
		if (void* pointer = ::zen::Memory::Allocate(size, static_cast<std::size_t>(alignment))) return pointer; \
		std::terminate(); \
	} \
	void* operator new[](std::size_t size, std::align_val_t alignment) \
	{ \
		if (void* pointer = ::zen::Memory::Allocate(size, static_cast<std::size_t>(alignment))) return pointer; \
		std::terminate(); \
	} \
	void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept \
	{ \
		return ::zen::Memory::Allocate(size, static_cast<std::size_t>(alignment)); \
	} \
	void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept \
	{ \
		return ::zen::Memory::Allocate(size, static_cast<std::size_t>(alignment)); \
	} \
	void operator delete(void* pointer) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete[](void* pointer) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete(void* pointer, std::size_t) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete[](void* pointer, std::size_t) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete(void* pointer, const std::nothrow_t&) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete[](void* pointer, const std::nothrow_t&) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete(void* pointer, std::align_val_t) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete[](void* pointer, std::align_val_t) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete(void* pointer, std::align_val_t, const std::nothrow_t&) noexcept { ::zen::Memory::Deallocate(pointer); } \
	void operator delete[](void* pointer, std::align_val_t, const std::nothrow_t&) noexcept { ::zen::Memory::Deallocate(pointer); }
