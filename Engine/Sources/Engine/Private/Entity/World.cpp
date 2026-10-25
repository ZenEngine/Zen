#include <ZnEngine/Entity/World.h>

#include <atomic>

namespace zen
{
	uint64_t AllocateWorldRuntimeId() noexcept
	{
		// World は複数のスレッドで作られうる(読み込み・テスト)= 番号の払い出しだけは原子的に。
		static std::atomic<uint64_t> s_next{ 0 };
		return s_next.fetch_add(1, std::memory_order_relaxed) + 1;
	}
}
