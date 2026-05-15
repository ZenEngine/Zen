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

	private:
		friend class RenderGraph;

		// ユーザーが自分でRenderGraphHandleを作成できないように、コンストラクタはprivateにする。
		RenderGraphHandleBase() = default;
		explicit RenderGraphHandleBase(Index resourceSlotIndex)
			: _index(resourceSlotIndex)
		{
		}
		static constexpr Index InvalidIndex{ (std::numeric_limits<Index>::max)()};
		Index _index{ InvalidIndex };
	};

	template<RenderGraphResource T>
	class RenderGraphHandle : public RenderGraphHandleBase
	{
	public:

	};
}