#include <ZnUiCore/Signals/UiSignalThread.h>

#include <atomic>
#include <thread>

namespace zen::ui::UiSignalThread
{
	namespace
	{
		std::atomic<std::thread::id> g_owningThread{};
	}

	void SetOwningThreadToCurrent() noexcept
	{
		g_owningThread.store(std::this_thread::get_id(), std::memory_order_relaxed);
	}

	void ResetOwningThread() noexcept
	{
		g_owningThread.store(std::thread::id{}, std::memory_order_relaxed);
	}

	bool IsOwningThread() noexcept
	{
		const std::thread::id owner{ g_owningThread.load(std::memory_order_relaxed) };
		return owner == std::thread::id{} || owner == std::this_thread::get_id();
	}
}
