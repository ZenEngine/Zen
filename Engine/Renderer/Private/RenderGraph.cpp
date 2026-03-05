#include "ZnRenderer/RenderGraph/RenderGraph.h"
#include "ZnRenderer/RenderGraph/RenderGraphVisualizer.h"
#include <algorithm>
#include <cassert>

namespace Zen
{
    RenderGraph::RenderGraph(nvrhi::IDevice* device)
        : _device(device)
    {
        assert(device != nullptr);
    }

    RenderGraph::~RenderGraph()
    {
        Clear();
    }

    void RenderGraph::Clear()
    {
        _resources.clear();
        _resourceNameMap.clear();
        _passes.clear();
        _executionOrder.clear();
        _compiled = false;
    }

    TextureHandle RenderGraph::CreateTransientTexture(const std::string& name, const RenderGraphTextureDesc& desc)
    {
        RenderGraphResourceDesc resourceDesc = RenderGraphResourceDesc::Texture(desc);
        ResourceHandle untypedHandle = RegisterResource(name, resourceDesc, ResourceLifetime::Transient);
        return TextureHandle(untypedHandle.index);
    }

    BufferHandle RenderGraph::CreateTransientBuffer(const std::string& name, const RenderGraphBufferDesc& desc)
    {
        RenderGraphResourceDesc resourceDesc = RenderGraphResourceDesc::Buffer(desc);
        ResourceHandle untypedHandle = RegisterResource(name, resourceDesc, ResourceLifetime::Transient);
        return BufferHandle(untypedHandle.index);
    }

    TextureHandle RenderGraph::ImportTexture(const std::string& name, nvrhi::ITexture* texture)
    {
        if (!texture)
            return TextureHandle();

        const nvrhi::TextureDesc& nvrhiDesc = texture->getDesc();
        RenderGraphTextureDesc desc = RenderGraphTextureDesc::FromNVRHI(nvrhiDesc);
        
        ResourceHandle untypedHandle = RegisterResource(name, RenderGraphResourceDesc::Texture(desc), ResourceLifetime::Imported);
        
        RenderGraphResource* resource = GetResource(untypedHandle);
        if (resource)
        {
            resource->importedTexture = texture;
        }
        
        return TextureHandle(untypedHandle.index);
    }

    BufferHandle RenderGraph::ImportBuffer(const std::string& name, nvrhi::IBuffer* buffer)
    {
        if (!buffer)
            return BufferHandle();

        const nvrhi::BufferDesc& nvrhiDesc = buffer->getDesc();
        RenderGraphBufferDesc desc = RenderGraphBufferDesc::FromNVRHI(nvrhiDesc);
        
        ResourceHandle untypedHandle = RegisterResource(name, RenderGraphResourceDesc::Buffer(desc), ResourceLifetime::Imported);
        
        RenderGraphResource* resource = GetResource(untypedHandle);
        if (resource)
        {
            resource->importedBuffer = buffer;
        }
        
        return BufferHandle(untypedHandle.index);
    }

    void RenderGraph::ExportTexture(TextureHandle handle, nvrhi::ITexture** outTexture)
    {
        RenderGraphResource* resource = GetResource(ResourceHandle(handle));
        if (resource && outTexture)
        {
            resource->lifetime = ResourceLifetime::Exported;
            *outTexture = resource->nvrhiTexture;
        }
    }

    void RenderGraph::ExportBuffer(BufferHandle handle, nvrhi::IBuffer** outBuffer)
    {
        RenderGraphResource* resource = GetResource(ResourceHandle(handle));
        if (resource && outBuffer)
        {
            resource->lifetime = ResourceLifetime::Exported;
            *outBuffer = resource->nvrhiBuffer;
        }
    }

    PassHandle RenderGraph::RegisterPass(std::unique_ptr<RenderPass> pass)
    {
        PassHandle handle;
        handle.index = static_cast<uint32_t>(_passes.size());
        
        pass->SetHandle(handle);
        _passes.push_back(std::move(pass));
        
        return handle;
    }

    ResourceHandle RenderGraph::RegisterResource(const std::string& name, const RenderGraphResourceDesc& desc, ResourceLifetime lifetime)
    {
        // Check if resource already exists
        auto it = _resourceNameMap.find(name);
        if (it != _resourceNameMap.end())
        {
            return it->second;
        }

        // Create new resource
        auto resource = std::make_unique<RenderGraphResource>();
        resource->name = name;
        resource->desc = desc;
        resource->lifetime = lifetime;
        
        ResourceHandle handle;
        handle.index = static_cast<uint32_t>(_resources.size());
        resource->handle = handle;
        
        _resources.push_back(std::move(resource));
        _resourceNameMap[name] = handle;
        
        return handle;
    }

    RenderGraphResource* RenderGraph::GetResource(ResourceHandle handle)
    {
        if (!handle.IsValid() || handle.index >= _resources.size())
            return nullptr;
        
        return _resources[handle.index].get();
    }

    const RenderGraphResource* RenderGraph::GetResource(ResourceHandle handle) const
    {
        if (!handle.IsValid() || handle.index >= _resources.size())
            return nullptr;
        
        return _resources[handle.index].get();
    }

    RenderPass* RenderGraph::GetPass(PassHandle handle)
    {
        if (!handle.IsValid() || handle.index >= _passes.size())
            return nullptr;
        
        return _passes[handle.index].get();
    }

    const RenderPass* RenderGraph::GetPass(PassHandle handle) const
    {
        if (!handle.IsValid() || handle.index >= _passes.size())
            return nullptr;
        
        return _passes[handle.index].get();
    }

    bool RenderGraph::Compile()
    {
        if (_passes.empty())
            return false;

        // Step 1: Analyze dependencies between passes
        AnalyzeDependencies();

        // Step 2: Cull unused passes (passes that don't contribute to exported resources)
        CullUnusedPasses();

        // Step 3: Determine resource lifetimes
        DetermineResourceLifetimes();

        // Step 4: Build execution order
        BuildExecutionOrder();

        // Step 5: Allocate physical resources
        AllocateResources();

        _compiled = true;
        return true;
    }

    void RenderGraph::AnalyzeDependencies()
    {
        // Reset resource usage tracking
        for (auto& resource : _resources)
        {
            resource->firstUsedPass = UINT32_MAX;
            resource->lastUsedPass = 0;
            resource->refCount = 0;
        }

        // Track which passes use which resources
        for (uint32_t passIdx = 0; passIdx < _passes.size(); ++passIdx)
        {
            const RenderPass* pass = _passes[passIdx].get();

            // Process reads
            for (const ResourceUsage& read : pass->GetResourceReads())
            {
                RenderGraphResource* resource = GetResource(read.resource);
                if (resource)
                {
                    resource->firstUsedPass = std::min(resource->firstUsedPass, passIdx);
                    resource->lastUsedPass = std::max(resource->lastUsedPass, passIdx);
                    resource->refCount++;
                }
            }

            // Process writes
            for (const ResourceUsage& write : pass->GetResourceWrites())
            {
                RenderGraphResource* resource = GetResource(write.resource);
                if (resource)
                {
                    resource->firstUsedPass = std::min(resource->firstUsedPass, passIdx);
                    resource->lastUsedPass = std::max(resource->lastUsedPass, passIdx);
                    resource->refCount++;
                }
            }
        }
    }

    void RenderGraph::CullUnusedPasses()
    {
        // Mark passes that are actually needed
        std::vector<bool> passNeeded(_passes.size(), false);
        
        // Step 1: Mark all passes that write to exported resources as needed
        for (uint32_t passIdx = 0; passIdx < _passes.size(); ++passIdx)
        {
            const RenderPass* pass = _passes[passIdx].get();
            
            for (const ResourceUsage& write : pass->GetResourceWrites())
            {
                const RenderGraphResource* resource = GetResource(write.resource);
                if (resource && resource->lifetime == ResourceLifetime::Exported)
                {
                    passNeeded[passIdx] = true;
                    break;
                }
            }
        }
        
        // Step 2: Recursively mark passes that contribute to needed passes
        bool changed = true;
        while (changed)
        {
            changed = false;
            
            for (uint32_t passIdx = 0; passIdx < _passes.size(); ++passIdx)
            {
                if (!passNeeded[passIdx])
                    continue;
                
                const RenderPass* pass = _passes[passIdx].get();
                
                // For each resource this pass reads, mark the pass that writes it as needed
                for (const ResourceUsage& read : pass->GetResourceReads())
                {
                    const RenderGraphResource* resource = GetResource(read.resource);
                    if (!resource)
                        continue;
                    
                    // Find the pass that writes to this resource
                    for (uint32_t writerIdx = 0; writerIdx < _passes.size(); ++writerIdx)
                    {
                        if (writerIdx == passIdx)
                            continue;
                        
                        const RenderPass* writerPass = _passes[writerIdx].get();
                        for (const ResourceUsage& write : writerPass->GetResourceWrites())
                        {
                            if (write.resource.index == read.resource.index)
                            {
                                if (!passNeeded[writerIdx])
                                {
                                    passNeeded[writerIdx] = true;
                                    changed = true;
                                }
                            }
                        }
                    }
                }
            }
        }
        
        // Step 3: Remove unneeded passes
        std::vector<std::unique_ptr<RenderPass>> neededPasses;
        for (uint32_t i = 0; i < _passes.size(); ++i)
        {
            if (passNeeded[i])
            {
                neededPasses.push_back(std::move(_passes[i]));
            }
        }
        
        _passes = std::move(neededPasses);
        
        // Update pass handles
        for (uint32_t i = 0; i < _passes.size(); ++i)
        {
            PassHandle handle;
            handle.index = i;
            _passes[i]->SetHandle(handle);
        }
    }

    void RenderGraph::DetermineResourceLifetimes()
    {
        // Resource lifetimes are already set during registration
        // Here we optimize by detecting aliasing opportunities
        
        // Build a list of transient resources and their lifetimes
        struct ResourceLifetimeInfo
        {
            uint32_t resourceIndex;
            uint32_t firstPass;
            uint32_t lastPass;
            uint64_t sizeInBytes;
        };
        
        std::vector<ResourceLifetimeInfo> transientResources;
        
        for (uint32_t i = 0; i < _resources.size(); ++i)
        {
            RenderGraphResource* resource = _resources[i].get();
            
            if (resource->lifetime != ResourceLifetime::Transient)
                continue;
            
            if (resource->firstUsedPass == UINT32_MAX)
                continue;  // Unused resource
            
            ResourceLifetimeInfo info;
            info.resourceIndex = i;
            info.firstPass = resource->firstUsedPass;
            info.lastPass = resource->lastUsedPass;
            
            // Calculate size for aliasing
            if (resource->desc.type == ResourceType::Texture)
            {
                const auto& texDesc = resource->desc.texture;
                // Rough estimation of texture size
                uint32_t bytesPerPixel = 4;  // Simplified
                info.sizeInBytes = static_cast<uint64_t>(texDesc.width) * texDesc.height * 
                                   texDesc.depth * texDesc.arraySize * texDesc.mipLevels * bytesPerPixel;
            }
            else
            {
                info.sizeInBytes = resource->desc.buffer.byteSize;
            }
            
            transientResources.push_back(info);
        }
        
        // Sort by size (largest first) for better aliasing opportunities
        std::sort(transientResources.begin(), transientResources.end(),
            [](const ResourceLifetimeInfo& a, const ResourceLifetimeInfo& b) {
                return a.sizeInBytes > b.sizeInBytes;
            });
        
        // Simple aliasing: resources with non-overlapping lifetimes can share memory
        // This is a basic implementation - commercial engines use more sophisticated algorithms
        for (size_t i = 0; i < transientResources.size(); ++i)
        {
            const auto& res1 = transientResources[i];
            
            for (size_t j = i + 1; j < transientResources.size(); ++j)
            {
                const auto& res2 = transientResources[j];
                
                // Check if lifetimes don't overlap
                bool noOverlap = (res1.lastPass < res2.firstPass) || (res2.lastPass < res1.firstPass);
                
                if (noOverlap && res2.sizeInBytes <= res1.sizeInBytes)
                {
                    // res2 could alias with res1's memory
                    // In a full implementation, we would track this and reuse memory
                    // For now, just mark it for potential optimization
                }
            }
        }
    }

    void RenderGraph::BuildExecutionOrder()
    {
        // Build dependency graph using topological sort
        _executionOrder.clear();
        
        if (_passes.empty())
            return;
        
        // Build adjacency list for the dependency graph
        std::vector<std::vector<uint32_t>> adjacencyList(_passes.size());
        std::vector<uint32_t> inDegree(_passes.size(), 0);
        
        // For each pass, find which passes must execute before it
        for (uint32_t passIdx = 0; passIdx < _passes.size(); ++passIdx)
        {
            const RenderPass* pass = _passes[passIdx].get();
            
            // For each resource this pass reads
            for (const ResourceUsage& read : pass->GetResourceReads())
            {
                // Find passes that write to this resource and must execute first
                for (uint32_t writerIdx = 0; writerIdx < _passes.size(); ++writerIdx)
                {
                    if (writerIdx == passIdx)
                        continue;
                    
                    const RenderPass* writerPass = _passes[writerIdx].get();
                    for (const ResourceUsage& write : writerPass->GetResourceWrites())
                    {
                        if (write.resource.index == read.resource.index)
                        {
                            // writerPass must execute before pass
                            adjacencyList[writerIdx].push_back(passIdx);
                            inDegree[passIdx]++;
                            break;
                        }
                    }
                }
            }
        }
        
        // Kahn's algorithm for topological sort
        std::vector<uint32_t> queue;
        
        // Start with passes that have no dependencies
        for (uint32_t i = 0; i < _passes.size(); ++i)
        {
            if (inDegree[i] == 0)
            {
                queue.push_back(i);
            }
        }
        
        while (!queue.empty())
        {
            uint32_t current = queue.back();
            queue.pop_back();
            
            PassHandle handle;
            handle.index = current;
            _executionOrder.push_back(handle);
            
            // Process neighbors
            for (uint32_t neighbor : adjacencyList[current])
            {
                inDegree[neighbor]--;
                if (inDegree[neighbor] == 0)
                {
                    queue.push_back(neighbor);
                }
            }
        }
        
        // If we didn't process all passes, there's a cycle (shouldn't happen with valid graph)
        if (_executionOrder.size() != _passes.size())
        {
            // Fallback to linear order
            _executionOrder.clear();
            for (uint32_t i = 0; i < _passes.size(); ++i)
            {
                PassHandle handle;
                handle.index = i;
                _executionOrder.push_back(handle);
            }
        }
    }

    void RenderGraph::AllocateResources()
    {
        for (auto& resource : _resources)
        {
            // Skip imported resources - they already have physical resources
            if (resource->lifetime == ResourceLifetime::Imported)
                continue;

            // Skip unused resources
            if (resource->refCount == 0)
                continue;

            // Allocate physical NVRHI resource
            if (resource->desc.type == ResourceType::Texture)
            {
                const RenderGraphTextureDesc& texDesc = resource->desc.texture;
                
                nvrhi::TextureDesc nvrhiDesc;
                nvrhiDesc.width = texDesc.width;
                nvrhiDesc.height = texDesc.height;
                nvrhiDesc.depth = texDesc.depth;
                nvrhiDesc.arraySize = texDesc.arraySize;
                nvrhiDesc.mipLevels = texDesc.mipLevels;
                nvrhiDesc.sampleCount = texDesc.sampleCount;
                nvrhiDesc.format = texDesc.format;
                nvrhiDesc.dimension = texDesc.dimension;
                nvrhiDesc.isRenderTarget = texDesc.isRenderTarget;
                nvrhiDesc.isUAV = texDesc.isUAV;
                nvrhiDesc.debugName = texDesc.debugName;
                
                // Set initial state
                nvrhiDesc.initialState = nvrhi::ResourceStates::Common;
                nvrhiDesc.keepInitialState = false;

                resource->nvrhiTexture = _device->createTexture(nvrhiDesc);
            }
            else if (resource->desc.type == ResourceType::Buffer)
            {
                const RenderGraphBufferDesc& bufDesc = resource->desc.buffer;
                
                nvrhi::BufferDesc nvrhiDesc;
                nvrhiDesc.byteSize = bufDesc.byteSize;
                nvrhiDesc.structStride = bufDesc.structStride;
                nvrhiDesc.format = bufDesc.format;
                nvrhiDesc.canHaveUAVs = bufDesc.canHaveUAVs;
                nvrhiDesc.canHaveRawViews = bufDesc.canHaveRawViews;
                nvrhiDesc.isVertexBuffer = bufDesc.isVertexBuffer;
                nvrhiDesc.isIndexBuffer = bufDesc.isIndexBuffer;
                nvrhiDesc.isConstantBuffer = bufDesc.isConstantBuffer;
                nvrhiDesc.isDrawIndirectArgs = bufDesc.isDrawIndirectArgs;
                nvrhiDesc.debugName = bufDesc.debugName;
                
                // Set initial state
                nvrhiDesc.initialState = nvrhi::ResourceStates::Common;
                nvrhiDesc.keepInitialState = false;

                resource->nvrhiBuffer = _device->createBuffer(nvrhiDesc);
            }
        }
    }

    void RenderGraph::Execute(nvrhi::ICommandList* commandList)
    {
        if (!_compiled)
        {
            if (!Compile())
                return;
        }

        if (!commandList)
            return;

        // Setup pass context
        _passContext.commandList = commandList;
        _passContext.device = _device;
        _passContext.renderGraph = this;

        // Execute passes in order
        for (PassHandle passHandle : _executionOrder)
        {
            RenderPass* pass = GetPass(passHandle);
            if (!pass)
                continue;

            // Transition resources before pass execution
            TransitionResources(commandList, passHandle);

            // Execute the pass
            pass->Execute(_passContext);
        }
    }

    void RenderGraph::TransitionResources(nvrhi::ICommandList* commandList, PassHandle passHandle)
    {
        RenderPass* pass = GetPass(passHandle);
        if (!pass)
            return;

        // Collect all resource state transitions needed for this pass
        // In a real implementation, we would track current states and only transition when needed
        
        // For now, we assume NVRHI handles state tracking automatically
        // NVRHI has built-in state tracking that can handle most transitions
    }

    std::string RenderGraph::ExportToDot() const
    {
        return RenderGraphVisualizer::ExportToDot(this);
    }

    bool RenderGraph::SaveVisualization(const std::string& filename) const
    {
        return RenderGraphVisualizer::SaveToDotFile(this, filename);
    }

} // namespace Zen
