#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Delegate/MulticastDelegate.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	/** signal(UiState/UiComputed)の変更通知イベント。 */
	using UiChangedEvent = TMulticastDelegate<void()>;

	/**
	* 依存追跡の基底。effect / computed は評価中、読んだ signal の変更イベントへ購読を張り、
	* 変更時に OnDependencyChanged を受け取る。
	*
	* - 評価のたびに ClearDependencies → 再追跡する(分岐で読む signal が変わっても常に正しい依存集合)。
	* - 購読は Handler(RAII)なので、スコープ破棄で全購読が自動的に外れる。
	* - 「現在評価中のスコープ」は thread-local。signal の Get() がここに依存を記録する。
	*/
	class ZNUICORE_API UiTrackingScope
	{
	public:
		virtual ~UiTrackingScope();

		UiTrackingScope(const UiTrackingScope&) = delete;
		UiTrackingScope& operator=(const UiTrackingScope&) = delete;

		/** このスレッドで現在評価中のスコープ。評価中でなければ nullptr。 */
		[[nodiscard]] static UiTrackingScope* GetCurrent() noexcept;

		/** changed への購読を張り、依存として記録する(signal の Get() が呼ぶ)。 */
		void TrackDependency(UiChangedEvent& changed);

	protected:
		UiTrackingScope() = default;

		/** 追跡中の依存が変化した(effect: スケジューラへ投入 / computed: dirty化+下流へ伝播)。 */
		virtual void OnDependencyChanged() = 0;

		/** 依存購読を全て外す(再評価の直前に呼ぶ)。 */
		void ClearDependencies() noexcept;

		/** 評価中だけ thread-local の「現在スコープ」を自分に切り替える RAII。 */
		class ZNUICORE_API ActiveScope final
		{
		public:
			explicit ActiveScope(UiTrackingScope& scope) noexcept;
			~ActiveScope() noexcept;

			ActiveScope(const ActiveScope&) = delete;
			ActiveScope& operator=(const ActiveScope&) = delete;

		private:
			UiTrackingScope* _previous{ nullptr };
		};

	private:
		TArray<UiChangedEvent::Handler> _dependencies;
	};
}
