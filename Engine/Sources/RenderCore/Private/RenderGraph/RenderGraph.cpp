#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/Details/Resource.h>
#include <ZnRenderCore/RenderGraph/Details/ResourceNode.h>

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
		// 有効なパスだけを並べる。
		// 各リソースのFirstUse/LastUseを計算する。
		// FirstPassにDevirtualize, LastPassにDestroyを入れる。
		for (VirtualResource* resource : _resources)
		{
			PassNode* firstUse{ resource->firstUse };
			PassNode* lastUse{ resource->lastUse };
			if (firstUse && lastUse)
			{
				//firstUse->devirtualizeResources.push_back(resource);
				//lastUse->destroyResources.push_back(resource);
			}
		}
	}

	void RenderGraph::Execute(rhi::CommandContext& commandContext)
	{
		// パス開始時に必要なリソースをDevirtualizeする。
		// パス実行前にバリアを入れる。
		// パス本体を実行する。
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