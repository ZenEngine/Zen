#include "ZnRenderer/RenderGraph/RenderGraphBuilder.h"
#include "ZnRenderer/RenderGraph/RenderGraph.h"
#include "ZnRenderer/RenderGraph/RenderGraphQueue.h"

namespace Zen
{
    RenderGraphBuilder::RenderGraphBuilder(RenderGraph* graph, RenderPass* pass)
        : _graph(graph)
        , _currentPass(pass)
    {
    }

    TextureHandle RenderGraphBuilder::CreateTexture(const std::string& name, const RenderGraphTextureDesc& desc)
    {
        return _graph->CreateTransientTexture(name, desc);
    }

    BufferHandle RenderGraphBuilder::CreateBuffer(const std::string& name, const RenderGraphBufferDesc& desc)
    {
        return _graph->CreateTransientBuffer(name, desc);
    }

    TextureHandle RenderGraphBuilder::ImportTexture(const std::string& name, nvrhi::ITexture* texture)
    {
        return _graph->ImportTexture(name, texture);
    }

    BufferHandle RenderGraphBuilder::ImportBuffer(const std::string& name, nvrhi::IBuffer* buffer)
    {
        return _graph->ImportBuffer(name, buffer);
    }

    void RenderGraphBuilder::ReadTexture(TextureHandle handle, ResourceAccessFlags access)
    {
        if (!handle.IsValid() || !_currentPass)
            return;

        nvrhi::ResourceStates state = DetermineResourceState(access, ResourceType::Texture);
        _currentPass->AddResourceRead(handle, access, state);
    }

    void RenderGraphBuilder::ReadBuffer(BufferHandle handle, ResourceAccessFlags access)
    {
        if (!handle.IsValid() || !_currentPass)
            return;

        nvrhi::ResourceStates state = DetermineResourceState(access, ResourceType::Buffer);
        _currentPass->AddResourceRead(handle, access, state);
    }

    void RenderGraphBuilder::WriteTexture(TextureHandle handle, ResourceAccessFlags access)
    {
        if (!handle.IsValid() || !_currentPass)
            return;

        nvrhi::ResourceStates state = DetermineResourceState(access, ResourceType::Texture);
        _currentPass->AddResourceWrite(handle, access, state);
    }

    void RenderGraphBuilder::WriteBuffer(BufferHandle handle, ResourceAccessFlags access)
    {
        if (!handle.IsValid() || !_currentPass)
            return;

        nvrhi::ResourceStates state = DetermineResourceState(access, ResourceType::Buffer);
        _currentPass->AddResourceWrite(handle, access, state);
    }

    void RenderGraphBuilder::ReadWriteTexture(TextureHandle handle)
    {
        ReadTexture(handle, ResourceAccessFlags::ShaderResource);
        WriteTexture(handle, ResourceAccessFlags::UnorderedAccess);
    }

    void RenderGraphBuilder::ReadWriteBuffer(BufferHandle handle)
    {
        ReadBuffer(handle, ResourceAccessFlags::ShaderResource);
        WriteBuffer(handle, ResourceAccessFlags::UnorderedAccess);
    }

    PassHandle RenderGraphBuilder::AddLambdaPass(const std::string& name, LambdaPass::ExecuteFunc func)
    {
        auto pass = std::make_unique<LambdaPass>(name, std::move(func));
        return AddPassInternal(std::move(pass));
    }

    PassHandle RenderGraphBuilder::AddPassInternal(std::unique_ptr<RenderPass> pass)
    {
        return _graph->RegisterPass(std::move(pass));
    }

    void RenderGraphBuilder::SetQueueType(QueueType type)
    {
        if (_currentPass)
        {
            _currentPass->SetQueueType(type);
        }
    }

    void RenderGraphBuilder::SetAsyncCompute(AsyncComputeFlags flags)
    {
        if (_currentPass)
        {
            // For now, just set the queue type to Compute
            // In a full implementation, we would track the flags and use them
            // during graph compilation to decide queue assignment
            _currentPass->SetQueueType(QueueType::Compute);
        }
    }

    nvrhi::ResourceStates RenderGraphBuilder::DetermineResourceState(ResourceAccessFlags access, ResourceType type) const
    {
        using nvrhi::ResourceStates;

        // Determine the appropriate NVRHI resource state based on access flags
        if (static_cast<uint32_t>(access & ResourceAccessFlags::RenderTarget))
            return ResourceStates::RenderTarget;
        
        if (static_cast<uint32_t>(access & ResourceAccessFlags::DepthStencil))
            return ResourceStates::DepthWrite;
        
        if (static_cast<uint32_t>(access & ResourceAccessFlags::UnorderedAccess))
            return ResourceStates::UnorderedAccess;
        
        if (static_cast<uint32_t>(access & ResourceAccessFlags::Write))
            return ResourceStates::CopyDest;
        
        if (static_cast<uint32_t>(access & ResourceAccessFlags::ShaderResource))
            return ResourceStates::ShaderResource;

        return ResourceStates::Common;
    }

} // namespace Zen
