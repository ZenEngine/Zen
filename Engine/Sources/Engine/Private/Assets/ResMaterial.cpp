#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <optional>
#include <utility>

namespace zen
{
	ResMaterial ResMaterial::FromParamBlock(const Guid& guid, Span<const std::byte> block)
	{
		ResMaterial asset{};
		asset.SetSourceGuid(guid);
		asset._paramBlock.assign(block.begin(), block.end());
		return asset;
	}

	bool ResMaterial::LoadProduct(ResourceLoadContext& ctx)
	{
		// product blob('ZPRB' + MaterialProduct。AssetSystemV2 §5)。reflection decode はしない —
		// 固定オフセット直読み + 検証付き Resolve のみ。version 不一致(レイアウト変更/旧 cooked)は
		// Open 失敗 = ロード失敗 → エディタ側の再 cook(CacheStamp bump)が新形式を供給する。
		const std::optional<ProductView<MaterialProduct>> view{
			ProductView<MaterialProduct>::Open(ctx.payload.Bytes()) };
		if (!view)
		{
			return false;
		}
		const MaterialProduct& product{ view->Root() };

		const std::optional<std::u8string_view> sourceHash{ view->TryResolve(product.sourceHash) };
		const std::optional<Span<const MaterialProductTexture>> textures{ view->TryResolve(product.textures) };
		const std::optional<Span<const MaterialProductParameter>> parameters{ view->TryResolve(product.parameters) };
		if (!sourceHash || !textures || !parameters)
		{
			return false; // 破損参照は fail-loud(空として続行しない)
		}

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
		// シャドウ深度用 PS(Masked のみ。0xFFFFFFFF=無し)。読めなくても致命ではない
		// (シャドウが不透明扱いへ縮退するだけ)ので resolve と同じく best-effort。
		if (product.shadowShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.shadowShaderChunk], _shadowShader);
		}
		if (product.shadowDistanceShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(
				ctx.path, ctx.header.bulkChunks[product.shadowDistanceShaderChunk], _shadowDistanceShader);
		}
		// VisBuffer マスクラスタ用 PS(Masked のみ)。無ければ MeshletPathSupported が false へ倒れ
		// レガシー描画へフォールバックする(旧 cooked の穴あき欠落を防ぐ)。
		if (product.visBufferMaskShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(
				ctx.path, ctx.header.bulkChunks[product.visBufferMaskShaderChunk], _visBufferMaskShader);
		}

		// テクスチャ参照表を**ロード時に全件検証**する(以後ブリッジ層は無検査で焼き込める)。
		// 要素内の name(blob 内 StringRef)も参照なのでここで検証する = Name() は無検査で引ける。
		// 解決(Guid → bindless SRV)と焼き込みはブリッジ層の仕事。
		for (const MaterialProductTexture& texture : *textures)
		{
			// addressOverride は 0=Inherit〜3=Mirror の 4 値のみ(範囲外 = 破損 → fail-loud で再 cook)。
			if (texture.offsetInBlock + sizeof(uint32_t) > _paramBlock.size()
				|| texture.addressOverride > 3
				|| !view->TryResolve(texture.name))
			{
				return false;
			}
		}

		// パラメータ表も同様にロード時全件検証(インスタンスの override 書き込みが無検査で済むように)。
		for (const MaterialProductParameter& parameter : *parameters)
		{
			if (parameter.componentCount == 0 || parameter.componentCount > 4)
			{
				return false;
			}
			if (parameter.offsetInBlock + parameter.componentCount * sizeof(float) > _paramBlock.size()
				|| !view->TryResolve(parameter.name))
			{
				return false;
			}
		}

		// blob を保持してから view を張る(以後 _textures/_parameters/_sourceHash は自分の blob 内を指す)。
		AdoptProduct(std::move(ctx.payload));
		_textures = *textures;
		_parameters = *parameters;
		_sourceHash = std::string_view{ reinterpret_cast<const char*>(sourceHash->data()), sourceHash->size() };
		// ブレンドモード(未知値は Opaque へ縮退 = 前方互換ではなく防御。正道は再 cook)。
		_blendMode = product.blendMode == static_cast<uint8_t>(MaterialBlendMode::Masked)
			? MaterialBlendMode::Masked : MaterialBlendMode::Opaque;
		_opacityMaskClipValue = product.opacityMaskClipValue;
		return true;
	}
}
