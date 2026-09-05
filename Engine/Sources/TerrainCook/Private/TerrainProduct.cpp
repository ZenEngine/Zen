#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <vector>

namespace zen
{
	bool WriteTerrainProduct(const char8_t* path, const Guid& assetGuid, const TerrainProductWriteDesc& desc)
	{
		ProductBlobBuilder<TerrainProduct> builder{};
		builder.Root() = desc.root;
		builder.Root().nodes = builder.Append(desc.nodes);
		builder.Root().layers = builder.Append(desc.layers);
		const std::vector<std::byte> payload{ builder.Finish() };

		AssetFileHeader header{};
		header.assetGuid = assetGuid;
		header.assetTypeId = kTerrainAssetTypeId;
		header.schemaVersion = ProductTraits<TerrainProduct>::kVersion;
		header.isProduct = true;
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payload.data(), payload.size() },
			desc.bulkChunks);
	}
}

// 静的リンクアンカー(ビルドシステムが /INCLUDE で参照する。詳細は ModuleBoilerplate.h)。
#include <ZnCore/Modules/ModuleBoilerplate.h>
ZEN_MODULE_BOILERPLATE(TerrainCook)
