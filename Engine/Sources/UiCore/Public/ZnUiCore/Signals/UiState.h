#pragma once

#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Signals/UiSignalThread.h>
#include <ZnUiCore/Signals/UiTrackingScope.h>

#include <utility>

namespace zen::ui
{
	/**
	* 観測可能な値(signal)。UIバインディングの末端ソースで、ゲーム側の ViewModel が持つ。
	*
	* - Get(): effect / computed の評価中に呼ばれると依存として自動記録される。
	* - Peek(): 追跡しない読み取り。
	* - Set(): operator== で同値なら何もしない。変更時は購読者へ dirty を伝播するだけで、
	*   UIへの反映(effect 実行)は UiBindingScheduler::Flush(フレーム内1回)まで遅延する。
	* - ゲームスレッド専用(Set はデバッグビルドでスレッドを検証する)。
	* - 非コピー・非ムーブ(購読者が本体を参照するため)。所有者のメンバとして置く。
	*/
	template<typename T>
	class UiState final
	{
	public:
		UiState() = default;

		explicit UiState(T initialValue)
			: _value{ std::move(initialValue) }
		{
		}

		UiState(const UiState&) = delete;
		UiState& operator=(const UiState&) = delete;

		/** 値を読み、評価中のスコープがあれば依存として記録する。 */
		[[nodiscard]] const T& Get() const
		{
			if (UiTrackingScope* const scope{ UiTrackingScope::GetCurrent() })
			{
				scope->TrackDependency(_changed);
			}
			return _value;
		}

		/** 追跡しない読み取り。 */
		[[nodiscard]] const T& Peek() const noexcept
		{
			return _value;
		}

		void Set(const T& value)
		{
			ZEN_ASSERT(UiSignalThread::IsOwningThread());
			if (_value == value)
			{
				return;
			}
			_value = value;
			_changed.Broadcast();
		}

		void Set(T&& value)
		{
			ZEN_ASSERT(UiSignalThread::IsOwningThread());
			if (_value == value)
			{
				return;
			}
			_value = std::move(value);
			_changed.Broadcast();
		}

		/** 比較せず必ず変更通知する(operator== が無い/比較が高価な型=コンテナ等に使う)。 */
		void SetAlways(T value)
		{
			ZEN_ASSERT(UiSignalThread::IsOwningThread());
			_value = std::move(value);
			_changed.Broadcast();
		}

		/** 変更イベント(通常は Get() の自動追跡で足りる。手動購読用)。 */
		[[nodiscard]] UiChangedEvent& OnChanged() noexcept
		{
			return _changed;
		}

	private:
		T _value{};
		// Get() const からの依存記録(購読)を許すため mutable。値の変更経路は Set のみ。
		mutable UiChangedEvent _changed;
	};
}
