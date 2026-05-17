// Based on filament
// https://github.com/google/filament/tree/main

#pragma once
#include "RenderGraphHandle.h"
#include "RenderGraphTexture.h"
#include "RenderGraphResourceConcepts.h"

#include "Details/DependencyGraph.h"

#include <ZnRhi/Rhi.h>
#include <vector>
#include <cstdint>
#include <functional>
#include <string>
#include <memory>
#include <memory_resource>
#include <utility>

struct RpsCmdCallbackContext;
struct RpsRenderGraphBuilder_T;
using RpsRenderGraphBuilder = RpsRenderGraphBuilder_T*;
using RpsConstant = const void*;
using RpsResult = int32_t;

namespace zen
{
	class PassNode;
	class ResourceNode;
	class VirtualResource;
	class RenderGraphPassBuilder;


	// サブリソース。トポロジカルソート。CommandListが一つ。
	class RenderGraph final
	{
	public:
		RenderGraph();
		~RenderGraph();
		RenderGraph(const RenderGraph&) = delete;
		RenderGraph& operator=(const RenderGraph&) = delete;

		/** RenderGraph管理外のオブジェクトをインポートします。 */
		RenderGraphHandle<RenderGraphTexture> Import(const char* name, TRefCountPtr<rhi::Texture>& texture);

		template<typename TPassData, typename TSetup, typename TExecute>
		void AddPass(const char* name, TSetup&& setup, TExecute&& execute)
		{
			std::shared_ptr<TPassData> passData = std::make_shared<TPassData>();
			const uint32_t passIndex = static_cast<uint32_t>(_rpsPasses.size());
			_rpsPasses.emplace_back();
			RpsPass& pass = _rpsPasses.back();
			pass.name = (name != nullptr) ? name : "UnnamedPass";

			RenderGraphPassBuilder passBuilder{ *this, passIndex };
			setup(passBuilder, *passData);

			pass.execute = [passData, executeFunction = std::forward<TExecute>(execute)](rhi::CommandContext& commandContext)
			{
				executeFunction(commandContext, *passData);
			};
			_isRpsGraphDirty = true;
		}

		void Compile();
		void Execute(rhi::CommandContext& commandContext);

	private:
		friend class PassNode;
		friend class ResourceNode;
		friend class RenderGraphPassBuilder;
		DependencyGraph& GetGraph() noexcept { return _graph; }

		struct RpsPass final
		{
			std::string name;
			std::function<void(rhi::CommandContext&)> execute;
			std::vector<RenderGraphHandleBase> readResources;
			std::vector<RenderGraphHandleBase> writeResources;
		};

		struct ResourceSlot
		{
			using Index = int16_t;
			Index resourceIndex; /// _resourcesのVirtualResource*のインデックス。 
			Index nodeIndex; /// _resourceNodesのResourceNode*のインデックス。
		};

		RenderGraphHandleBase AddResource(VirtualResource* resource);
		void RegisterRead(uint32_t passIndex, RenderGraphHandleBase resourceHandle);
		void RegisterWrite(uint32_t passIndex, RenderGraphHandleBase resourceHandle);

		struct RpsRuntimeState;
		static RpsRuntimeState* CreateRpsRuntimeState();
		static void DestroyRpsRuntimeState(RpsRuntimeState* runtimeState);
		static RpsResult BuildRpsRenderGraph(RpsRenderGraphBuilder builder, const RpsConstant* args, uint32_t numArgs);
		static void ExecuteRpsPass(const RpsCmdCallbackContext* context);

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 * 10 }; // 10MBのバッファを使用するモノトニックバッファリソース。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };

		DependencyGraph _graph;

		std::pmr::vector<ResourceSlot> _resourceSlots{ &_memoryResource };
		std::pmr::vector<VirtualResource*> _resources{ &_memoryResource };
		std::pmr::vector<ResourceNode*> _resourceNodes{ &_memoryResource };
		std::pmr::vector<PassNode*> _passNodes{ &_memoryResource };
		std::pmr::vector<PassNode*>::iterator _activePassNodesEnd;

		RpsRuntimeState* _rpsRuntimeState{ nullptr };
		std::vector<RpsPass> _rpsPasses{};
		uint64_t _rpsFrameIndex{ 0 };
		bool _isRpsGraphDirty{ true };
	};

	class RenderGraphPassBuilder final
	{
	public:
		RenderGraphPassBuilder(RenderGraph& renderGraph, uint32_t passIndex) noexcept
			: _renderGraph(renderGraph)
			, _passIndex(passIndex)
		{
		}

		RenderGraphHandle<RenderGraphTexture> Read(RenderGraphHandle<RenderGraphTexture> resource)
		{
			_renderGraph.RegisterRead(_passIndex, resource);
			return resource;
		}

		RenderGraphHandle<RenderGraphTexture> Write(RenderGraphHandle<RenderGraphTexture> resource)
		{
			_renderGraph.RegisterWrite(_passIndex, resource);
			return resource;
		}

	private:
		RenderGraph& _renderGraph;
		uint32_t _passIndex;
	};

	class RenderGraphBuilder final
	{
		RenderGraphBuilder(const RenderGraphBuilder&) = delete;
		RenderGraphBuilder& operator=(const RenderGraphBuilder&) = delete;
	};
}
