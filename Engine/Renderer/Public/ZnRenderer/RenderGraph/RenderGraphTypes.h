#pragma once

#include <cstdint>
#include <string>

namespace Zen
{
    // Forward declarations
    class RenderGraph;
    class RenderGraphBuilder;
    class RenderPass;
    struct RenderGraphResource;

    // Resource type enumeration
    enum class ResourceType : uint8_t
    {
        Texture,
        Buffer
    };

    // Resource access flags
    enum class ResourceAccessFlags : uint32_t
    {
        None            = 0,
        Read            = 1 << 0,
        Write           = 1 << 1,
        ReadWrite       = Read | Write,
        RenderTarget    = 1 << 2,
        DepthStencil    = 1 << 3,
        ShaderResource  = 1 << 4,
        UnorderedAccess = 1 << 5,
    };

    inline ResourceAccessFlags operator|(ResourceAccessFlags a, ResourceAccessFlags b)
    {
        return static_cast<ResourceAccessFlags>(
            static_cast<uint32_t>(a) | static_cast<uint32_t>(b)
        );
    }

    inline ResourceAccessFlags operator&(ResourceAccessFlags a, ResourceAccessFlags b)
    {
        return static_cast<ResourceAccessFlags>(
            static_cast<uint32_t>(a) & static_cast<uint32_t>(b)
        );
    }

    inline bool operator!(ResourceAccessFlags a)
    {
        return static_cast<uint32_t>(a) == 0;
    }

    // Forward declare resource descriptor types
    struct RenderGraphTextureDesc;
    struct RenderGraphBufferDesc;

    // Typed resource handle - provides compile-time type safety
    template<typename T>
    struct TResourceHandle
    {
        uint32_t index = UINT32_MAX;
        
        TResourceHandle() = default;
        explicit TResourceHandle(uint32_t idx) : index(idx) {}
        
        bool IsValid() const { return index != UINT32_MAX; }
        bool operator==(const TResourceHandle& other) const { return index == other.index; }
        bool operator!=(const TResourceHandle& other) const { return index != other.index; }
        
        // Convert to untyped handle for internal use
        uint32_t GetIndex() const { return index; }
    };

    // Type aliases for specific resource types
    using TextureHandle = TResourceHandle<RenderGraphTextureDesc>;
    using BufferHandle = TResourceHandle<RenderGraphBufferDesc>;

    // Legacy untyped handle for backward compatibility
    struct ResourceHandle
    {
        uint32_t index = UINT32_MAX;
        
        // Default constructor
        ResourceHandle() = default;
        explicit ResourceHandle(uint32_t idx) : index(idx) {}
        
        bool IsValid() const { return index != UINT32_MAX; }
        bool operator==(const ResourceHandle& other) const { return index == other.index; }
        bool operator!=(const ResourceHandle& other) const { return index != other.index; }
        
        // Conversion from typed handles
        template<typename T>
        ResourceHandle(const TResourceHandle<T>& typed) : index(typed.index) {}
    };

    // Pass handle - opaque ID to reference passes in the graph
    struct PassHandle
    {
        uint32_t index = UINT32_MAX;
        
        bool IsValid() const { return index != UINT32_MAX; }
        bool operator==(const PassHandle& other) const { return index == other.index; }
        bool operator!=(const PassHandle& other) const { return index != other.index; }
    };

    // Resource lifetime scope
    enum class ResourceLifetime : uint8_t
    {
        Transient,  // Resource exists only within the graph execution
        Imported,   // Resource is imported from outside
        Exported    // Resource is exported for use outside the graph
    };

} // namespace Zen
