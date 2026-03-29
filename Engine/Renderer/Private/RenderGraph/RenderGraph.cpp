#include <ZnRenderer/RenderGraph/RenderGraph.h>

namespace zen
{
	FrameGraphResource RenderGraph::ImportTexture2D(
		const char* name,
		const FrameGraphTexture2D::Desc& desc,
		ITexture* texture)
	{
		FrameGraphTexture2D resource;
		resource.texture = texture;
		return _frameGraph.import(name, desc, std::move(resource));
	}

	void RenderGraph::Compile()
	{
		_frameGraph.compile();
	}

	void RenderGraph::Execute(RenderPassContext* context)
	{
		_frameGraph.execute(context);
	}
}
