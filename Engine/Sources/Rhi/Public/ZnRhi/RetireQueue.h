#pragma once
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/AssertionMacros.h>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

/**
* GPU 完了待ち回収(遅延破棄)のバックエンド非依存な器。
*
* 由来: NoGraphicsAPI(MIT License, Copyright (c) 2026 Sebastian Aaltonen)の内部 DeleteQueue:
* 「固定サイズ項目のリング + 単調増加するリタイア値 + 記録中のコマンドバッファがあれば**次の**提出値を
* リタイア値に採る」設計。Zen は複数キュー(Graphics/Compute/Copy)なのでリタイア値はキュー別フェンスの組
* (RetireFences)にし、項目の中身(何を解放するか)と完了判定はバックエンドが差し込む。
*
* 使い分け:
*   - TRetireRing<T>      : T が `RetireFences fences` メンバを持つ任意の項目の FIFO リング(vector 格納・倍成長・順序保持)。
*   - TRetireQueue<T>     : リング + 「先頭から完了済みのものだけ取り出す」Drain。バックエンドの項目型を入れる。
*   - RetireCallbackQueue : GpuRetireCallback 用の TRetireQueue(項目 = フェンス + 64B インプレース関数)。全バックエンド共通。
*
* スレッド契約: 資源所有スレッド専用(Push/Drain とも)。
*/
namespace zen::rhi
{
	inline constexpr uint8_t RetireQueueCount{ static_cast<uint8_t>(CommandQueueType::Count) };

	/** 回収条件: 全キューのフェンスがこの値以上に達したら回収できる。各値は単調増加であること。 */
	struct RetireFences final
	{
		uint64_t values[RetireQueueCount]{};

		/** 全キューで other 以上(リングの単調増加検証用)。 */
		[[nodiscard]] constexpr bool IsNotBefore(const RetireFences& other) const noexcept
		{
			for (uint8_t q{ 0 }; q < RetireQueueCount; ++q)
			{
				if (values[q] < other.values[q])
				{
					return false;
				}
			}
			return true;
		}
	};

	/**
	* リタイア値順の FIFO リング。T は `RetireFences fences` メンバを持ち、ムーブ可能・デフォルト構築可能であること。
	* Push はフェンスが直前の項目以上(単調増加)であることをアサートする = 先頭だけ見れば回収可否が決まる。
	* 満杯時は倍に伸ばし、折り返していた先頭側を末尾へ移して順序を保つ(ヒープ確保は成長時のみ)。
	*/
	template<typename T>
	class TRetireRing final
	{
	public:
		void Push(T&& item)
		{
			if (_count == _entries.size())
			{
				Grow();
			}
			if (_count != 0)
			{
				ZEN_ASSERT_MSG(item.fences.IsNotBefore(_entries[(_first + _count - 1) % _entries.size()].fences),
					u8"回収項目のリタイア値は単調増加であること");
			}
			_entries[(_first + _count) % _entries.size()] = std::move(item);
			++_count;
		}

		[[nodiscard]] bool Empty() const noexcept { return _count == 0; }
		[[nodiscard]] size_t Count() const noexcept { return _count; }
		[[nodiscard]] size_t Capacity() const noexcept { return _entries.size(); }
		[[nodiscard]] const T& Front() const { return _entries[_first]; }

		/** 先頭を取り出す(取り出した項目のデストラクトは呼び出し側=適用中に再入してリングが伸びても安全)。 */
		[[nodiscard]] T PopFront()
		{
			T item{ std::move(_entries[_first]) };
			_entries[_first] = T{};
			_first = (_first + 1) % _entries.size();
			if (--_count == 0)
			{
				_first = 0;
			}
			return item;
		}

	private:
		void Grow()
		{
			const size_t oldSize{ _entries.size() };
			_entries.resize(oldSize == 0 ? kInitialCapacity : oldSize * 2);
			for (size_t i{ 0 }; i < _first; ++i)
			{
				_entries[oldSize + i] = std::move(_entries[i]);
				_entries[i] = T{};
			}
		}

		static constexpr size_t kInitialCapacity{ 64 };
		std::vector<T> _entries{};
		size_t _first{ 0 };
		size_t _count{ 0 };
	};

	/**
	* 回収キュー。Drain は先頭から「完了済み」の項目だけを取り出して apply に渡す(単調増加なので途中で止まれば以降も未達)。
	*   isRetired : bool(const RetireFences&)   — バックエンドのフェンス完了判定
	*   apply     : void(T&&)                   — 項目の解放(D3D12 なら COM Release / 記述子返却、Null なら何もしない等)
	*/
	template<typename T>
	class TRetireQueue final
	{
	public:
		void Push(T&& item) { _ring.Push(std::move(item)); }

		template<typename IsRetiredFn, typename ApplyFn>
		void Drain(IsRetiredFn&& isRetired, ApplyFn&& apply)
		{
			while (!_ring.Empty() && isRetired(_ring.Front().fences))
			{
				// 取り出してから適用する(apply 内で Push が再入してリングが伸びても参照が無効化されない)。
				T item{ _ring.PopFront() };
				apply(std::move(item));
			}
		}

		[[nodiscard]] bool Empty() const noexcept { return _ring.Empty(); }
		[[nodiscard]] size_t Count() const noexcept { return _ring.Count(); }

	private:
		TRetireRing<T> _ring{};
	};

	/** RHI 外の後始末(Device::DeferUntilRetired)の項目。InplaceFunction は 64B なので資源項目とは別キューに持つ。 */
	struct RetireCallbackItem final
	{
		RetireFences fences{};
		GpuRetireCallback callback{};
	};

	/** コールバック回収キュー(全バックエンド共通)。Drain は完了済みのコールバックを取り出してから呼ぶ。 */
	class RetireCallbackQueue final
	{
	public:
		void Push(const RetireFences& fences, GpuRetireCallback&& callback)
		{
			if (!callback)
			{
				return;
			}
			_queue.Push(RetireCallbackItem{ .fences = fences, .callback = std::move(callback) });
		}

		template<typename IsRetiredFn>
		void Drain(IsRetiredFn&& isRetired)
		{
			_queue.Drain(isRetired, [](RetireCallbackItem&& item)
				{
					if (item.callback)
					{
						item.callback();
					}
				});
		}

		[[nodiscard]] bool Empty() const noexcept { return _queue.Empty(); }
		[[nodiscard]] size_t Count() const noexcept { return _queue.Count(); }

	private:
		TRetireQueue<RetireCallbackItem> _queue{};
	};
}
