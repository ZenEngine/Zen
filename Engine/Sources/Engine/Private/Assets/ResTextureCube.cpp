#include <ZnEngine/Assets/Resource.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnEngine/Assets/ResTextureCube.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <optional>

namespace zen
{
	bool ResTextureCube::Serialize(const ResourceLoadContext& ctx)
	{
		// product blob('ZPRB' + TextureCubeProduct)を直読みする。version 不一致 = 再 cook 対象。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<TextureCubeProduct>(
			ctx.payload, ProductTraits<TextureCubeProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const TextureCubeProduct& product{ view->Root<TextureCubeProduct>() };
		if (product.faceSize == 0 || product.mipCount == 0
			|| product.pixelChunk >= ctx.header.bulkChunks.size()
			|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.pixelChunk], _pixels)
			|| _pixels.empty())
		{
			return false;
		}
		_faceSize = product.faceSize;
		_mipCount = product.mipCount;
		switch (static_cast<TextureProductFormat>(product.format))
		{
		case TextureProductFormat::Rgba16Float: _format = rhi::TextureFormat::R16G16B16A16_Float; break;
		case TextureProductFormat::Bc6HUfloat:  _format = rhi::TextureFormat::Bc6HRgb_Ufloat; break;
		default:                                return false; // 未知形式(fail-loud=再 cook)
		}
		return true;
	}
}
