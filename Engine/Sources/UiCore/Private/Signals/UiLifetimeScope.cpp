#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/UiRoot.h>

namespace zen::ui
{
	UiLifetimeScope::UiLifetimeScope()
		: _alive{ std::make_shared<bool>(true) }
	{
	}

	UiLifetimeScope::~UiLifetimeScope()
	{
		Reset();
	}

	void UiLifetimeScope::Defer(TDelegate<void()>&& cleanup)
	{
		_deferred.Add(std::move(cleanup));
	}

	void UiLifetimeScope::OwnPopup(UiRoot& root, const UiPopupId popup)
	{
		if (popup == 0)
		{
			return;
		}
		_popups.Add(OwnedPopup{ &root, popup });
	}

	void UiLifetimeScope::Reset()
	{
		// 1. トークン無効化(以後、遅延コールバックは no-op。後始末中の再入も含む)。
		if (_alive != nullptr)
		{
			*_alive = false;
		}
		// 2. 後始末を LIFO で(後から登録したものほど先に片付く=依存の逆順)。
		TArray<TDelegate<void()>> deferred{ std::move(_deferred) };
		_deferred = TArray<TDelegate<void()>>{};
		for (std::size_t i{ deferred.Num() }; i-- > 0;)
		{
			deferred[i].ExecuteIfBound();
		}
		// 3. 所有ポップアップを閉じる(閉じ済みなら no-op)。
		TArray<OwnedPopup> popups{ std::move(_popups) };
		_popups = TArray<OwnedPopup>{};
		for (std::size_t i{ popups.Num() }; i-- > 0;)
		{
			if (popups[i].root != nullptr && popups[i].root->IsPopupOpen(popups[i].id))
			{
				popups[i].root->ClosePopup(popups[i].id);
			}
		}
		// 次のマウントに備えて新しいトークンを配る(古いトークンは無効のまま)。
		_alive = std::make_shared<bool>(true);
	}
}
