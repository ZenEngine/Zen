// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include "RenderGraphHandle.h"
#include "RenderGraphTexture.h"
#include "RenderGraphResourceConcepts.h"

#include "Details/DependencyGraph.h"

#include <ZnRhi/Rhi.h>
#include <vector>
#include <memory_resource>

namespace zen
{
	class PassNode;
	class ResourceNode;
	class VirtualResource;


	// サブリソース。トポロジカルソート。CommandListが一つ。
	class RenderGraph final
	{
	public:
		RenderGraph();
		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		/** RenderGraph管理外のオブジェクトをインポートします。 */
		RenderGraphHandle<RenderGraphTexture> Import(const char* name, TRefCountPtr<rhi::Texture>& texture);

		void Compile();
		void Execute(rhi::CommandContext& commandContext);

	private:
		friend class PassNode;
		friend class ResourceNode;
		DependencyGraph& GetGraph() noexcept { return _graph; }

		struct ResourceSlot
		{
			using Index = int16_t;
			Index resourceIndex; /// _resourcesのVirtualResource*のインデックス。 
			Index nodeIndex; /// _resourceNodesのResourceNode*のインデックス。
		};

		RenderGraphHandleBase AddResource(VirtualResource* resource);

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 * 10 }; // 10MBのバッファを使用するモノトニックバッファリソース。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };

		DependencyGraph _graph;

		std::pmr::vector<ResourceSlot> _resourceSlots{ &_memoryResource };
		std::pmr::vector<VirtualResource*> _resources{ &_memoryResource };
		std::pmr::vector<ResourceNode*> _resourceNodes{ &_memoryResource };
		std::pmr::vector<PassNode*> _passNodes{ &_memoryResource };
		std::pmr::vector<PassNode*>::iterator _activePassNodesEnd;
	};

	class RenderGraphBuilder final
	{
		RenderGraphBuilder(const RenderGraphBuilder&) = delete;
		RenderGraphBuilder& operator=(const RenderGraphBuilder&) = delete;
	};
}