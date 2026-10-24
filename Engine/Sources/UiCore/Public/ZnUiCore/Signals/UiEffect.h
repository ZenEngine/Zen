#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Signals/UiTrackingScope.h>

#include <utility>

namespace zen::ui
{
	class UiBindingScheduler;

	/**
	* バインディングの末端(ウィジェットプロパティへの書き込み体)。
	*
	* Bind() で即時に1回実行して依存を自動追跡する。以後、依存が変化すると scheduler の
	* dirty キューへ入り、Flush(フレーム内1回)で再実行される。同一フレームに依存が
	* 何度変わっても実行は1回。破棄すると購読からもキューからも安全に外れる。
	*
	* 生成・所有は通常 UiBindingScope 経由(マウント境界の寿命に紐づく)。
	*/
	class ZNUICORE_API UiEffect final : public UiTrackingScope
	{
	public:
		UiEffect() = default;
		~UiEffect() override;

		/** 実行体を束縛し、即時に1回実行して依存を追跡する。 */
		template<typename Fn>
		void Bind(UiBindingScheduler& scheduler, Fn&& fn)
		{
			ZEN_ASSERT(!_fn.IsBound());	// 二重 Bind は設計ミス
			_scheduler = &scheduler;
			_fn = TDelegate<void()>::CreateLambda(std::forward<Fn>(fn));
			Run();
		}

	protected:
		void OnDependencyChanged() override;

	private:
		friend class UiBindingScheduler;

		/** 依存を再追跡しながら実行体を呼ぶ。 */
		void Run();

		TDelegate<void()> _fn{};
		UiBindingScheduler* _scheduler{ nullptr };
		bool _queued{ false };
	};
}
