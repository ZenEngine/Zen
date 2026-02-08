#include "ZnRenderer/RenderGraph/RenderGraph.h"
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

    ResourceHandle RenderGraph::CreateTransientTexture(const std::string& name, const RenderGraphTextureDesc& desc)
    {
        RenderGraphResourceDesc resourceDesc = RenderGraphResourceDesc::Texture(desc);
        return RegisterResource(name, resourceDesc, ResourceLifetime::Transient);
    }

    ResourceHandle RenderGraph::CreateTransientBuffer(const std::string& name, const RenderGraphBufferDesc& desc)
    {
        RenderGraphResourceDesc resourceDesc = RenderGraphResourceDesc::Buffer(desc);
        return RegisterResource(name, resourceDesc, ResourceLifetime::Transient);
    }

    ResourceHandle RenderGraph::ImportTexture(const std::string& name, nvrhi::ITexture* texture)
    {
        if (!texture)
            return ResourceHandle{};

        const nvrhi::TextureDesc& nvrhiDesc = texture->getDesc();
        RenderGraphTextureDesc desc = RenderGraphTextureDesc::FromNVRHI(nvrhiDesc);
        
        ResourceHandle handle = RegisterResource(name, RenderGraphResourceDesc::Texture(desc), ResourceLifetime::Imported);
        
        RenderGraphResource* resource = GetResource(handle);
        if (resource)
        {
            resource->importedTexture = texture;
        }
        
        return handle;
    }

    ResourceHandle RenderGraph::ImportBuffer(const std::string& name, nvrhi::IBuffer* buffer)
    {
        if (!buffer)
            return ResourceHandle{};

        const nvrhi::BufferDesc& nvrhiDesc = buffer->getDesc();
        RenderGraphBufferDesc desc = RenderGraphBufferDesc::FromNVRHI(nvrhiDesc);
        
        ResourceHandle handle = RegisterResource(name, RenderGraphResourceDesc::Buffer(desc), ResourceLifetime::Imported);
        
        RenderGraphResource* resource = GetResource(handle);
        if (resource)
        {
            resource->importedBuffer = buffer;
        }
        
        return handle;
    }

    void RenderGraph::ExportTexture(ResourceHandle handle, nvrhi::ITexture** outTexture)
    {
        RenderGraphResource* resource = GetResource(handle);
        if (resource && outTexture)
        {
            resource->lifetime = ResourceLifetime::Exported;
            *outTexture = resource->nvrhiTexture;
        }
    }

    void RenderGraph::ExportBuffer(ResourceHandle handle, nvrhi::IBuffer** outBuffer)
    {
        RenderGraphResource* resource = GetResource(handle);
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
        // For now, we keep all passes. In a more advanced implementation,
        // we would build a dependency graph and remove passes that don't
        // contribute to any exported resources.
        
        // Mark all resources that are exported or imported as "used"
        // Then recursively mark all passes that write to those resources
        // Finally, remove any passes that aren't marked
        
        // Simple implementation: keep all passes
    }

    void RenderGraph::DetermineResourceLifetimes()
    {
        // Resource lifetimes are already set during registration
        // Here we could optimize by detecting aliasing opportunities
    }

    void RenderGraph::BuildExecutionOrder()
    {
        // Simple linear execution order based on pass registration order
        // In a more advanced implementation, we would perform topological sort
        // based on resource dependencies
        
        _executionOrder.clear();
        _executionOrder.reserve(_passes.size());
        
        for (uint32_t i = 0; i < _passes.size(); ++i)
        {
            PassHandle handle;
            handle.index = i;
            _executionOrder.push_back(handle);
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

} // namespace Zen
