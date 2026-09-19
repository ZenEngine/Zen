#pragma once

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
		uint64_t allocationCount;
		uint64_t allocatedBytes;
		uint64_t nextAllocationId;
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
	[[nodiscard]] ZNCORE_API uint64_t OutstandingAllocationsSince(const Snapshot& snapshot) noexcept;
	ZNCORE_API void DumpLeaks() noexcept;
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
