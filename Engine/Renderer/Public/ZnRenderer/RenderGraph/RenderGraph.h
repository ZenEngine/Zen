#pragma once

#include "RenderGraphTypes.h"
#include "RenderGraphResource.h"
#include "RenderPass.h"
#include "RenderGraphBuilder.h"
#include <nvrhi/nvrhi.h>
#include <memory>
#include <vector>
#include <unordered_map>
#include <string>

namespace Zen
{
    // Main RenderGraph class - manages graph construction, compilation and execution
    class RenderGraph
    {
    public:
        RenderGraph(nvrhi::IDevice* device);
        ~RenderGraph();

        // ========== Graph Construction ==========

        // Add a pass to the graph with a setup function
        template<typename SetupFunc>
        void AddPass(const std::string& name, SetupFunc setupFunc)
        {
            auto pass = std::make_unique<LambdaPass>(name, nullptr);
            PassHandle handle = RegisterPass(std::move(pass));
            
            RenderPass* passPtr = GetPass(handle);
            RenderGraphBuilder builder(this, passPtr);
            
            // Call user setup function with builder
            setupFunc(builder);
        }

        // Add a custom pass type
        template<typename PassType, typename SetupFunc, typename... Args>
        void AddPass(const std::string& name, SetupFunc setupFunc, Args&&... args)
        {
            auto pass = std::make_unique<PassType>(name, std::forward<Args>(args)...);
            PassHandle handle = RegisterPass(std::move(pass));
            
            RenderPass* passPtr = GetPass(handle);
            RenderGraphBuilder builder(this, passPtr);
            
            setupFunc(builder);
        }

        // ========== Graph Compilation and Execution ==========

        // Compile the graph (analyze dependencies, cull unused passes, allocate resources)
        bool Compile();

        // Execute the compiled graph
        void Execute(nvrhi::ICommandList* commandList);

        // Clear the graph for next frame
        void Clear();

        // ========== Resource Management ==========

        // Create a transient resource
        TextureHandle CreateTransientTexture(const std::string& name, const RenderGraphTextureDesc& desc);
        BufferHandle CreateTransientBuffer(const std::string& name, const RenderGraphBufferDesc& desc);

        // Import external resources
        TextureHandle ImportTexture(const std::string& name, nvrhi::ITexture* texture);
        BufferHandle ImportBuffer(const std::string& name, nvrhi::IBuffer* buffer);

        // Export a resource for use outside the graph
        void ExportTexture(TextureHandle handle, nvrhi::ITexture** outTexture);
        void ExportBuffer(BufferHandle handle, nvrhi::IBuffer** outBuffer);

        // ========== Debug and Visualization ==========

        // Export graph structure to GraphViz DOT format
        std::string ExportToDot() const;
        
        // Save graph visualization to file
        bool SaveVisualization(const std::string& filename) const;

        RenderGraphResource* GetResource(ResourceHandle handle);
        const RenderGraphResource* GetResource(ResourceHandle handle) const;
        
        RenderPass* GetPass(PassHandle handle);
        const RenderPass* GetPass(PassHandle handle) const;

        nvrhi::IDevice* GetDevice() const { return _device; }

    private:
        friend class RenderGraphBuilder;
        friend class RenderGraphVisualizer;

        // Pass registration
        PassHandle RegisterPass(std::unique_ptr<RenderPass> pass);

        // Resource registration
        ResourceHandle RegisterResource(const std::string& name, const RenderGraphResourceDesc& desc, ResourceLifetime lifetime);

        // Compilation steps
        void AnalyzeDependencies();
        void CullUnusedPasses();
        void DetermineResourceLifetimes();
        void AllocateResources();
        void BuildExecutionOrder();

        // Execution helpers
        void TransitionResources(nvrhi::ICommandList* commandList, PassHandle pass);

    private:
        nvrhi::IDevice* _device;
        
        // Resources
        std::vector<std::unique_ptr<RenderGraphResource>> _resources;
        std::unordered_map<std::string, ResourceHandle> _resourceNameMap;
        
        // Passes
        std::vector<std::unique_ptr<RenderPass>> _passes;
        std::vector<PassHandle> _executionOrder;
        
        // Compilation state
        bool _compiled = false;
        
        // Pass context (reused for all passes during execution)
        RenderPassContext _passContext;
    };

} // namespace Zen
