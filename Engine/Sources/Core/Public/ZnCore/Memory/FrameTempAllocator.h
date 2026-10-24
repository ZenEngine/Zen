#pragma once

#include <ZnCore/CoreApi.h>

#include <cstddef>
#include <cstdint>

namespace zen
{
	/**
	 * Thread-local linear allocator for data whose lifetime ends at a frame boundary.
	 *
	 * Individual deallocation is intentionally a no-op. Destroy all objects that use
	 * this allocator before calling Reset(). Reset advances a process-wide frame
	 * generation, immediately resets the calling thread, and lazily resets every
	 * other thread on its next allocation. Call it only after frame jobs have joined.
	 */
	class ZNCORE_API FrameTempAllocator final
	{
	public:
		static constexpr size_t DefaultPageSize{ 64 * 1024 };

		[[nodiscard]] static void* Allocate(
			size_t size,
			size_t alignment = alignof(std::max_align_t));

		static void Deallocate(
			void* pointer,
			size_t alignment = alignof(std::max_align_t)) noexcept;

		/**
		 * Advances the global frame generation.
		 *
		 * The caller is reset immediately. Other threads reset lazily before their
		 * first allocation in the new generation, avoiding a global arena lock.
		 */
		static void Reset() noexcept;

		/** Resets only the calling thread without advancing the frame generation. */
		static void ResetCurrentThread() noexcept;

		[[nodiscard]] static size_t GetUsedBytes() noexcept;
		[[nodiscard]] static size_t GetReservedBytes() noexcept;
		[[nodiscard]] static size_t GetPageCount() noexcept;
		[[nodiscard]] static uint64_t GetFrameGeneration() noexcept;

	private:
		FrameTempAllocator() = delete;
	};
}
