#pragma once
#include "RenderGraphHandle.h"
#include "RenderGraphTexture.h"
#include "RenderGraphResourceConcepts.h"

#include <ZnRhi/Rhi.h>
#include <vector>
#include <cstdint>
#include <string>
#include <memory_resource>
#include <type_traits>
#include <utility>

struct RpsCmdCallbackContext;
struct RpsRenderGraphBuilder_T;
using RpsRenderGraphBuilder = RpsRenderGraphBuilder_T*;
using RpsConstant = const void*;
using RpsResult = int32_t;

namespace zen
{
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
			const uint32_t passIndex = static_cast<uint32_t>(_rpsPasses.size());
			RpsPass& pass = _rpsPasses.emplace_back(&_memoryResource);
			pass.name = (name != nullptr) ? name : "UnnamedPass";

			struct PassExecutePayload final
			{
				TPassData passData{};
				std::decay_t<TExecute> executeFunction;

				explicit PassExecutePayload(TExecute&& inExecute)
					: passData{}
					, executeFunction(std::forward<TExecute>(inExecute))
				{
				}
			};

			auto* executePayload = _allocator.new_object<PassExecutePayload>(std::forward<TExecute>(execute));

			RenderGraphPassBuilder passBuilder{ *this, passIndex };
			setup(passBuilder, executePayload->passData);

			pass.execute = PassExecuteCallback
			{
				.function = [](void* payload, rhi::CommandContext& commandContext)
				{
					auto* typedPayload = static_cast<PassExecutePayload*>(payload);
					typedPayload->executeFunction(commandContext, typedPayload->passData);
				},
				.payload = executePayload
			};
			_isRpsGraphDirty = true;
		}

		void Compile();
		void Execute(rhi::CommandContext& commandContext);

	private:
		friend class RenderGraphPassBuilder;

		struct PassExecuteCallback final
		{
			using Function = void (*)(void* payload, rhi::CommandContext& commandContext);

			Function function{ nullptr };
			void* payload{ nullptr };

			void operator()(rhi::CommandContext& commandContext) const
			{
				if (function != nullptr)
				{
					function(payload, commandContext);
				}
			}
		};

		struct RpsPass final
		{
			explicit RpsPass(std::pmr::memory_resource* memoryResource)
				: name(memoryResource)
				, readResources(memoryResource)
				, writeResources(memoryResource)
			{
			}

			std::pmr::string name;
			PassExecuteCallback execute{};
			std::pmr::vector<RenderGraphHandleBase> readResources;
			std::pmr::vector<RenderGraphHandleBase> writeResources;
		};

		struct ResourceSlot
		{
			using Index = int16_t;
			Index resourceIndex; /// _resourcesのVirtualResource*のインデックス。 
		};

		RenderGraphHandleBase AddResource(VirtualResource* resource);
		void RegisterRead(uint32_t passIndex, RenderGraphHandleBase resourceHandle);
		void RegisterWrite(uint32_t passIndex, RenderGraphHandleBase resourceHandle);

		struct RpsRuntimeState;
		static RpsRuntimeState* CreateRpsRuntimeState(RenderGraph& renderGraph, rhi::CommandContext& commandContext);
		static void DestroyRpsRuntimeState(RpsRuntimeState* runtimeState);
		static RpsResult BuildRpsRenderGraph(RpsRenderGraphBuilder builder, const RpsConstant* args, uint32_t numArgs);
		static void ExecuteRpsPass(const RpsCmdCallbackContext* context);

		std::pmr::monotonic_buffer_resource _memoryResource{ 1024 * 1024 * 10 }; // 10MBのバッファを使用するモノトニックバッファリソース。
		std::pmr::polymorphic_allocator<> _allocator{ &_memoryResource };

		std::pmr::vector<ResourceSlot> _resourceSlots{ &_memoryResource };
		std::pmr::vector<VirtualResource*> _resources{ &_memoryResource };

		RpsRuntimeState* _rpsRuntimeState{ nullptr };
		std::pmr::vector<RpsPass> _rpsPasses{ &_memoryResource };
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
