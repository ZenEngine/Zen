#pragma once

namespace zen
{
	template<typename ResourceType>
	concept RenderGraphResourceConcept = requires
	{
		typename ResourceType::Desc;
	};
}