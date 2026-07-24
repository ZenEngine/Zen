#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Signals/UiBindingScheduler.h>
#include <ZnUiCore/Signals/UiEffect.h>

namespace zen::ui
{
	UiEffect::~UiEffect()
	{
		if (_queued && _scheduler != nullptr)
		{
			_scheduler->Remove(*this);
		}
	}

	void UiEffect::OnDependencyChanged()
	{
		if (!_queued)
		{
			ZEN_ASSERT(_scheduler != nullptr);
			_scheduler->Enqueue(*this);
		}
	}

	void UiEffect::Run()
	{
		ClearDependencies();
		ActiveScope active{ *this };
		_fn.Execute();
	}
}
