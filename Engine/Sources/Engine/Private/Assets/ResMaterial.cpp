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

		// ---- モード別ロード契約(TranslucencyPass.md §3)。blendMode を**先に**確定してから
		//      必須 chunk を検証する: Opaque/Masked = G-Buffer PS 必須、Translucent/Additive =
		//      forward PS 必須(G-Buffer 系 chunk は不在が正)。未知値は Opaque へ縮退(防御。正道は再 cook)。
		switch (product.blendMode)
		{
		case static_cast<uint8_t>(MaterialBlendMode::Masked):      _blendMode = MaterialBlendMode::Masked; break;
		case static_cast<uint8_t>(MaterialBlendMode::Translucent): _blendMode = MaterialBlendMode::Translucent; break;
		case static_cast<uint8_t>(MaterialBlendMode::Additive):    _blendMode = MaterialBlendMode::Additive; break;
		case static_cast<uint8_t>(MaterialBlendMode::SingleLayerWater):
			_blendMode = MaterialBlendMode::SingleLayerWater; break;
		default:                                                   _blendMode = MaterialBlendMode::Opaque; break;
		}
		// SingleLayerWater は半透明と同じ forward-only の chunk 構成(必須 = forward PS のみ)。
		const bool translucent{ IsTranslucent() || IsWater() };

		if (product.paramBlockChunk >= ctx.header.bulkChunks.size()
			|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.paramBlockChunk], _paramBlock))
		{
			return false;
		}
		if (translucent)
		{
			// 半透明: forward PS が唯一の必須シェーダ(旧 cooked に Field 13 は無い = ここで
			// fail-loud になり再 cook が新形式を供給する)。
			if (product.forwardShaderChunk >= ctx.header.bulkChunks.size()
				|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.forwardShaderChunk], _forwardShader))
			{
				return false;
			}
		}
		else
		{
			if (product.pixelShaderChunk >= ctx.header.bulkChunks.size()
				|| !ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.pixelShaderChunk], _pixelShader))
			{
				return false;
			}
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
		// エフェクトの粒用 PS(Translucent/Additive のみ・任意)。無ければ粒は組み込みスプライトで描く。
		if (product.particleShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.particleShaderChunk], _particleShader);
		}
		// 生成 VS(WPO のみ)。空 = 共有 VS(VsMeshGBufferMaterial)= 従来どおり。
		if (product.vertexShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.vertexShaderChunk], _vertexShader);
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
		// _blendMode はロード先頭のモード別契約で確定済み(chunk 検証がモードに依存するため)。
		_opacityMaskClipValue = product.opacityMaskClipValue;
		_twoSided = (product.flags & kMaterialProductFlagTwoSided) != 0;
		// チャンク存在フラグを確定する(バイト列の empty() は EvictBulk 後に偽陽性になるため、
		// PSO 経路の分岐はロード時に固定したこのフラグを使う。best-effort 読みの失敗 = 不在扱い)。
		_fromProduct = true;
		_hasPixelShader = !_pixelShader.empty();
		_hasResolveShader = !_resolveShader.empty();
		_hasShadowShader = !_shadowShader.empty();
		_hasShadowDistanceShader = !_shadowDistanceShader.empty();
		_hasVisBufferMaskShader = !_visBufferMaskShader.empty();
		_hasVertexShader = !_vertexShader.empty();
		_hasForwardShader = !_forwardShader.empty();
		_hasParticleShader = !_particleShader.empty();
		return true;
	}
}
