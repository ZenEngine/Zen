#include "DependencyGraph.h"

// Based on filament
// https://github.com/google/filament/tree/main

#pragma once

namespace zen
{
	class RenderGraph;

	/**
	* RenderGraph内のリソースノード。
	* ライフタイムなどの情報はVirtualResourceに持たせ、ResourceNodeはグラフ構造を管理する。
	*/
	class ResourceNode : public DependencyGraph::Node
	{
	public:
		ResourceNode(RenderGraph& renderGraph);

		ResourceNode(const ResourceNode&) = delete;
		ResourceNode& operator=(const ResourceNode&) = delete;

	private:
		RenderGraph& _renderGraph;
	};
}