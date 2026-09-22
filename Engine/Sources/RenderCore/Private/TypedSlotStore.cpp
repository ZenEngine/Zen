#include <ZnRenderCore/TypedSlotStore.h>
#include <algorithm>

namespace zen
{
	namespace
	{
		constexpr size_t kArenaAlign{ 16 };
	}

	// ---- 配置 ----

	bool TypedSlotLayout::Add(const TypedSlotTypeInfo& info)
	{
		if (const Slot* existing{ Find(info.name) })
		{
			return existing->size == info.size && existing->align == info.align;
		}
		const size_t align{ std::max<size_t>(info.align, 1) };
		const size_t offset{ (_arenaSize + align - 1) / align * align };
		_index.emplace(info.name.GetValue(), static_cast<uint32_t>(_slots.size()));
		_slots.push_back(Slot{ info.name, static_cast<uint32_t>(offset), info.size, info.align, 0 });
		_arenaSize = offset + info.size;
		return true;
	}

	bool TypedSlotLayout::SetTag(const StringId name, const uint8_t tag)
	{
		const int32_t index{ IndexOf(name) };
		if (index < 0)
		{
			return false;
		}
		_slots[static_cast<size_t>(index)].tag = tag;
		return true;
	}

	const TypedSlotLayout::Slot* TypedSlotLayout::Find(const StringId name) const noexcept
	{
		const int32_t index{ IndexOf(name) };
		return index >= 0 ? &_slots[static_cast<size_t>(index)] : nullptr;
	}

	int32_t TypedSlotLayout::IndexOf(const StringId name) const noexcept
	{
		const auto it{ _index.find(name.GetValue()) };
		return it != _index.end() ? static_cast<int32_t>(it->second) : -1;
	}

	// ---- ストア ----

	TypedSlotStore::TypedSlotStore() = default;
	TypedSlotStore::~TypedSlotStore() = default;

	void TypedSlotStore::Bind(const TypedSlotLayout& layout)
	{
		_layout = &layout;
		const size_t bytes{ layout.ArenaSize() + kArenaAlign };
		if (_storage.size() < bytes)
		{
			_storage.assign(bytes, std::byte{ 0 });
		}
		const uintptr_t raw{ reinterpret_cast<uintptr_t>(_storage.data()) };
		_base = reinterpret_cast<std::byte*>((raw + kArenaAlign - 1) / kArenaAlign * kArenaAlign);
		_present.assign(layout.Slots().size(), 0);
	}

	void TypedSlotStore::Clear() noexcept
	{
		std::fill(_present.begin(), _present.end(), static_cast<uint8_t>(0));
	}

	bool TypedSlotStore::Has(const StringId name) const noexcept
	{
		if (_layout == nullptr)
		{
			return false;
		}
		const int32_t index{ _layout->IndexOf(name) };
		return index >= 0 && _present[static_cast<size_t>(index)] != 0;
	}

	const std::byte* TypedSlotStore::Locate(const StringId key, const TypedSlotTypeInfo& info, const bool requirePresent) const noexcept
	{
		if (_layout == nullptr)
		{
			return nullptr;
		}
		const int32_t index{ _layout->IndexOf(key) };
		if (index < 0)
		{
			return nullptr; // 配置に無い = 不在
		}
		const TypedSlotLayout::Slot& slot{ _layout->Slots()[static_cast<size_t>(index)] };
		ZEN_CHECK_MSG(slot.size == info.size && slot.align == info.align, u8"slot の型指紋が配置と一致しません(同名の別型)");
		if (requirePresent && _present[static_cast<size_t>(index)] == 0)
		{
			return nullptr;
		}
		return _base + slot.offset;
	}

	std::byte* TypedSlotStore::LocateMutable(const StringId key, const TypedSlotTypeInfo& info, const bool requirePresent) noexcept
	{
		const int32_t index{ _layout != nullptr ? _layout->IndexOf(key) : -1 };
		if (index < 0)
		{
			if (requirePresent)
			{
				return nullptr; // 部分更新: 不在
			}
			// 配置に無い名前への Write = 捨てる(scratch)。違反として扱うかは呼び手(検査付きラッパー)の責務。
			ZEN_CHECK_MSG(info.size <= kScratchBytes, u8"配置に無い slot が scratch より大きい");
			alignas(16) static std::byte scratch[kScratchBytes]{};
			return scratch;
		}
		const TypedSlotLayout::Slot& slot{ _layout->Slots()[static_cast<size_t>(index)] };
		ZEN_CHECK_MSG(slot.size == info.size && slot.align == info.align, u8"slot の型指紋が配置と一致しません(同名の別型)");
		if (requirePresent && _present[static_cast<size_t>(index)] == 0)
		{
			return nullptr;
		}
		_present[static_cast<size_t>(index)] = 1;
		return _base + slot.offset;
	}
}
