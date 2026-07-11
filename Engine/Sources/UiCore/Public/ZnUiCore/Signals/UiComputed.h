#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Signals/UiTrackingScope.h>

#include <utility>

namespace zen::ui
{
	/**
	* 派生値(push無効化 / pull再計算)。
	*
	* 依存の変更では dirty を立てて下流へ無効化を伝えるだけで、再計算は次の Get() まで遅延する。
	* 読む側(effect)は Flush 時に pull するので、ダイヤモンド依存でも常に一貫した値を見る
	* (中間値で1回余計に実行される glitch が構造的に起きない)。
	*
	* 非コピー・非ムーブ。所有者のメンバとして置く。ゲームスレッド専用。
	*/
	template<typename T>
	class UiComputed final : public UiTrackingScope
	{
	public:
		template<typename Fn>
		explicit UiComputed(Fn&& compute)
			: _compute{ TDelegate<T()>::CreateLambda(std::forward<Fn>(compute)) }
		{
		}

		/** 値を読む。dirty なら再計算し、評価中の外側スコープがあれば依存として記録する。 */
		[[nodiscard]] const T& Get()
		{
			// 外側の読者への依存記録は、自分の再計算で current が切り替わる前に行う。
			if (UiTrackingScope* const outer{ GetCurrent() }; outer != nullptr && outer != this)
			{
				outer->TrackDependency(_changed);
			}
			if (_dirty)
			{
				ClearDependencies();
				ActiveScope active{ *this };
				_cached = _compute.Execute();
				_dirty = false;
			}
			return _cached;
		}

		[[nodiscard]] UiChangedEvent& OnChanged() noexcept
		{
			return _changed;
		}

	protected:
		void OnDependencyChanged() override
		{
			// 無効化のみ伝播する(再計算はしない)。既に dirty なら下流も通知済み。
			if (!_dirty)
			{
				_dirty = true;
				_changed.Broadcast();
			}
		}

	private:
		TDelegate<T()> _compute;
		T _cached{};
		bool _dirty{ true };
		UiChangedEvent _changed;
	};
}
