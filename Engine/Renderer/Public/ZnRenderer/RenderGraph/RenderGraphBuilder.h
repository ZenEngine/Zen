#pragma once

#include "RenderGraphTypes.h"
#include "RenderGraphResource.h"
#include "RenderPass.h"
#include <memory>
#include <string>

namespace Zen
{
    class RenderGraph;

    // Builder class for constructing render graphs (fluent API)
    class RenderGraphBuilder
    {
    public:
        RenderGraphBuilder() = delete;
        ~RenderGraphBuilder() = default;

        // ========== Resource Creation ==========

        // Create a transient texture resource
        ResourceHandle CreateTexture(const std::string& name, const RenderGraphTextureDesc& desc);
        
        // Create a transient buffer resource
        ResourceHandle CreateBuffer(const std::string& name, const RenderGraphBufferDesc& desc);

        // Import an external texture
        ResourceHandle ImportTexture(const std::string& name, nvrhi::ITexture* texture);
        
        // Import an external buffer
        ResourceHandle ImportBuffer(const std::string& name, nvrhi::IBuffer* buffer);

        // ========== Resource Access Declaration ==========

        // Read from a resource
        void ReadTexture(ResourceHandle handle, ResourceAccessFlags access = ResourceAccessFlags::ShaderResource);
        void ReadBuffer(ResourceHandle handle, ResourceAccessFlags access = ResourceAccessFlags::ShaderResource);
        
        // Write to a resource
        void WriteTexture(ResourceHandle handle, ResourceAccessFlags access = ResourceAccessFlags::RenderTarget);
        void WriteBuffer(ResourceHandle handle, ResourceAccessFlags access = ResourceAccessFlags::UnorderedAccess);

        // Read-write access
        void ReadWriteTexture(ResourceHandle handle);
        void ReadWriteBuffer(ResourceHandle handle);

        // ========== Pass Management ==========

        // Add a custom render pass
        template<typename PassType, typename... Args>
        PassHandle AddPass(const std::string& name, Args&&... args)
        {
            auto pass = std::make_unique<PassType>(name, std::forward<Args>(args)...);
            return AddPassInternal(std::move(pass));
        }

        // Add a lambda-based pass
        PassHandle AddLambdaPass(const std::string& name, LambdaPass::ExecuteFunc func);

        // Get current pass being built
        RenderPass* GetCurrentPass() { return _currentPass; }

    private:
        friend class RenderGraph;

        RenderGraphBuilder(RenderGraph* graph, RenderPass* pass);

        PassHandle AddPassInternal(std::unique_ptr<RenderPass> pass);
        
        nvrhi::ResourceStates DetermineResourceState(ResourceAccessFlags access, ResourceType type) const;

        RenderGraph* _graph;
        RenderPass* _currentPass;
    };

} // namespace Zen
