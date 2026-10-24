#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class UiEffect;

	/**
	* dirty な effect のフレーム内合流点。
	*
	* UiState::Set は値を即時に書くが、UIへの反映(effect 実行)は Flush(PreRender で1回)まで
	* 遅延する。1フレームに同じ signal が何度変わっても effect の実行は1回。
	* キューは容量を保持するので、定常フレーム(変更なし)の Flush は空判定のみ
	* (ヒープアロケーションもツリー走査もしない)。
	*/
	class ZNUICORE_API UiBindingScheduler final
	{
	public:
		UiBindingScheduler() = default;

		UiBindingScheduler(const UiBindingScheduler&) = delete;
		UiBindingScheduler& operator=(const UiBindingScheduler&) = delete;

		/**
		* キューの effect を投入順に実行する。実行中の Set で汚れた effect も同一フレーム内で
		* 処理する(キュー末尾へ伸びる)。effect が自分の依存を書き戻す feedback loop は
		* デバッグビルドで検出して assert する。
		*/
		void Flush();

		[[nodiscard]] bool HasPendingWork() const noexcept { return !_queue.IsEmpty(); }

	private:
		friend class UiEffect;

		void Enqueue(UiEffect& effect);
		void Remove(UiEffect& effect) noexcept;

		TArray<UiEffect*> _queue;
	};
}
