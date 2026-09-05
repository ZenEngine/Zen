#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPipelineProducts, Info, All);

	namespace
	{
		constexpr size_t kArenaAlign{ 16 };

		[[nodiscard]] const char8_t* AccessName(const RenderPipelineProductAccess access) noexcept
		{
			switch (access)
			{
			case RenderPipelineProductAccess::Read: return u8"Read";
			case RenderPipelineProductAccess::TryRead: return u8"TryRead";
			case RenderPipelineProductAccess::Write: return u8"Write";
			}
			return u8"?";
		}
	}

	// ---- 配置 ----

	bool RenderPipelineProductLayout::Add(const RenderPipelineProductTypeInfo& info)
	{
		if (const Slot* existing{ Find(info.name) })
		{
			return existing->size == info.size && existing->align == info.align;
		}
		const size_t align{ std::max<size_t>(info.align, 1) };
		const size_t offset{ (_arenaSize + align - 1) / align * align };
		_index.emplace(info.name.GetValue(), static_cast<uint32_t>(_slots.size()));
		_slots.push_back(Slot{ info.name, static_cast<uint32_t>(offset), info.size, info.align });
		_arenaSize = offset + info.size;
		return true;
	}

	bool RenderPipelineProductLayout::SetPhase(const StringId name, const RenderProductPhase phase)
	{
		const int32_t index{ IndexOf(name) };
		if (index < 0)
		{
			return false;
		}
		Slot& slot{ _slots[static_cast<size_t>(index)] };
		if (slot.phase != phase && slot.phase != RenderProductPhase::GraphBuild)
		{
			return false; // 既に ViewPrepare と記録済みの成果を GraphBuild と宣言した producer(逆は先勝ち)
		}
		slot.phase = phase;
		return true;
	}

	const RenderPipelineProductLayout::Slot* RenderPipelineProductLayout::Find(const StringId name) const noexcept
	{
		const int32_t index{ IndexOf(name) };
		return index >= 0 ? &_slots[static_cast<size_t>(index)] : nullptr;
	}

	int32_t RenderPipelineProductLayout::IndexOf(const StringId name) const noexcept
	{
		const auto it{ _index.find(name.GetValue()) };
		return it != _index.end() ? static_cast<int32_t>(it->second) : -1;
	}

	// ---- ストア ----

	RenderPipelineProductStore::RenderPipelineProductStore() = default;
	RenderPipelineProductStore::~RenderPipelineProductStore() = default;

	void RenderPipelineProductStore::Bind(const RenderPipelineProductLayout& layout)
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
		_reported.clear();
		_violations = 0;
		_current = nullptr;
		_phase = RenderProductPhase::GraphBuild;
	}

	void RenderPipelineProductStore::Clear() noexcept
	{
		std::fill(_present.begin(), _present.end(), static_cast<uint8_t>(0));
		_current = nullptr;
	}

	bool RenderPipelineProductStore::Has(const StringId name) const noexcept
	{
		if (_layout == nullptr)
		{
			return false;
		}
		const int32_t index{ _layout->IndexOf(name) };
		return index >= 0 && _present[static_cast<size_t>(index)] != 0;
	}

	void RenderPipelineProductStore::ReportViolation(const StringId key, const RenderPipelineProductAccess access,
		const char8_t* why) const noexcept
	{
		++_violations;
		const uint64_t token{ (static_cast<uint64_t>(_current != nullptr ? _current->id.GetValue() : 0u) << 32)
			| key.GetValue() | (static_cast<uint64_t>(access) << 30) };
		if (std::find(_reported.begin(), _reported.end(), token) != _reported.end())
		{
			return;
		}
		_reported.push_back(token);
		ZEN_LOG(LogRenderPipelineProducts, Error,
			u8"[RenderPipeline] ノード '{Node}' の成果 '{Product}' への {Access} は宣言と矛盾します: {Why}",
			_current != nullptr ? reinterpret_cast<const char8_t*>(_current->id.ToString().data()) : u8"(core)",
			reinterpret_cast<const char8_t*>(key.ToString().data()), AccessName(access), why);
	}

	const std::byte* RenderPipelineProductStore::Resolve(const StringId key, const RenderPipelineProductTypeInfo& info,
		const RenderPipelineProductAccess access, const bool requirePresent) const noexcept
	{
		if (_current != nullptr && !_current->Allows(key, access))
		{
			ReportViolation(key, access, access == RenderPipelineProductAccess::Read
				? u8"Requires/Modifies に無い成果を Read しています(Optional なら TryRead を使う)"
				: u8"宣言(Requires/Optional/Modifies/ModifiesIfPresent)に無い成果を読んでいます");
		}
		if (_layout == nullptr)
		{
			return nullptr;
		}
		const int32_t index{ _layout->IndexOf(key) };
		if (index < 0)
		{
			return nullptr; // 誰も宣言していない成果(配置に無い)= 不在
		}
		const RenderPipelineProductLayout::Slot& slot{ _layout->Slots()[static_cast<size_t>(index)] };
		ZEN_CHECK_MSG(slot.size == info.size && slot.align == info.align,
			u8"成果の型指紋が配置と一致しません(同名の別型)");
		if (_current != nullptr && slot.phase > _phase)
		{
			ReportViolation(key, access, u8"生成相(BuildGraph)より前の相(PrepareView)で読んでいます(Produces<T>(ViewPrepare) の成果だけが PrepareView で読める)");
		}
		if (requirePresent && _present[static_cast<size_t>(index)] == 0)
		{
			return nullptr;
		}
		return _base + slot.offset;
	}

	std::byte* RenderPipelineProductStore::ResolveMutable(const StringId key, const RenderPipelineProductTypeInfo& info,
		const RenderPipelineProductAccess access, const bool requirePresent) noexcept
	{
		if (_current != nullptr && !_current->Allows(key, access))
		{
			ReportViolation(key, access, u8"Produces/Modifies/ModifiesIfPresent に無い成果へ書いています");
		}
		const int32_t index{ _layout != nullptr ? _layout->IndexOf(key) : -1 };
		if (index < 0)
		{
			if (requirePresent)
			{
				return nullptr; // TryMutable: 不在
			}
			// 誰も宣言していない成果への Write = 配置が無い。捨てる(scratch)。宣言違反は上で数えた。
			ZEN_CHECK_MSG(info.size <= kScratchBytes, u8"配置に無い成果が scratch より大きい");
			alignas(16) static std::byte scratch[kScratchBytes]{};
			return scratch;
		}
		const RenderPipelineProductLayout::Slot& slot{ _layout->Slots()[static_cast<size_t>(index)] };
		ZEN_CHECK_MSG(slot.size == info.size && slot.align == info.align,
			u8"成果の型指紋が配置と一致しません(同名の別型)");
		if (requirePresent && _present[static_cast<size_t>(index)] == 0)
		{
			return nullptr;
		}
		_present[static_cast<size_t>(index)] = 1;
		return _base + slot.offset;
	}
}
