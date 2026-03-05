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
        if (!renderGraph || !handle.IsValid())
            return nullptr;
        
        RenderGraphResource* resource = renderGraph->GetResource(handle);
        if (!resource)
            return nullptr;
        
        // Return imported texture if available
        if (resource->importedTexture)
            return resource->importedTexture;
        
        // Return allocated NVRHI texture
        return resource->nvrhiTexture;
    }

    nvrhi::IBuffer* RenderPassContext::GetBuffer(ResourceHandle handle) const
    {
        if (!renderGraph || !handle.IsValid())
            return nullptr;
        
        RenderGraphResource* resource = renderGraph->GetResource(handle);
        if (!resource)
            return nullptr;
        
        // Return imported buffer if available
        if (resource->importedBuffer)
            return resource->importedBuffer;
        
        // Return allocated NVRHI buffer
        return resource->nvrhiBuffer;
    }

} // namespace Zen
