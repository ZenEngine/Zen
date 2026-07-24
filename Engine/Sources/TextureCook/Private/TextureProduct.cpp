#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <ZnAsset/AssetTypeIds.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnTextureCook/TextureCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cstdint>
#include <cstddef>
#include <vector>

namespace zen
{
	bool WriteTextureProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t width, uint32_t height, uint32_t mipCount, TextureProductFormat format, bool srgb,
		Span<const std::byte> pixels)
	{
		// meta payload = product blob('ZPRB' + TextureProduct。AssetSystemV2 §5)。ピクセル本体は bulk。
		const std::vector<std::byte> payload{ BuildFlatProductBlob<TextureProduct>(
			[&](TextureProduct& product)
			{
				product.width = width;
				product.height = height;
				product.mipCount = mipCount;
				product.format = static_cast<uint32_t>(format);
				product.srgb = srgb;
				product.pixelChunk = 0;
			}) };

		const Span<const std::byte> bulks[1]{ pixels };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kTexture2DAssetTypeId;
		header.schemaVersion = ProductTraits<TextureProduct>::kVersion; // version スロット=ProductVersion
		header.isProduct = true;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payload.data(), payload.size() },
			Span<const Span<const std::byte>>{ bulks, 1 });
	}
}

namespace zen
{
	bool WriteTextureCubeProduct(
		const char8_t* path, const Guid& assetGuid,
		uint32_t faceSize, uint32_t mipCount, TextureProductFormat format,
		Span<const std::byte> pixels)
	{
		const std::vector<std::byte> payload{ BuildFlatProductBlob<TextureCubeProduct>(
			[&](TextureCubeProduct& product)
			{
				product.faceSize = faceSize;
				product.mipCount = mipCount;
				product.format = static_cast<uint32_t>(format);
				product.pixelChunk = 0;
			}) };

		const Span<const std::byte> bulks[1]{ pixels };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kTextureCubeAssetTypeId;
		header.schemaVersion = ProductTraits<TextureCubeProduct>::kVersion;
		header.isProduct = true;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payload.data(), payload.size() },
			Span<const Span<const std::byte>>{ bulks, 1 });
	}
}

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(TextureCook)
