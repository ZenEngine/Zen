#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <cstddef>
#include <optional>
#include <string_view>
#include <cstdint>

namespace zen
{
	ResMaterial ResMaterial::FromParamBlock(const Guid& guid, Span<const std::byte> block)
	{
		ResMaterial asset{};
		asset.SetSourceGuid(guid);
		asset._paramBlock.assign(block.begin(), block.end());
		return asset;
	}

	bool ResMaterial::Serialize(const ResourceLoadContext& ctx)
	{
		// product blob('ZPRB' + MaterialProduct。AssetSystemV2 §5)。reflection decode はしない —
		// 固定オフセット直読み+境界チェック付き Resolve のみ。version 不一致(レイアウト変更/旧 cooked)は
		// Open 失敗 = ロード失敗 → エディタ側の再 cook(CacheStamp bump)が新形式を供給する。
		const std::optional<ProductBlobView> view{
			ProductBlobView::Open<MaterialProduct>(ctx.payload, ProductTraits<MaterialProduct>::kVersion) };
		if (!view)
		{
			return false;
		}
		const MaterialProduct& product{ view->Root<MaterialProduct>() };

		const std::u8string_view sourceHash{ view->Resolve(product.sourceHash) };
		_sourceHash.assign(reinterpret_cast<const char*>(sourceHash.data()), sourceHash.size());

		if (product.paramBlockChunk >= ctx.header.bulkChunks.size()
			|| product.pixelShaderChunk >= ctx.header.bulkChunks.size())
		{
			return false;
		}
		if (!ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.paramBlockChunk], _paramBlock)
			|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.pixelShaderChunk], _pixelShader))
		{
			return false;
		}
		if (product.resolveShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.resolveShaderChunk], _resolveShader);
		}

		// テクスチャ参照表: 解決(Guid → bindless SRV)と焼き込みはブリッジ層。
		for (const MaterialProductTexture& texture : view->Resolve(product.textures))
		{
			if (texture.offsetInBlock + sizeof(uint32_t) <= _paramBlock.size())
			{
				_textures.push_back(TextureRef{ texture.offsetInBlock, texture.texture });
			}
		}
		return true;
	}
}
