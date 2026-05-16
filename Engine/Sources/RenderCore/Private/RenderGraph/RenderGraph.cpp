#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/Details/PassNode.h>
#include <ZnRenderCore/RenderGraph/Details/Resource.h>
#include <ZnRenderCore/RenderGraph/Details/ResourceNode.h>
#include <algorithm>

namespace zen
{
	RenderGraph::RenderGraph()
	{
		_resourceNodes.reserve(256);
	}

	RenderGraphHandle<RenderGraphTexture> RenderGraph::Import(const char* name, TRefCountPtr<rhi::Texture>& texture)
	{
		// 仮想リソースを作成し、リソースノードに追加する。
		ImportedResource<RenderGraphTexture>* virtualResource{ _allocator.new_object<ImportedResource<RenderGraphTexture>>(name, texture->GetDesc()) };
		return RenderGraphHandle<RenderGraphTexture>(AddResource(virtualResource));
	}

	void RenderGraph::Compile()
	{
		// 不要なパスをカリングする。
		DependencyGraph& dependencyGraph{ _graph };
		dependencyGraph.Cull();

		// 有効なパスだけを並べる。
		_activePassNodesEnd = std::stable_partition(
			_passNodes.begin(), _passNodes.end(), [](auto const& pPassNode) {
				return !pPassNode->IsCulled();
			});

		auto first = _passNodes.begin();
		const auto activePassNodesEnd = _activePassNodesEnd;
		while (first != activePassNodesEnd) 
		{
			PassNode* const passNode = *first;
			first++;
			ZEN_ASSERT(!passNode->IsCulled());

			const DependencyGraph::EdgeContainer& reads{ dependencyGraph.GetIncomingEdges(passNode) };
			for (DependencyGraph::Edge* const edge : reads) {
				// all incoming edges should be valid by construction
				ZEN_ASSERT(dependencyGraph.IsEdgeValid(edge));
				ResourceNode* pNode = static_cast<ResourceNode*>(dependencyGraph.GetNode(edge->fromNodeId));
				// @TODO Must
				//passNode->RegisterResource(pNode->resourceHandle);
			}

			passNode->Resolve();
		}
		// 各リソースのFirstUse/LastUseを計算する。
		// FirstPassにDevirtualize, LastPassにDestroyを入れる。
		for (VirtualResource* resource : _resources)
		{
			//if (resource->refCount)
			//{
			//	PassNode* firstUse{ resource->firstUse };
			//	PassNode* lastUse{ resource->lastUse };
			//	if (firstUse && lastUse)
			//	{
			//		//firstUse->devirtualizeResources.push_back(resource);
			//		//lastUse->destroyResources.push_back(resource);
			//	}
			//}
		}

		// Split Barrierの計算。
		for (VirtualResource* resource : _resources)
		{
			// カリングされたリソースはスキップ
			if (!resource->firstUse || !resource->lastUse)
			{
				continue;
			}
			PassNode* producer{ nullptr };
			PassNode* consumer{ nullptr };
		}
	}

	void RenderGraph::Execute(rhi::CommandContext& commandContext)
	{
		auto first = _passNodes.begin();
		const auto activePassNodesEnd = _activePassNodesEnd;
		while (first != activePassNodesEnd) 
		{
			PassNode* const node = *first;
			first++;
			ZEN_ASSERT(!node->IsCulled());

			// パス開始時に必要なリソースをDevirtualizeする。
			for (VirtualResource* resource : node->devirtualize) 
			{
				ZEN_ASSERT(resource->firstUse == node);
				//resource->Devirtualize(context);
			}

			// パス実行前にバリアを入れる。

			// パス本体を実行する。
			//
		}
	}

	RenderGraphHandleBase RenderGraph::AddResource(VirtualResource* resource)
	{
		// 常に配列は増加なので、sizeがそのままインデックスになる。
		RenderGraphHandleBase handle{ static_cast<RenderGraphHandleBase::Index>(_resourceSlots.size()) };
		ResourceSlot& slot{ _resourceSlots.emplace_back() };
		slot.resourceIndex = static_cast<ResourceSlot::Index>(_resources.size());
		slot.nodeIndex = static_cast<ResourceSlot::Index>(_resourceNodes.size());
		_resources.push_back(resource);
		ResourceNode* resourceNode{ _allocator.new_object<ResourceNode>(*this) };
		_resourceNodes.push_back(resourceNode);
		return handle;
	}
}