#pragma once
#include "RenderGraphResourceConcepts.h"
#include <limits>
#include <cstdint>

namespace zen
{
	class RenderGraphHandleBase
	{
	public:
		using Index = uint16_t;
		
		RenderGraphHandleBase() = default;

		[[nodiscard]] bool IsValid() const noexcept
		{
			return _index != InvalidIndex;
		}

		bool operator==(const RenderGraphHandleBase& rhs) const noexcept
		{
			return (_index == rhs._index);
		}

		bool operator!=(const RenderGraphHandleBase& rhs) const noexcept
		{
			return !(*this == rhs);
		}

	private:
		friend class RenderGraph;

		explicit RenderGraphHandleBase(Index resourceSlotIndex)
			: _index(resourceSlotIndex)
		{
		}
		static constexpr Index InvalidIndex{ (std::numeric_limits<Index>::max)()};
		Index _index{ InvalidIndex };
	};

	template<RenderGraphResourceConcept T>
	class RenderGraphHandle : public RenderGraphHandleBase
	{
	public:
		using RenderGraphHandleBase::RenderGraphHandleBase;
		RenderGraphHandle() = default;
		
		explicit RenderGraphHandle(const RenderGraphHandleBase r) : RenderGraphHandleBase(r) {}
	};
}