// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include "RenderGraphHandle.h"
#include "RenderGraphTexture.h"
#include "RenderGraphPass.h"
#include "RenderGraphResourceConcepts.h"

#include <ZnRhi/Rhi.h>
#include <vector>
#include <utility>
#include <memory_resource>
#include <concepts>

namespace zen
{
	class PassNode;
	class ResourceNode;
	class RenderGraphVirtualResource;
	class RenderGraphBuilder;

	template<typename F, typename Data>
	concept RGSetupFunc = std::invocable<F, RenderGraphBuilder&, Data&>;
 
	// サブリソース。トポロジカルソート。CommandListが一つ。
	class RenderGraph final
	{
	public:
		RenderGraph();
		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		/** RenderGraph管理外のオブジェクトをインポートします。 */
		RenderGraphHandle<RenderGraphTexture> ImportBackBuffer(const char* name, TRefCountPtr<rhi::Texture>& texture);

		template<typename PassData, RGSetupFunc<PassData> Setup, typename ExecuteLambda>
		void AddRasterPass(const char* passName, Setup setup, ExecuteLambda&& execute);

		template<typename T>
		[[nodiscard]] RenderGraphHandle<T> Write(RenderGraphHandle<T> handle)
		{
			// @TODO 今は同じhandleを返す（versioning後で追加）
			return handle;
		}

		template<typename T>
		[[nodiscard]] RenderGraphHandle<T> Read(RenderGraphHandle<T> handle)
		{
			return handle;
		}

		void Compile();
		void Execute(rhi::CommandContext& commandContext);

	private:
		friend class RenderGraphRegistry;

		RenderGraphHandleBase AddResource(RenderGraphVirtualResource* resource);
		RenderGraphVirtualResource* GetResource(RenderGraphHandleBase handle)
		{
			return _resources[handle._index];
		}

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 * 10 }; // 10MBのバッファを使用するモノトニックバッファリソース。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };
		std::pmr::vector<RenderGraphVirtualResource*> _resources{ &_memoryResource };
		std::pmr::vector<RenderGraphPass> _passes{ &_memoryResource };
	};

	class RenderGraphBuilder final
	{
	public:
		RenderGraphBuilder(RenderGraph& renderGraph)
			: _renderGraph{ renderGraph }
		{}

		RenderGraphBuilder(const RenderGraphBuilder&) = delete;
		RenderGraphBuilder& operator=(const RenderGraphBuilder&) = delete;

		template<typename T>
		[[nodiscard]] RenderGraphHandle<T> Write(RenderGraphHandle<T> input)
		{
			return _renderGraph.Write<T>(input);
		}

		template<typename T>
		[nodiscard] RenderGraphHandle<T> Read(RenderGraphHandle<T> input)
		{
			return _renderGraph.Read<T>(input);
		}

		/** カリングされないようにする */
		void AllowPassCulling(bool enabled)
		{

		}
	private:
		RenderGraph& _renderGraph;
	};

	template<typename PassData, RGSetupFunc<PassData> Setup, typename ExecuteLambda>
	inline void RenderGraph::AddRasterPass(const char* passName, Setup setup, ExecuteLambda&& execute)
	{
		LambdaRenderGraphPass<PassData, ExecuteLambda>* pass{ _allocator.new_object<LambdaRenderGraphPass<PassData, ExecuteLambda>>(std::forward<ExecuteLambda>(execute)) };

		RenderGraphBuilder builder{ *this };
		setup(builder, pass->GetPassData());
	}
}