#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>
#include <memory>
#include <utility>

namespace zen::ui
{
	class UiRoot;
	using UiPopupId = uint32_t;

	/**
	* 寿命トークン(コピー可・軽量)。所有元の UiLifetimeScope が Reset された瞬間に無効になる。
	* 遅延コールバック(ダイアログの結果、非同期完了、タイマー、外部イベント)は実行前に IsAlive を見るか、
	* UiGuard で包む。「Close 処理中にコールバックが再入する」ケースのため、Reset は最初にトークンを無効化する。
	*/
	class UiLifetimeToken final
	{
	public:
		UiLifetimeToken() = default;

		[[nodiscard]] bool IsAlive() const noexcept
		{
			const std::shared_ptr<const bool> state{ _state.lock() };
			return state != nullptr && *state;
		}
		[[nodiscard]] explicit operator bool() const noexcept { return IsAlive(); }

	private:
		friend class UiLifetimeScope;
		explicit UiLifetimeToken(std::weak_ptr<const bool> state) noexcept
			: _state{ std::move(state) }
		{
		}
		std::weak_ptr<const bool> _state;
	};

	/**
	* ツリー外の資源(ポップアップ・ウィンドウ・タイマー・非同期・外部購読・遅延コールバック)の寿命を
	* マウント境界に結びつける。UiBindingScope(effect)と対で UiMountScope に入る。
	*
	* Reset の順序(仕様):
	*   1. トークン無効化(以後の遅延コールバックは全て no-op)
	*   2. Defer された後始末を LIFO で実行(タイマー停止・購読解除・窓を閉じる等)
	*   3. 所有ポップアップを閉じる
	*   (4. UiMountScope が binding/effect を解除 → 5. ウィジェット Unmount/破棄 → 6. Model 破棄=所有者)
	* Reset 後も再利用できる(次のマウントで新しいトークンが配られる)。
	*/
	class ZNUICORE_API UiLifetimeScope final
	{
	public:
		UiLifetimeScope();
		~UiLifetimeScope();
		UiLifetimeScope(const UiLifetimeScope&) = delete;
		UiLifetimeScope& operator=(const UiLifetimeScope&) = delete;

		[[nodiscard]] UiLifetimeToken GetToken() const noexcept { return UiLifetimeToken{ _alive }; }
		[[nodiscard]] bool IsAlive() const noexcept { return _alive != nullptr && *_alive; }

		/** Reset 時に(LIFO で)実行する後始末。 */
		void Defer(TDelegate<void()>&& cleanup);
		/** ポップアップを所有する(Reset で閉じる。先に閉じていれば何もしない)。 */
		void OwnPopup(UiRoot& root, UiPopupId popup);

		void Reset();

		[[nodiscard]] std::size_t NumDeferred() const noexcept { return _deferred.Num(); }
		[[nodiscard]] std::size_t NumOwnedPopups() const noexcept { return _popups.Num(); }

	private:
		struct OwnedPopup final
		{
			UiRoot* root{ nullptr };
			UiPopupId id{ 0 };
		};

		std::shared_ptr<bool> _alive;
		TArray<TDelegate<void()>> _deferred;
		TArray<OwnedPopup> _popups;
	};

	/**
	* マウント境界のスコープ = binding(effect)+ lifetime(ツリー外資源)。
	* Reset: lifetime(トークン無効化→後始末→ポップアップ)→ binding の順。
	*/
	class UiMountScope final
	{
	public:
		UiMountScope() = default;
		UiMountScope(const UiMountScope&) = delete;
		UiMountScope& operator=(const UiMountScope&) = delete;

		[[nodiscard]] UiBindingScope& Bindings() noexcept { return _bindings; }
		[[nodiscard]] UiLifetimeScope& Lifetime() noexcept { return _lifetime; }
		[[nodiscard]] UiLifetimeToken GetToken() const noexcept { return _lifetime.GetToken(); }

		void Reset()
		{
			_lifetime.Reset();
			_bindings.Reset();
		}

	private:
		UiLifetimeScope _lifetime;
		UiBindingScope _bindings;
	};

	/**
	* トークンで守った呼び出し可能体(寿命が尽きていれば何もしない)。
	*   UiGuard(scope.GetToken(), [&model] { ... })
	*/
	template<typename Fn>
	[[nodiscard]] auto UiGuard(UiLifetimeToken token, Fn fn)
	{
		return [token, fn = std::move(fn)](auto&&... args)
		{
			if (token.IsAlive())
			{
				fn(std::forward<decltype(args)>(args)...);
			}
		};
	}
}
