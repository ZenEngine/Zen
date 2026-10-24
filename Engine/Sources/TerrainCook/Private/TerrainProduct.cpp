#include <ZnTerrainCook/TerrainProduct.h>
#include <ZnTerrainCook/TerrainCook.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <algorithm>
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
		header.assetTypeId = AssetTypeIds::kTerrain;
		header.schemaVersion = ProductTraits<TerrainProduct>::kVersion;
		header.isProduct = true;
		// レイヤーのテクスチャを依存として宣言する(VideoMemoryBudget.md §8.2)。地形シェーダはストリーミングのクランプを
		// 通らずに全 mip を読む = 使われ方 FullMipResidency。Soft = テクスチャが欠けても地形は使える(Hard だと依存失敗で
		// 地形ごと利用不能になる)。ランタイムは使われ方の宣言がある Soft 参照を依存解決の時点で先読みし、cook の閉包も辿る。
		for (const TerrainLayerRecord& layer : desc.layers)
		{
			for (const Guid& texture : { layer.albedo, layer.normal, layer.arm })
			{
				if (!texture.IsValid())
				{
					continue;
				}
				const bool known{ std::any_of(header.imports.begin(), header.imports.end(),
					[&texture](const AssetImportRow& row) { return row.guid == texture; }) };
				if (!known)
				{
					header.imports.push_back(AssetImportRow{ .guid = texture, .expectedTypeId = AssetTypeIds::kTexture2D,
						.kind = AssetRefKind::Soft, .usage = AssetRefUsage::FullMipResidency });
				}
			}
		}
		return SaveAssetFile(path, header,
			Span<const std::byte>{ payload.data(), payload.size() },
			desc.bulkChunks);
	}
}

// モジュール宣言(登録 + 静的リンクアンカー + DLL 時のメモリオーバーライド。詳細は ModuleManager.h)。
#include <ZnCore/Modules/ModuleManager.h>
ZEN_IMPLEMENT_MODULE(zen::DefaultModuleImpl, TerrainCook)
