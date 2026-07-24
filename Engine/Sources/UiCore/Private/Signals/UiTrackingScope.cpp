#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Signals/UiTrackingScope.h>

namespace zen::ui
{
	namespace
	{
		thread_local UiTrackingScope* t_currentScope{ nullptr };
	}

	UiTrackingScope::~UiTrackingScope()
	{
		// 評価中の自己破棄は不正(evaluate 内で自分を所有するスコープを消した)。
		ZEN_ASSERT(t_currentScope != this);
	}

	UiTrackingScope* UiTrackingScope::GetCurrent() noexcept
	{
		return t_currentScope;
	}

	void UiTrackingScope::TrackDependency(UiChangedEvent& changed)
	{
		_dependencies.Add(changed.Connect([this] { OnDependencyChanged(); }));
	}

	void UiTrackingScope::ClearDependencies() noexcept
	{
		// Handler の破棄が購読を外す。容量は保持(再追跡での再確保を避ける)。
		_dependencies.Reset();
	}

	UiTrackingScope::ActiveScope::ActiveScope(UiTrackingScope& scope) noexcept
		: _previous{ t_currentScope }
	{
		t_currentScope = &scope;
	}

	UiTrackingScope::ActiveScope::~ActiveScope() noexcept
	{
		t_currentScope = _previous;
	}
}
