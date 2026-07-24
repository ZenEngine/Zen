#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cstdint>
#include <cstddef>
#include <optional>
#include <utility>

namespace zen
{
	ResTexture ResTexture::FromPixels(
		uint32_t width, uint32_t height, rhi::TextureFormat format,
		Span<const std::byte> pixels, const Guid& sourceGuid)
	{
		ResTexture asset{};
		asset.SetSourceGuid(sourceGuid);
		asset._width = width;
		asset._height = height;
		asset._format = format;
		asset._pixels.assign(pixels.begin(), pixels.end());
		return asset;
	}

	bool ResTexture::Serialize(const ResourceLoadContext& ctx)
	{
		// product blob('ZPRB' + TextureProduct)を直読みする(中間構造体なし)。version 不一致(レイアウト
		// 変更/旧形式)は Open 失敗 = 再 cook 対象。ピクセルは bulk チャンク参照(payload に埋めない)。
		const std::optional<ProductBlobView> view{ ProductBlobView::Open<TextureProduct>(
			ctx.payload, ProductTraits<TextureProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const TextureProduct& product{ view->Root<TextureProduct>() };
		if (product.pixelChunk >= ctx.header.bulkChunks.size()
			|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.pixelChunk], _pixels)
			|| _pixels.empty())
		{
			return false;
		}
		_width = product.width;
		_height = product.height;
		_srgb = product.srgb;
		switch (static_cast<TextureProductFormat>(product.format))
		{
		case TextureProductFormat::Bc7Unorm: _format = rhi::TextureFormat::Bc7Rgba_Unorm; break;
		case TextureProductFormat::Bc1Unorm: _format = rhi::TextureFormat::Bc1Rgba_Unorm; break;
		case TextureProductFormat::Bc3Unorm: _format = rhi::TextureFormat::Bc3Rgba_Unorm; break;
		case TextureProductFormat::Bc5Unorm: _format = rhi::TextureFormat::Bc5Rg_Unorm; break;
		default:                             _format = rhi::TextureFormat::R8G8B8A8_Unorm; break;
		}
		return true;
	}
}
