#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Signals/UiEffect.h>

#include <memory>
#include <utility>

namespace zen::ui
{
	/**
	* effect 群の所有者(マウント境界単位)。
	*
	* ウィジェットの unmount と同時に破棄され、配下の effect の購読・キュー登録が全て
	* 自動的に外れる(ぶら下がり binding を構造的に防ぐ)。DSL の Bind* はマウント時に
	* 最寄りのマウント境界(UiRoot / UiForEach の子)のスコープへ effect を登録する。
	*/
	// 完全インライン(DLL 境界を跨がない)ので API 注釈は付けない。
	class UiBindingScope final
	{
	public:
		UiBindingScope() = default;

		UiBindingScope(const UiBindingScope&) = delete;
		UiBindingScope& operator=(const UiBindingScope&) = delete;

		/** effect を生成・所有し、即時に1回実行して依存を追跡させる。 */
		template<typename Fn>
		UiEffect& AddEffect(UiBindingScheduler& scheduler, Fn&& fn)
		{
			std::unique_ptr<UiEffect>& effect{ _effects.Emplace(std::make_unique<UiEffect>()) };
			effect->Bind(scheduler, std::forward<Fn>(fn));
			return *effect;
		}

		/** 全 effect を破棄する(購読・キューから自動的に外れる)。 */
		void Reset() noexcept
		{
			_effects.Reset();
		}

		[[nodiscard]] std::size_t NumEffects() const noexcept
		{
			return _effects.Num();
		}

	private:
		TArray<std::unique_ptr<UiEffect>> _effects;
	};
}
