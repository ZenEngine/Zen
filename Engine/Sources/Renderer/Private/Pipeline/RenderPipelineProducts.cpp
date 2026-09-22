#include <ZnRenderer/Pipeline/RenderPipelineProducts.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstdint>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPipelineProducts, Info, All);

	namespace
	{
		// 生成相を基底 Slot::tag に載せる符号(0 = 未設定 = GraphBuild)。
		constexpr uint8_t kTagViewPrepare{ 1 };
		constexpr uint8_t kTagGraphBuild{ 2 };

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

	// ---- 配置(生成相)----

	bool RenderPipelineProductLayout::SetPhase(const StringId name, const RenderProductPhase phase)
	{
		const Slot* const slot{ Find(name) };
		if (slot == nullptr)
		{
			return false;
		}
		if (slot->tag == kTagViewPrepare && phase != RenderProductPhase::ViewPrepare)
		{
			return false; // 既に ViewPrepare と記録済みの成果を GraphBuild と宣言した producer(逆は先勝ち)
		}
		return SetTag(name, phase == RenderProductPhase::ViewPrepare ? kTagViewPrepare : kTagGraphBuild);
	}

	RenderProductPhase RenderPipelineProductLayout::PhaseOf(const StringId name) const noexcept
	{
		const Slot* const slot{ Find(name) };
		return (slot != nullptr && slot->tag == kTagViewPrepare) ? RenderProductPhase::ViewPrepare : RenderProductPhase::GraphBuild;
	}

	// ---- ストア(器 + 宣言検査)----

	RenderPipelineBlackboard::RenderPipelineBlackboard() = default;
	RenderPipelineBlackboard::~RenderPipelineBlackboard() = default;

	void RenderPipelineBlackboard::Bind(const RenderPipelineProductLayout& layout)
	{
		_layout = &layout;
		_store.Bind(layout);
		_reported.clear();
		_violations = 0;
		_current = nullptr;
		_phase = RenderProductPhase::GraphBuild;
	}

	void RenderPipelineBlackboard::Clear() noexcept
	{
		_store.Clear();
		_current = nullptr;
	}

	void RenderPipelineBlackboard::ReportViolation(const StringId key, const RenderPipelineProductAccess access,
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

	const std::byte* RenderPipelineBlackboard::Resolve(const StringId key, const RenderPipelineProductTypeInfo& info,
		const RenderPipelineProductAccess access, const bool requirePresent) const noexcept
	{
		if (_current != nullptr && !_current->Allows(key, access))
		{
			ReportViolation(key, access, access == RenderPipelineProductAccess::Read
				? u8"Requires/Modifies に無い成果を Read しています(Optional なら TryRead を使う)"
				: u8"宣言(Requires/Optional/Modifies/ModifiesIfPresent)に無い成果を読んでいます");
		}
		if (_current != nullptr && _layout != nullptr && _layout->IndexOf(key) >= 0 && _layout->PhaseOf(key) > _phase)
		{
			ReportViolation(key, access, u8"生成相(BuildGraph)より前の相(PrepareView)で読んでいます(Produces<T>(ViewPrepare) の成果だけが PrepareView で読める)");
		}
		return _store.Locate(key, info, requirePresent);
	}

	std::byte* RenderPipelineBlackboard::ResolveMutable(const StringId key, const RenderPipelineProductTypeInfo& info,
		const RenderPipelineProductAccess access, const bool requirePresent) noexcept
	{
		if (_current != nullptr && !_current->Allows(key, access))
		{
			ReportViolation(key, access, u8"Produces/Modifies/ModifiesIfPresent に無い成果へ書いています");
		}
		// 配置に無い成果への Write は器が scratch へ落とす(捨てる)。宣言違反は上で数えた。
		return _store.LocateMutable(key, info, requirePresent);
	}
}
