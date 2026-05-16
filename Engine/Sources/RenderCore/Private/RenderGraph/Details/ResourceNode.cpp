#include <ZnRenderCore/RenderGraph/Details/ResourceNode.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	ResourceNode::ResourceNode(RenderGraph& renderGraph)
		: Node{ renderGraph.GetGraph() }
		, _renderGraph{ renderGraph }
	{
	}
}