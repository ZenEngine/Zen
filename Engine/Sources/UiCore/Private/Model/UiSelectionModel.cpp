#include <ZnUiCore/Model/UiSelectionModel.h>

namespace zen::ui
{
	void UiSelectionModel::Notify()
	{
		_onChanged.ExecuteIfBound();
	}

	void UiSelectionModel::SetMode(const UiSelectionMode mode)
	{
		if (_mode == mode)
		{
			return;
		}
		_mode = mode;
		if (mode == UiSelectionMode::None)
		{
			Clear();
		}
		else if (mode == UiSelectionMode::Single && _selected.Num() > 1)
		{
			const std::size_t keep{ _current != npos && IsSelected(_current) ? _current : _selected[0] };
			_selected.Reset();
			_selected.Add(keep);
			Notify();
		}
	}

	void UiSelectionModel::SetItemCount(const std::size_t count)
	{
		_itemCount = count;
		bool changed{ false };
		for (std::size_t i{ _selected.Num() }; i-- > 0;)
		{
			if (_selected[i] >= count)
			{
				_selected.RemoveAt(i);
				changed = true;
			}
		}
		if (_current != npos && _current >= count)
		{
			_current = count > 0 ? count - 1 : npos;
		}
		if (_anchor != npos && _anchor >= count)
		{
			_anchor = _current;
		}
		if (changed)
		{
			Notify();
		}
	}

	bool UiSelectionModel::IsSelected(const std::size_t index) const noexcept
	{
		// 昇順配列の二分探索。
		std::size_t low{ 0 };
		std::size_t high{ _selected.Num() };
		while (low < high)
		{
			const std::size_t mid{ (low + high) / 2 };
			if (_selected[mid] == index)
			{
				return true;
			}
			if (_selected[mid] < index)
			{
				low = mid + 1;
			}
			else
			{
				high = mid;
			}
		}
		return false;
	}

	void UiSelectionModel::Insert(const std::size_t index)
	{
		std::size_t position{ 0 };
		while (position < _selected.Num() && _selected[position] < index)
		{
			++position;
		}
		if (position < _selected.Num() && _selected[position] == index)
		{
			return;
		}
		_selected.Insert(position, index);
	}

	void UiSelectionModel::Select(const std::size_t index)
	{
		if (_mode == UiSelectionMode::None || index >= _itemCount)
		{
			return;
		}
		const bool same{ _selected.Num() == 1 && _selected[0] == index && _current == index };
		_selected.Reset();
		_selected.Add(index);
		_current = index;
		_anchor = index;
		if (!same)
		{
			Notify();
		}
	}

	void UiSelectionModel::Toggle(const std::size_t index)
	{
		if (index >= _itemCount || _mode == UiSelectionMode::None)
		{
			return;
		}
		if (_mode == UiSelectionMode::Single)
		{
			if (IsSelected(index))
			{
				_selected.Reset();
				_current = index;
				Notify();
			}
			else
			{
				Select(index);
			}
			return;
		}
		if (IsSelected(index))
		{
			for (std::size_t i{ 0 }; i < _selected.Num(); ++i)
			{
				if (_selected[i] == index)
				{
					_selected.RemoveAt(i);
					break;
				}
			}
		}
		else
		{
			Insert(index);
		}
		_current = index;
		_anchor = index;
		Notify();
	}

	void UiSelectionModel::SelectRangeFromAnchor(const std::size_t index)
	{
		if (index >= _itemCount || _mode == UiSelectionMode::None)
		{
			return;
		}
		if (_mode == UiSelectionMode::Single || _anchor == npos)
		{
			Select(index);
			return;
		}
		const std::size_t low{ _anchor < index ? _anchor : index };
		const std::size_t high{ _anchor < index ? index : _anchor };
		_selected.Reset();
		for (std::size_t i{ low }; i <= high; ++i)
		{
			_selected.Add(i);
		}
		_current = index;
		Notify();
	}

	void UiSelectionModel::Click(const std::size_t index, const bool ctrl, const bool shift)
	{
		if (shift)
		{
			SelectRangeFromAnchor(index);
		}
		else if (ctrl)
		{
			Toggle(index);
		}
		else
		{
			Select(index);
		}
	}

	void UiSelectionModel::SelectAll()
	{
		if (_mode != UiSelectionMode::Multi)
		{
			return;
		}
		_selected.Reset();
		for (std::size_t i{ 0 }; i < _itemCount; ++i)
		{
			_selected.Add(i);
		}
		Notify();
	}

	void UiSelectionModel::Clear()
	{
		if (_selected.IsEmpty())
		{
			return;
		}
		_selected.Reset();
		Notify();
	}

	void UiSelectionModel::SetCurrent(const std::size_t index)
	{
		if (index >= _itemCount || _current == index)
		{
			return;
		}
		_current = index;
		Notify();
	}

	void UiSelectionModel::OnItemsInserted(const std::size_t index, const std::size_t count)
	{
		_itemCount += count;
		for (std::size_t& selected : _selected)
		{
			if (selected >= index)
			{
				selected += count;
			}
		}
		if (_current != npos && _current >= index)
		{
			_current += count;
		}
		if (_anchor != npos && _anchor >= index)
		{
			_anchor += count;
		}
	}

	void UiSelectionModel::OnItemsRemoved(const std::size_t index, const std::size_t count)
	{
		bool changed{ false };
		for (std::size_t i{ _selected.Num() }; i-- > 0;)
		{
			if (_selected[i] >= index + count)
			{
				_selected[i] -= count;
			}
			else if (_selected[i] >= index)
			{
				_selected.RemoveAt(i);
				changed = true;
			}
		}
		_itemCount = _itemCount > count ? _itemCount - count : 0;
		const auto shift{ [&](std::size_t& value)
		{
			if (value == npos)
			{
				return;
			}
			if (value >= index + count)
			{
				value -= count;
			}
			else if (value >= index)
			{
				value = index < _itemCount ? index : (_itemCount > 0 ? _itemCount - 1 : npos);
			}
		} };
		shift(_current);
		shift(_anchor);
		if (changed)
		{
			Notify();
		}
	}
}
