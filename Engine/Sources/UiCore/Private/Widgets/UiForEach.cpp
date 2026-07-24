#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnUiCore/Widgets/UiForEach.h>
#include <cstddef>

namespace zen::ui
{
	void UiForEach::MountChildren(UiRoot& /*root*/, UiBindingScope& /*scope*/)
	{
		// 子は SyncItems が per-item スコープでマウントする。
	}

	void UiForEach::UnmountChildren()
	{
		for (std::size_t i{ 0 }; i < _children.Num(); ++i)
		{
			if (_children[i] != nullptr && _children[i]->IsMounted())
			{
				_itemScopes[i]->Reset();
				_children[i]->Unmount();
			}
		}
	}
}
