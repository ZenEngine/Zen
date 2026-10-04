#include <ZnRenderer/SubsurfaceProfileTable.h>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] bool SameProfile(const SubsurfaceProfileGpu& a, const SubsurfaceProfileGpu& b) noexcept
		{
			// パディングまで値を持つ平らな struct なのでバイト比較でよい(パディングは常に 0 で初期化される)。
			return std::memcmp(&a, &b, sizeof(SubsurfaceProfileGpu)) == 0;
		}
	}

	SubsurfaceProfileTable::SubsurfaceProfileTable()
	{
		_occupied.fill(0);
		_occupied[kDefaultSlot] = 1;
		_releasedFrame.fill(kNeverReleased);
	}

	void SubsurfaceProfileTable::SetDefault(const SubsurfaceProfileGpu& profile) noexcept
	{
		if (!SameProfile(_entries[kDefaultSlot], profile))
		{
			_entries[kDefaultSlot] = profile;
			_dirty = true;
		}
	}

	uint32_t SubsurfaceProfileTable::FindFreeSlot(const uint64_t frameIndex) const noexcept
	{
		// 一度も使っていない枠を先に使う。無ければ、解放が今のフレームより前の枠を使う
		// (今のフレームに解放された枠は、そのフレームの G-Buffer に番号が残っているかもしれない)。
		uint32_t reusable{ kDefaultSlot };
		for (uint32_t slot{ 1 }; slot < kCapacity; ++slot)
		{
			if (_occupied[slot] != 0)
			{
				continue;
			}
			if (_releasedFrame[slot] == kNeverReleased)
			{
				return slot;
			}
			if (reusable == kDefaultSlot && _releasedFrame[slot] < frameIndex)
			{
				reusable = slot;
			}
		}
		return reusable;
	}

	uint32_t SubsurfaceProfileTable::Acquire(const Guid& id, const SubsurfaceProfileGpu& profile, const uint64_t frameIndex)
	{
		if (!id.IsValid())
		{
			return kDefaultSlot;
		}
		if (const auto it{ _slots.find(id) }; it != _slots.end())
		{
			++it->second.referenceCount;
			return it->second.slot;
		}
		const uint32_t slot{ FindFreeSlot(frameIndex) };
		if (slot == kDefaultSlot)
		{
			++_overflowCount;
			return kDefaultSlot;
		}
		_occupied[slot] = 1;
		_entries[slot] = profile;
		_slots.emplace(id, SlotInfo{ .slot = slot, .referenceCount = 1 });
		_dirty = true;
		return slot;
	}

	void SubsurfaceProfileTable::Release(const Guid& id, const uint64_t frameIndex) noexcept
	{
		const auto it{ _slots.find(id) };
		if (it == _slots.end())
		{
			return;
		}
		if (--it->second.referenceCount > 0)
		{
			return;
		}
		// 中身は残す(同じフレームの画素がまだこの番号を読む)。次に割り当てられたときに上書きされる。
		const uint32_t slot{ it->second.slot };
		_occupied[slot] = 0;
		_releasedFrame[slot] = frameIndex;
		_slots.erase(it);
	}

	bool SubsurfaceProfileTable::Update(const Guid& id, const SubsurfaceProfileGpu& profile) noexcept
	{
		const auto it{ _slots.find(id) };
		if (it == _slots.end())
		{
			return false;
		}
		SubsurfaceProfileGpu& entry{ _entries[it->second.slot] };
		if (!SameProfile(entry, profile))
		{
			entry = profile;
			_dirty = true;
		}
		return true;
	}

	uint32_t SubsurfaceProfileTable::FindSlot(const Guid& id) const noexcept
	{
		const auto it{ _slots.find(id) };
		return it != _slots.end() ? it->second.slot : kDefaultSlot;
	}

	uint32_t SubsurfaceProfileTable::ReferenceCount(const Guid& id) const noexcept
	{
		const auto it{ _slots.find(id) };
		return it != _slots.end() ? it->second.referenceCount : 0u;
	}
}
