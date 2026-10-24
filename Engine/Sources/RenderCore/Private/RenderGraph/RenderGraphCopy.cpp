#include <ZnRenderCore/RenderGraph/RenderGraphCopy.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>

namespace zen
{
	RGTextureSubresourceRange ToSubresourceRange(const rhi::TextureDesc& desc, const rhi::TextureCopyRegion& region)
	{
		const rhi::ResolvedTextureCopyRegion resolved{ rhi::ResolveTextureCopyRegion(desc, region) };
		return RGTextureSubresourceRange
		{
			.baseMip = static_cast<uint16_t>(resolved.mipLevel),
			.mipCount = 1,
			.baseSlice = static_cast<uint16_t>(resolved.firstSlice),
			.sliceCount = static_cast<uint16_t>(resolved.sliceCount)
		};
	}

	bool CoversWholeSubresources(const rhi::TextureDesc& desc, const rhi::TextureCopyRegion& region)
	{
		// 全上書き判定は「追跡範囲(mip × スライス列)内の全ピクセル」= ビューが指すサブリソース群を完全に覆うか。
		// スライス数は追跡範囲そのものなので寸法だけを見る(rhi::CoversWholeMip は全スライスまで要求する)。
		const rhi::ResolvedTextureCopyRegion resolved{ rhi::ResolveTextureCopyRegion(desc, region) };
		const rhi::TextureMipExtent mip{ rhi::GetTextureMipExtent(desc, resolved.mipLevel) };
		return resolved.x == 0 && resolved.y == 0 && resolved.z == 0
			&& resolved.width == mip.width && resolved.height == mip.height && resolved.depth == mip.depth;
	}

	namespace
	{
		/** 転送先テクスチャの宣言: 全域なら Write(全上書き)、部分なら ReadWrite(旧内容保持)。 */
		RGTextureSRV DeclareCopyDestination(RenderGraph& graph, ComputePassBuilder& builder,
			RGTextureHandle dst, const rhi::TextureCopyRegion& region)
		{
			const rhi::TextureDesc& desc{ graph.GetTextureDesc(dst) };
			const RGTextureSRV view{ graph.CreateSRV(dst, ToSubresourceRange(desc, region)) };
			return CoversWholeSubresources(desc, region)
				? builder.Write(view, rhi::PipelineAccess::CopyDst)
				: builder.ReadWrite(view, rhi::PipelineAccess::CopyDst);
		}
	}

	void AddCopyTextureRegionPass(RenderGraph& graph, const char8_t* name,
		RGTextureHandle dst, const rhi::TextureCopyRegion& dstRegion,
		RGTextureHandle src, const rhi::TextureCopyRegion& srcRegion)
	{
		struct Data final
		{
			RGTextureSRV source{};
			RGTextureSRV destination{};
			RGTextureHandle dst{};
			RGTextureHandle src{};
			rhi::TextureCopyRegion dstRegion{};
			rhi::TextureCopyRegion srcRegion{};
		};
		// 転送先の追跡範囲は転送元の寸法/slice 数で決まる(RHI の CopyTextureRegion と同じ規則)。
		const rhi::ResolvedTextureCopyRegion source{ rhi::ResolveTextureCopyRegion(graph.GetTextureDesc(src), srcRegion) };
		rhi::TextureCopyRegion dstPlacement{ dstRegion };
		dstPlacement.width = source.width;
		dstPlacement.height = source.height;
		dstPlacement.depth = source.depth;
		dstPlacement.sliceCount = static_cast<uint16_t>(source.sliceCount);

		(void)graph.AddCopyPass<Data>(name,
			[&, dstPlacement](ComputePassBuilder& builder, Data& data)
			{
				data.dst = dst;
				data.src = src;
				data.dstRegion = dstRegion;
				data.srcRegion = srcRegion;
				data.source = builder.Read(graph.CreateSRV(src, ToSubresourceRange(graph.GetTextureDesc(src), srcRegion)),
					rhi::PipelineAccess::CopySrc);
				data.destination = DeclareCopyDestination(graph, builder, dst, dstPlacement);
			},
			[](const RenderGraphRegistry& registry, const Data& data, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureRegion(registry.GetTexture(data.dst), data.dstRegion,
					registry.GetTexture(data.src), data.srcRegion);
			});
	}

	void AddCopyBufferToTextureRegionPass(RenderGraph& graph, const char8_t* name,
		RGTextureHandle dst, const rhi::TextureCopyRegion& dstRegion,
		RGBufferHandle src, uint64_t srcOffset)
	{
		struct Data final
		{
			RGBufferReadAccess source{};
			RGTextureSRV destination{};
			RGTextureHandle dst{};
			rhi::TextureCopyRegion dstRegion{};
			uint64_t srcOffset{ 0 };
		};
		ZEN_EXPECTS(srcOffset % rhi::TexturePlacementAlignment == 0);
		(void)graph.AddCopyPass<Data>(name,
			[&](ComputePassBuilder& builder, Data& data)
			{
				data.dst = dst;
				data.dstRegion = dstRegion;
				data.srcOffset = srcOffset;
				data.source = builder.Read(src, rhi::PipelineAccess::CopySrc);
				data.destination = DeclareCopyDestination(graph, builder, dst, dstRegion);
			},
			[](const RenderGraphRegistry& registry, const Data& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBufferToTexture(registry.GetTexture(data.dst), data.dstRegion,
					registry.GetBuffer(data.source), data.srcOffset);
			});
	}

	void AddCopyTextureToBufferRegionPass(RenderGraph& graph, const char8_t* name,
		RGBufferHandle dst, uint64_t dstOffset,
		RGTextureHandle src, const rhi::TextureCopyRegion& srcRegion)
	{
		struct Data final
		{
			RGTextureSRV source{};
			RGBufferWriteAccess destination{};
			RGTextureHandle src{};
			rhi::TextureCopyRegion srcRegion{};
			uint64_t dstOffset{ 0 };
		};
		ZEN_EXPECTS(dstOffset % rhi::TexturePlacementAlignment == 0);
		(void)graph.AddCopyPass<Data>(name,
			[&](ComputePassBuilder& builder, Data& data)
			{
				data.src = src;
				data.srcRegion = srcRegion;
				data.dstOffset = dstOffset;
				// 読み出し側の readback は他パスと同じ版の SRV 読みと遷移が合成されないよう ReadWrite ではなく
				// Read(CopySrc)で宣言する(このパスはテクスチャを変更しない)。
				data.source = builder.Read(graph.CreateSRV(src, ToSubresourceRange(graph.GetTextureDesc(src), srcRegion)),
					rhi::PipelineAccess::CopySrc);
				// バッファへは部分書き込み = 旧内容依存(ReadWrite)。
				data.destination = builder.ReadWrite(dst, rhi::PipelineAccess::CopyDst);
			},
			[](const RenderGraphRegistry& registry, const Data& data, rhi::CommandContext& ctx)
			{
				ctx.CopyTextureToBuffer(registry.GetBuffer(data.destination), data.dstOffset,
					registry.GetTexture(data.src), data.srcRegion);
			});
	}
}
