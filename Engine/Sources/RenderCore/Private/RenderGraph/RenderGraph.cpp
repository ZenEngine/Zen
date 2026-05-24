#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphResource.h>
#include <algorithm>

namespace zen
{
	RenderGraph::RenderGraph()
	{

	}

	RenderGraphTextureHandle RenderGraph::ImportBackBuffer(const char* name, TRefCountPtr<rhi::Texture>& texture)
	{
		// 仮想リソースを作成し、リソースノードに追加する。
		// @TODO Must: Descを引数から取るようにする。
		ImportedRenderTarget* virtualResource{ _allocator.new_object<ImportedRenderTarget>(name, Translate(texture->GetDesc()), texture)};
		return RenderGraphTextureHandle(AddResource(virtualResource));
	}

	void RenderGraph::Compile()
	{
		// 不要なパスをカリングする。


		// 有効なパスだけを並べる。
		for (RenderGraphPass* pass : _passes)
		{

		}

		// 各リソースのFirstUse/LastUseを計算する。
		// FirstPassにDevirtualize, LastPassにDestroyを入れる。
		//for (VirtualResource* resource : _resources)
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
	}

	void RenderGraph::Execute(rhi::CommandContext& commandContext)
	{
		// パス本体を実行する。
		for (RenderGraphPass* pass : _passes)
		{
			if (pass->IsCulled())
			{
				continue;
			}
			// パス開始時に必要なリソースをDevirtualizeする。

			// パス実行前にバリアを入れる。
			pass->SubmitBarriers(commandContext);
			// pass->GetRenderTargetBindingSlots();これからRenderPassInfoを作成する。
			commandContext.BeginRenderPass(rhi::RenderPassInfo{});
			RenderGraphRegistry registry{ *this, *pass };
			pass->Execute(registry, commandContext);
			commandContext.EndRenderPass();
		}
	}

	RenderGraphHandleBase RenderGraph::AddResource(RenderGraphResource* resourceToAdd)
	{
		// 常に配列は増加なので、sizeがそのままインデックスになる。
		RenderGraphHandleBase handle{ static_cast<RenderGraphHandleBase::Index>(_resources.size()) };
		_resources.push_back(resourceToAdd);
		return handle;
	}

	RenderGraphBuilder RenderGraph::AddRenderGraphPass(RenderGraphPass* passToAdd)
	{
		_passes.push_back(passToAdd);
		return RenderGraphBuilder{ *this, *passToAdd };
	}
}