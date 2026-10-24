#include <ZnUiCore/Widgets/UiForEach.h>

namespace zen::ui
{
	void UiForEach::MountChildren(UiRoot& /*root*/, UiMountScope& /*scope*/)
	{
		// 子は SyncItems が per-item スコープでマウントする。
	}

	void UiForEach::UnmountChildren()
	{
		for (std::size_t i{ 0 }; i < _children.Num(); ++i)
		{
			if (_children[i] != nullptr && _children[i]->IsMounted())
			{
				_itemScopes[i]->Reset();
				_children[i]->Unmount();
			}
		}
	}

	bool UiForEach::ContainsKey(const TArray<uint64_t>& keys, const uint64_t key) noexcept
	{
#if ZEN_DEBUG || defined(ZEN_UI_CHECK_KEYS)
		for (const uint64_t existing : keys)
		{
			if (existing == key)
			{
				return true;
			}
		}
		return false;
#else
		(void)keys;
		(void)key;
		return false;
#endif
	}

	std::size_t UiForEach::FindOldSlot(const uint64_t key, std::size_t& cursor)
	{
		// fast path: 前回と同じ順序なら cursor の位置にある。
		if (cursor < _keys.Num() && _children[cursor] != nullptr && _keys[cursor] == key)
		{
			return cursor++;
		}
		// fallback: 旧 key の索引(初回のみ構築)。
		if (_keyIndex.slots.IsEmpty() && !_keys.IsEmpty())
		{
			std::size_t capacity{ 16 };
			while (capacity < _keys.Num() * 2)
			{
				capacity *= 2;
			}
			_keyIndex.keys.Resize(capacity);
			_keyIndex.slots.Resize(capacity);
			for (std::size_t i{ 0 }; i < capacity; ++i)
			{
				_keyIndex.slots[i] = -1;
			}
			for (std::size_t i{ 0 }; i < _keys.Num(); ++i)
			{
				std::size_t bucket{ static_cast<std::size_t>(_keys[i] * 0x9E3779B97F4A7C15ull) & (capacity - 1) };
				while (_keyIndex.slots[bucket] >= 0)
				{
					bucket = (bucket + 1) & (capacity - 1);
				}
				_keyIndex.keys[bucket] = _keys[i];
				_keyIndex.slots[bucket] = static_cast<int64_t>(i);
			}
		}
		if (_keyIndex.slots.IsEmpty())
		{
			return kNotFound;
		}
		const std::size_t capacity{ _keyIndex.slots.Num() };
		std::size_t bucket{ static_cast<std::size_t>(key * 0x9E3779B97F4A7C15ull) & (capacity - 1) };
		while (_keyIndex.slots[bucket] >= 0)
		{
			if (_keyIndex.keys[bucket] == key)
			{
				const std::size_t slot{ static_cast<std::size_t>(_keyIndex.slots[bucket]) };
				if (_children[slot] != nullptr)
				{
					cursor = slot + 1;
					return slot;
				}
				return kNotFound;	// 既に別の項目へ移動済み(重複 key)
			}
			bucket = (bucket + 1) & (capacity - 1);
		}
		return kNotFound;
	}
}
