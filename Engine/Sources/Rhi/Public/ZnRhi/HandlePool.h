#pragma once
#include <ZnCore/AssertionMacros.h>
#include <cstdint>
#include <vector>

namespace zen::rhi
{
	/**
	* ハンドル(index + generation)とスロットを対応付けるプール。
	* Freeされたスロットはgenerationをインクリメントして再利用されるため、
	* 古いハンドルでのアクセス(use-after-free)はデバッグビルドで検出できる。
	*
	* スレッドセーフではない。Allocate/Freeは単一スレッド(レンダースレッド)前提。
	*/
	template<typename SlotT, typename HandleT>
	class THandlePool final
	{
	public:
		THandlePool() = default;
		THandlePool(const THandlePool&) = delete;
		THandlePool& operator=(const THandlePool&) = delete;

		HandleT Allocate()
		{
			uint32_t index;
			if (!_freeIndices.empty())
			{
				index = _freeIndices.back();
				_freeIndices.pop_back();
				_slots[index] = SlotT{};
			}
			else
			{
				index = static_cast<uint32_t>(_slots.size());
				_slots.emplace_back();
				_generations.push_back(1);
			}
			return HandleT{ .index = index, .generation = _generations[index] };
		}

		void Free(HandleT handle)
		{
			ZEN_ASSERT(IsValid(handle));
			++_generations[handle.index];
			_slots[handle.index] = SlotT{};
			_freeIndices.push_back(handle.index);
		}

		[[nodiscard]] bool IsValid(HandleT handle) const
		{
			return handle.IsValid()
				&& handle.index < _slots.size()
				&& _generations[handle.index] == handle.generation;
		}

		[[nodiscard]] SlotT& Get(HandleT handle)
		{
			ZEN_ASSERT(IsValid(handle));
			return _slots[handle.index];
		}

		[[nodiscard]] const SlotT& Get(HandleT handle) const
		{
			ZEN_ASSERT(IsValid(handle));
			return _slots[handle.index];
		}

		/**
		* 全スロットを走査する(診断・統計用)。**解放済みのスロットも既定値のまま渡る**ので、
		* 呼び出し側がスロットの中身(リソースが null か等)で生存を判定すること。
		*/
		template<typename FuncT>
		void ForEachSlot(FuncT&& func) const
		{
			for (const SlotT& slot : _slots)
			{
				func(slot);
			}
		}

	private:
		std::vector<SlotT> _slots{};
		std::vector<uint32_t> _generations{};
		std::vector<uint32_t> _freeIndices{};
	};
}
