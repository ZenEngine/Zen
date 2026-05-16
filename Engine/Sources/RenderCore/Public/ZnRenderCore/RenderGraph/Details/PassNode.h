// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include "DependencyGraph.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	class PassNode : public DependencyGraph::Node
	{
	protected:
		RenderGraph& _renderGraph;

	public:
		explicit PassNode(RenderGraph& renderGraph) noexcept;

		void RegisterResource(RenderGraphHandleBase resourceHandle) noexcept;

		virtual void Resolve() = 0;

		std::vector<VirtualResource*> devirtualize;
		std::vector<VirtualResource*> destroy;
	};

	class RenderPassNode final : public PassNode
	{
	public:
		struct RenderPassData
		{

		};

		RenderPassNode(RenderGraph& renderGraph) noexcept;

		void Resolve() override;
	};
}