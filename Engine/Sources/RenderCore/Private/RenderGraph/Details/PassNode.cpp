#include <ZnRenderCore/RenderGraph/Details/PassNode.h>

namespace zen
{
	PassNode::PassNode(RenderGraph& renderGraph) noexcept
		: Node{ renderGraph.GetGraph() }
		, _renderGraph{ renderGraph }
	{
	}

	void PassNode::RegisterResource(const RenderGraphHandleBase resourceHandle) noexcept
	{
		
	}


	RenderPassNode::RenderPassNode(RenderGraph& renderGraph) noexcept
		: PassNode{ renderGraph }
	{
	}

	void RenderPassNode::Resolve()
	{
		// RHIのRenderPassInfoを構築するための情報を集める。RenderPassDataにまとめる。
	}
}