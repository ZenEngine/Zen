#pragma once

#include "RenderGraphTypes.h"
#include <nvrhi/nvrhi.h>
#include <string>

namespace Zen
{
    // Texture descriptor for RenderGraph resources
    struct RenderGraphTextureDesc
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t depth = 1;
        uint32_t arraySize = 1;
        uint32_t mipLevels = 1;
        uint32_t sampleCount = 1;
        nvrhi::Format format = nvrhi::Format::UNKNOWN;
        nvrhi::TextureDimension dimension = nvrhi::TextureDimension::Texture2D;
        bool isRenderTarget = false;
        bool isDepthStencil = false;
        bool isUAV = false;
        std::string debugName;

        RenderGraphTextureDesc() = default;

        // Create descriptor from NVRHI texture
        static RenderGraphTextureDesc FromNVRHI(const nvrhi::TextureDesc& desc);
    };

    // Buffer descriptor for RenderGraph resources
    struct RenderGraphBufferDesc
    {
        uint64_t byteSize = 0;
        uint32_t structStride = 0;
        nvrhi::Format format = nvrhi::Format::UNKNOWN;
        bool canHaveUAVs = false;
        bool canHaveRawViews = false;
        bool isVertexBuffer = false;
        bool isIndexBuffer = false;
        bool isConstantBuffer = false;
        bool isDrawIndirectArgs = false;
        std::string debugName;

        RenderGraphBufferDesc() = default;

        // Create descriptor from NVRHI buffer
        static RenderGraphBufferDesc FromNVRHI(const nvrhi::BufferDesc& desc);
    };

    // Resource descriptor - union of texture and buffer
    struct RenderGraphResourceDesc
    {
        ResourceType type = ResourceType::Texture;
        RenderGraphTextureDesc texture;
        RenderGraphBufferDesc buffer;

        RenderGraphResourceDesc() = default;

        // Helper constructors
        static RenderGraphResourceDesc Texture(const RenderGraphTextureDesc& desc)
        {
            RenderGraphResourceDesc result;
            result.type = ResourceType::Texture;
            result.texture = desc;
            return result;
        }

        static RenderGraphResourceDesc Buffer(const RenderGraphBufferDesc& desc)
        {
            RenderGraphResourceDesc result;
            result.type = ResourceType::Buffer;
            result.buffer = desc;
            return result;
        }
    };

    // Internal resource representation
    struct RenderGraphResource
    {
        std::string name;
        RenderGraphResourceDesc desc;
        ResourceLifetime lifetime = ResourceLifetime::Transient;
        ResourceHandle handle;
        
        // Physical NVRHI resources (allocated during graph compilation)
        nvrhi::TextureHandle nvrhiTexture = nullptr;
        nvrhi::BufferHandle nvrhiBuffer = nullptr;
        
        // Imported resources
        nvrhi::ITexture* importedTexture = nullptr;
        nvrhi::IBuffer* importedBuffer = nullptr;

        // Tracking info
        uint32_t firstUsedPass = UINT32_MAX;
        uint32_t lastUsedPass = 0;
        uint32_t refCount = 0;
    };

} // namespace Zen
