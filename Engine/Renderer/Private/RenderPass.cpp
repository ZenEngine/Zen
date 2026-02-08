#include "ZnRenderer/RenderGraph/RenderPass.h"
#include "ZnRenderer/RenderGraph/RenderGraph.h"

namespace Zen
{
    void RenderPass::AddResourceRead(ResourceHandle resource, ResourceAccessFlags access, nvrhi::ResourceStates state)
    {
        ResourceUsage usage;
        usage.resource = resource;
        usage.access = access;
        usage.state = state;
        _resourceReads.push_back(usage);
    }

    void RenderPass::AddResourceWrite(ResourceHandle resource, ResourceAccessFlags access, nvrhi::ResourceStates state)
    {
        ResourceUsage usage;
        usage.resource = resource;
        usage.access = access;
        usage.state = state;
        _resourceWrites.push_back(usage);
    }

    nvrhi::ITexture* RenderPassContext::GetTexture(ResourceHandle handle) const
    {
        // This will be populated by RenderGraph during execution
        // For now, return nullptr - implementation in RenderGraph.cpp
        return nullptr;
    }

    nvrhi::IBuffer* RenderPassContext::GetBuffer(ResourceHandle handle) const
    {
        // This will be populated by RenderGraph during execution
        // For now, return nullptr - implementation in RenderGraph.cpp
        return nullptr;
    }

} // namespace Zen
