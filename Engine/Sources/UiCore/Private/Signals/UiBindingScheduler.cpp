#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Signals/UiBindingScheduler.h>
#include <ZnUiCore/Signals/UiEffect.h>
#include <cstddef>

namespace zen::ui
{
	void UiBindingScheduler::Flush()
	{
		// effect が自分の依存を書き戻す feedback loop の検出上限。
		[[maybe_unused]] constexpr std::size_t kMaxProcessed{ 65536 }; // ZEN_ASSERT 専用(Retail では未参照)
		std::size_t processed{ 0 };

		// 実行中の Set による再投入はキュー末尾へ伸び、同一 Flush 内で処理される。
		for (std::size_t i{ 0 }; i < _queue.Num(); ++i)
		{
			UiEffect* const effect{ _queue[i] };
			if (effect == nullptr)
			{
				continue;	// Flush 中に破棄された effect
			}
			++processed;
			ZEN_ASSERT(processed < kMaxProcessed);
			// 実行前に外す: 実行中に依存が再び汚れた場合は再投入される。
			effect->_queued = false;
			effect->Run();
		}
		_queue.Reset();	// 容量は保持(定常フレームの再確保を避ける)
	}

	void UiBindingScheduler::Enqueue(UiEffect& effect)
	{
		effect._queued = true;
		_queue.Add(&effect);
	}

	void UiBindingScheduler::Remove(UiEffect& effect) noexcept
	{
		// キューは Flush で毎回空になる一時列。破棄された effect はスロット無効化で飛ばす
		// (Flush 中の走査を壊さない)。
		for (std::size_t i{ 0 }; i < _queue.Num(); ++i)
		{
			if (_queue[i] == &effect)
			{
				_queue[i] = nullptr;
			}
		}
	}
}
