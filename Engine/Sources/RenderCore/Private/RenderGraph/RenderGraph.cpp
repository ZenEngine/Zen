#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/Details/Resource.h>
#include <rps/runtime/common/rps_runtime.h>
#include <new>

namespace zen
{
	namespace
	{
		thread_local RenderGraph* gRpsBuildRenderGraph{ nullptr };
	}

	struct RenderGraph::RpsRuntimeState final
	{
		RpsDevice device{ RPS_NULL_HANDLE };
		RpsRenderGraph renderGraph{ RPS_NULL_HANDLE };
	};

	RenderGraph::RpsRuntimeState* RenderGraph::CreateRpsRuntimeState(RenderGraph& renderGraph, rhi::CommandContext& commandContext)
	{
		RpsRuntimeState* runtimeState = new (std::nothrow) RpsRuntimeState();
		if (runtimeState == nullptr)
		{
			return nullptr;
		}

		if (!commandContext.CreateRpsRuntimeDevice(&runtimeState->device))
		{
			delete runtimeState;
			return nullptr;
		}

		RpsRenderGraphSignatureDesc signatureDesc{};
		signatureDesc.numParams = 0;
		signatureDesc.numNodeDescs = 0;
		signatureDesc.maxExternalResources = 0;
		signatureDesc.pParamDescs = nullptr;
		signatureDesc.pNodeDescs = nullptr;
		signatureDesc.name = "ZenRenderGraph";

		RpsProgramCreateInfo programCreateInfo{};
		programCreateInfo.pSignatureDesc = &signatureDesc;
		programCreateInfo.hRpslEntryPoint = RPS_NULL_HANDLE;
		programCreateInfo.defaultNodeCallback.pfnCallback = &RenderGraph::ExecuteRpsPass;
		programCreateInfo.defaultNodeCallback.pUserContext = &renderGraph;
		programCreateInfo.defaultNodeCallback.flags = RPS_CMD_CALLBACK_FLAG_NONE;

		RpsRenderGraphCreateInfo renderGraphCreateInfo{};
		renderGraphCreateInfo.mainEntryCreateInfo = programCreateInfo;
		renderGraphCreateInfo.renderGraphFlags = RPS_RENDER_GRAPH_FLAG_NONE;
		renderGraphCreateInfo.numPhases = 0;
		renderGraphCreateInfo.pPhases = nullptr;

		if (rpsRenderGraphCreate(runtimeState->device, &renderGraphCreateInfo, &runtimeState->renderGraph) != RPS_OK)
		{
			rpsDeviceDestroy(runtimeState->device);
			delete runtimeState;
			return nullptr;
		}

		return runtimeState;
	}

	void RenderGraph::DestroyRpsRuntimeState(RpsRuntimeState* runtimeState)
	{
		if (runtimeState == nullptr)
		{
			return;
		}

		if (runtimeState->renderGraph)
		{
			rpsRenderGraphDestroy(runtimeState->renderGraph);
		}
		if (runtimeState->device)
		{
			rpsDeviceDestroy(runtimeState->device);
		}
		delete runtimeState;
	}

	RpsResult RenderGraph::BuildRpsRenderGraph(RpsRenderGraphBuilder builder, const RpsConstant*, uint32_t)
	{
		if (gRpsBuildRenderGraph == nullptr)
		{
			return RPS_ERROR_INVALID_OPERATION;
		}

		for (uint32_t passIndex = 0; passIndex < static_cast<uint32_t>(gRpsBuildRenderGraph->_rpsPasses.size()); ++passIndex)
		{
			RpsPass& pass = gRpsBuildRenderGraph->_rpsPasses[passIndex];

			RpsNodeDesc nodeDesc{};
			nodeDesc.flags = RPS_NODE_DECL_GRAPHICS_BIT;
			nodeDesc.numParams = 0;
			nodeDesc.pParamDescs = nullptr;
			nodeDesc.name = pass.name.c_str();

			const RpsNodeDeclId nodeDeclId = rpsRenderGraphDeclareDynamicNode(builder, &nodeDesc);
			if (nodeDeclId == RPS_NODEDECL_ID_INVALID)
			{
				return RPS_ERROR_OUT_OF_MEMORY;
			}

			const RpsNodeId nodeId = rpsRenderGraphAddNode(
				builder,
				nodeDeclId,
				passIndex,
				nullptr,
				nullptr,
				RPS_CMD_CALLBACK_FLAG_NONE,
				nullptr,
				0);
			if (nodeId == RPS_INDEX_NONE_U32)
			{
				return RPS_ERROR_OUT_OF_MEMORY;
			}
		}

		return RPS_OK;
	}

	void RenderGraph::ExecuteRpsPass(const RpsCmdCallbackContext* context)
	{
		if (context == nullptr)
		{
			return;
		}

		auto* commandContext = static_cast<rhi::CommandContext*>(context->pUserRecordContext);
		auto* renderGraph = static_cast<RenderGraph*>(context->pCmdCallbackContext);
		if ((renderGraph == nullptr) || (commandContext == nullptr))
		{
			return;
		}

		const uint32_t passIndex = context->userTag;
		if (passIndex >= renderGraph->_rpsPasses.size())
		{
			return;
		}

		renderGraph->_rpsPasses[passIndex].execute(*commandContext);
	}

	RenderGraph::RenderGraph()
	{
	}

	RenderGraph::~RenderGraph()
	{
		DestroyRpsRuntimeState(_rpsRuntimeState);
		_rpsRuntimeState = nullptr;
	}

	RenderGraphHandle<RenderGraphTexture> RenderGraph::Import(const char* name, TRefCountPtr<rhi::Texture>& texture)
	{
		// 仮想リソースを作成し、リソースノードに追加する。
		ImportedResource<RenderGraphTexture>* virtualResource{ _allocator.new_object<ImportedResource<RenderGraphTexture>>(name, texture->GetDesc()) };
		_isRpsGraphDirty = true;
		return RenderGraphHandle<RenderGraphTexture>(AddResource(virtualResource));
	}

	void RenderGraph::Compile()
	{
		if (!_isRpsGraphDirty)
		{
			return;
		}

		if (_rpsRuntimeState == nullptr)
		{
			return;
		}

		RpsRenderGraphUpdateInfo updateInfo{};
		updateInfo.frameIndex = _rpsFrameIndex;
		updateInfo.gpuCompletedFrameIndex = (_rpsFrameIndex > 0) ? (_rpsFrameIndex - 1) : RPS_GPU_COMPLETED_FRAME_INDEX_NONE;
		updateInfo.scheduleFlags = RPS_SCHEDULE_DISABLE_DEAD_CODE_ELIMINATION_BIT;
		updateInfo.diagnosticFlags = RPS_DIAGNOSTIC_ENABLE_RUNTIME_DEBUG_NAMES;
		updateInfo.numArgs = 0;
		updateInfo.ppArgs = nullptr;
		updateInfo.ppArgResources = nullptr;
		updateInfo.pfnBuildCallback = &RenderGraph::BuildRpsRenderGraph;
		updateInfo.pRandomNumberGenerator = nullptr;

		gRpsBuildRenderGraph = this;
		const RpsResult updateResult = rpsRenderGraphUpdate(_rpsRuntimeState->renderGraph, &updateInfo);
		gRpsBuildRenderGraph = nullptr;
		_isRpsGraphDirty = (updateResult != RPS_OK);
	}

	void RenderGraph::Execute(rhi::CommandContext& commandContext)
	{
		if (_rpsRuntimeState == nullptr)
		{
			_rpsRuntimeState = CreateRpsRuntimeState(*this, commandContext);
			if (_rpsRuntimeState == nullptr)
			{
				return;
			}
		}

		Compile();
		if ((_rpsRuntimeState == nullptr) || _isRpsGraphDirty)
		{
			return;
		}

		RpsRenderGraphBatchLayout batchLayout{};
		if (rpsRenderGraphGetBatchLayout(_rpsRuntimeState->renderGraph, &batchLayout) != RPS_OK)
		{
			return;
		}

		const RpsRuntimeCommandBuffer commandBufferHandle = commandContext.GetRpsRuntimeCommandBuffer();
		if (commandBufferHandle.ptr == nullptr)
		{
			return;
		}

		for (uint32_t batchIndex = 0; batchIndex < batchLayout.numCmdBatches; ++batchIndex)
		{
			const RpsCommandBatch& batch = batchLayout.pCmdBatches[batchIndex];
			if (batch.queueIndex != 0)
			{
				return;
			}

			const RpsRenderGraphRecordCommandInfo recordInfo
			{
				.hCmdBuffer = commandBufferHandle,
				.pUserContext = &commandContext,
				.frameIndex = _rpsFrameIndex,
				.cmdBeginIndex = batch.cmdBegin,
				.numCmds = batch.numCmds,
				.flags = RPS_RECORD_COMMAND_FLAG_NONE
			};

			if (rpsRenderGraphRecordCommands(_rpsRuntimeState->renderGraph, &recordInfo) != RPS_OK)
			{
				return;
			}
		}

		++_rpsFrameIndex;
	}

	RenderGraphHandleBase RenderGraph::AddResource(VirtualResource* resource)
	{
		// 常に配列は増加なので、sizeがそのままインデックスになる。
		RenderGraphHandleBase handle{ static_cast<RenderGraphHandleBase::Index>(_resourceSlots.size()) };
		ResourceSlot& slot{ _resourceSlots.emplace_back() };
		slot.resourceIndex = static_cast<ResourceSlot::Index>(_resources.size());
		_resources.push_back(resource);
		return handle;
	}

	void RenderGraph::RegisterRead(uint32_t passIndex, RenderGraphHandleBase resourceHandle)
	{
		if (passIndex >= static_cast<uint32_t>(_rpsPasses.size()))
		{
			return;
		}

		_rpsPasses[passIndex].readResources.push_back(resourceHandle);
		_isRpsGraphDirty = true;
	}

	void RenderGraph::RegisterWrite(uint32_t passIndex, RenderGraphHandleBase resourceHandle)
	{
		if (passIndex >= static_cast<uint32_t>(_rpsPasses.size()))
		{
			return;
		}

		_rpsPasses[passIndex].writeResources.push_back(resourceHandle);
		_isRpsGraphDirty = true;
	}
}
