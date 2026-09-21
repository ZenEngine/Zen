#include <ZnEngine/Assets/ResTexture.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <optional>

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

	bool ResTexture::LoadProduct(ResourceLoadContext& ctx)
	{
		// product blob('ZPRB' + TextureProduct)を直読みする(中間構造体なし)。version 不一致(レイアウト
		// 変更/旧形式)は Open 失敗 = 再 cook 対象。ピクセルは bulk チャンク参照(payload に埋めない)。
		// blob 内 view は持たない(スカラのみ=契約の「型固有の軽い正規化」)ため payload は保持しない。
		const std::optional<ProductView<TextureProduct>> view{
			ProductView<TextureProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const TextureProduct& product{ view->Root() };
		if (product.pixelChunk >= ctx.header.bulkChunks.size()
			|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.pixelChunk], _pixels)
			|| _pixels.empty())
		{
			return false;
		}
		_width = product.width;
		_height = product.height;
		_mipCount = product.mipCount > 0 ? product.mipCount : 1u; // 旧 cooked(0/1)= mip0 のみ
		_srgb = product.srgb;
		// 範囲外の wire 値は Wrap へ縮退(前方互換ではなく防御。正道は再 cook — blendMode と同じ流儀)。
		_addressMode = product.addressMode <= static_cast<uint8_t>(TextureAddress::Mirror)
			? static_cast<TextureAddress>(product.addressMode) : TextureAddress::Wrap;
		switch (static_cast<TextureProductFormat>(product.format))
		{
		case TextureProductFormat::Bc7Unorm: _format = rhi::TextureFormat::Bc7Rgba_Unorm; break;
		case TextureProductFormat::Bc1Unorm: _format = rhi::TextureFormat::Bc1Rgba_Unorm; break;
		case TextureProductFormat::Bc3Unorm: _format = rhi::TextureFormat::Bc3Rgba_Unorm; break;
		case TextureProductFormat::Bc5Unorm: _format = rhi::TextureFormat::Bc5Rg_Unorm; break;
		// 単チャンネル(R のみ)。BC4 に sRGB SRV は存在しない。
		case TextureProductFormat::Bc4Unorm: _format = rhi::TextureFormat::Bc4R_Unorm; _srgb = false; break;
		// HDR(float ソース)の 2D。BC6H はアルファを持たず、値はリニア(sRGB SRV が存在しない)。
		case TextureProductFormat::Bc6HUfloat: _format = rhi::TextureFormat::Bc6HRgb_Ufloat; _srgb = false; break;
		case TextureProductFormat::Rgba16Float: _format = rhi::TextureFormat::R16G16B16A16_Float; _srgb = false; break;
		default:                             _format = rhi::TextureFormat::R8G8B8A8_Unorm; break;
		}
		return true;
	}
}
