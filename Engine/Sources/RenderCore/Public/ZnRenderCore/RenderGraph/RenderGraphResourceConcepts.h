#pragma once

namespace zen
{
	template<typename ResourceType>
	concept RenderGraphResource = requires
	{
		typename ResourceType::Desc;
	};
}