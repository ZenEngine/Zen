#include "ZnRenderer/RenderGraph/RenderGraphResource.h"

namespace Zen
{
    RenderGraphTextureDesc RenderGraphTextureDesc::FromNVRHI(const nvrhi::TextureDesc& desc)
    {
        RenderGraphTextureDesc result;
        result.width = desc.width;
        result.height = desc.height;
        result.depth = desc.depth;
        result.arraySize = desc.arraySize;
        result.mipLevels = desc.mipLevels;
        result.sampleCount = desc.sampleCount;
        result.format = desc.format;
        result.dimension = desc.dimension;
        result.isRenderTarget = desc.isRenderTarget;
        result.isUAV = desc.isUAV;
        result.debugName = desc.debugName;
        
        // Check if it's a depth-stencil format
        result.isDepthStencil = (
            desc.format == nvrhi::Format::D16 ||
            desc.format == nvrhi::Format::D24S8 ||
            desc.format == nvrhi::Format::D32 ||
            desc.format == nvrhi::Format::D32S8
        );
        
        return result;
    }

    RenderGraphBufferDesc RenderGraphBufferDesc::FromNVRHI(const nvrhi::BufferDesc& desc)
    {
        RenderGraphBufferDesc result;
        result.byteSize = desc.byteSize;
        result.structStride = desc.structStride;
        result.format = desc.format;
        result.canHaveUAVs = desc.canHaveUAVs;
        result.canHaveRawViews = desc.canHaveRawViews;
        result.isVertexBuffer = desc.isVertexBuffer;
        result.isIndexBuffer = desc.isIndexBuffer;
        result.isConstantBuffer = desc.isConstantBuffer;
        result.isDrawIndirectArgs = desc.isDrawIndirectArgs;
        result.debugName = desc.debugName;
        
        return result;
    }

} // namespace Zen
