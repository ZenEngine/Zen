#pragma once

#include "RenderGraphTypes.h"
#include "RenderGraphResource.h"
#include "RenderGraphQueue.h"
#include <nvrhi/nvrhi.h>
#include <string>
#include <vector>
#include <functional>

namespace Zen
{
    // Forward declaration
    class RenderGraph;

    // Resource usage information in a pass
    struct ResourceUsage
    {
        ResourceHandle resource;
        ResourceAccessFlags access = ResourceAccessFlags::None;
        nvrhi::ResourceStates state = nvrhi::ResourceStates::Common;
    };

    // Pass execution context
    struct RenderPassContext
    {
        nvrhi::ICommandList* commandList = nullptr;
        nvrhi::IDevice* device = nullptr;
        RenderGraph* renderGraph = nullptr;
        
        // Get physical NVRHI resource
        nvrhi::ITexture* GetTexture(ResourceHandle handle) const;
        nvrhi::IBuffer* GetBuffer(ResourceHandle handle) const;
    };

    // Base class for all render passes
    class RenderPass
    {
    public:
        RenderPass(const std::string& name) : _name(name), _queueType(QueueType::Graphics) {}
        virtual ~RenderPass() = default;

        // Pass name for debugging
        const std::string& GetName() const { return _name; }
        PassHandle GetHandle() const { return _handle; }

        // Queue type
        QueueType GetQueueType() const { return _queueType; }
        void SetQueueType(QueueType type) { _queueType = type; }

        // Resource access
        const std::vector<ResourceUsage>& GetResourceReads() const { return _resourceReads; }
        const std::vector<ResourceUsage>& GetResourceWrites() const { return _resourceWrites; }

        // Execute the pass
        virtual void Execute(const RenderPassContext& context) = 0;

    protected:
        friend class RenderGraphBuilder;
        friend class RenderGraph;

        void SetHandle(PassHandle handle) { _handle = handle; }
        void AddResourceRead(ResourceHandle resource, ResourceAccessFlags access, nvrhi::ResourceStates state);
        void AddResourceWrite(ResourceHandle resource, ResourceAccessFlags access, nvrhi::ResourceStates state);

    private:
        std::string _name;
        PassHandle _handle;
        QueueType _queueType;
        std::vector<ResourceUsage> _resourceReads;
        std::vector<ResourceUsage> _resourceWrites;
    };

    // Lambda-based pass for simple cases
    class LambdaPass : public RenderPass
    {
    public:
        using ExecuteFunc = std::function<void(const RenderPassContext&)>;

        LambdaPass(const std::string& name, ExecuteFunc func)
            : RenderPass(name), _executeFunc(std::move(func))
        {
        }

        void Execute(const RenderPassContext& context) override
        {
            if (_executeFunc)
            {
                _executeFunc(context);
            }
        }

    private:
        ExecuteFunc _executeFunc;
    };

} // namespace Zen
