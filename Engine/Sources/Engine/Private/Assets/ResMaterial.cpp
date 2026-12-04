#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMaterialAsset, Info, All);
	}

	void ResMaterial::AdoptRoot(const ResMaterial& root)
	{
		_dynamicParent = TResourcePtr<ResMaterial>{ &root };
		_textures = root._textures;                    // 根の blob 内 view(根を生かすので有効)
		_parameters = root._parameters;
		_collections = root._collections;
		_sourceHash = root._sourceHash;
		_blendMode = root._blendMode;
		_opacityMaskClipValue = root._opacityMaskClipValue;
		_twoSided = root._twoSided;
		_usesSubsurface = root._usesSubsurface;
		_resolveWritesSrgbBaseColor = root._resolveWritesSrgbBaseColor;
		_translucencyAfterDof = root._translucencyAfterDof;
		_surfaceContextReads = root._surfaceContextReads; // 同じグラフ = 同じ文脈
		_subsurfaceProfile = root._subsurfaceProfile;         // 同じブロックのレイアウト = 同じ欄。インスタンスの上書きは Link が後から載せる
		_subsurfaceProfileOffset = root._subsurfaceProfileOffset;
		std::copy(std::begin(root._rtSources), std::end(root._rtSources), std::begin(_rtSources)); // 同じ表 = 同じ所在
		_hasPixelShader = root._hasPixelShader;
		_hasResolveShader = root._hasResolveShader;
		_hasShadowShader = root._hasShadowShader;
		_hasShadowDistanceShader = root._hasShadowDistanceShader;
		_hasVisBufferMaskShader = root._hasVisBufferMaskShader;
		_hasVertexShader = root._hasVertexShader;
		_hasForwardShader = root._hasForwardShader;
		_hasParticleShader = root._hasParticleShader;
		_hasSurfaceBakeShader = root._hasSurfaceBakeShader;
		_fromProduct = false; // DXIL を持たない = evict 対象外(根の常駐に従う)
	}

	ResMaterial ResMaterial::CreateDynamicInstance(const ResMaterial* parent, const Guid& guid)
	{
		ResMaterial instance{};
		instance.SetSourceGuid(guid);
		instance._dynamic = true;
		const ResMaterial* source{ parent };
		if (source == nullptr)
		{
			return instance; // 親未ロード(呼び側が Ready を確かめる契約)。空の動的インスタンス = 既定材質で描かれる
		}
		// 親が根を持つ(cook 済みのインスタンス・動的インスタンス)なら、その根を根にする(表 = 根の表は同じ)。
		const ResMaterial* root{ source->HasInstanceRoot() ? source->InstanceRoot() : source };
		instance.AdoptRoot(*root);
		instance._paramBlock = source->_paramBlock;             // 値は元(親 or 元インスタンス)の現在値から
		instance._textureOverrides = source->_textureOverrides;
		if (instance._textureOverrides.size() != root->_textures.size())
		{
			instance._textureOverrides.assign(root->_textures.size(), TextureOverrideSlot{});
		}
		// ClearParameterValues の戻り先 = 直近の cook 済みの値(元が動的ならその戻り先、cook 済みならその現在値)。
		instance._dynamicBaselineBlock = source->_dynamic ? source->_dynamicBaselineBlock : source->_paramBlock;
		instance._dynamicBaselineTextures = source->_dynamic ? source->_dynamicBaselineTextures : instance._textureOverrides;
		if (!source->_dynamic && source == root)
		{
			instance._dynamicBaselineTextures.assign(root->_textures.size(), TextureOverrideSlot{});
		}
		return instance;
	}

	bool ResMaterial::Link(ResourceLinkContext& context)
	{
		const ResMaterial* root{ context.Find<ResMaterial>(_cookedRootId) };
		if (root == nullptr)
		{
			ZEN_LOG(LogMaterialAsset, Warning,
				u8"マテリアルインスタンス {Low:x}-{High:x} の根 {RootLow:x}-{RootHigh:x} が引けない(Hard import に無い / Zen.Material でない)",
				SourceGuid().low, SourceGuid().high, _cookedRootId.low, _cookedRootId.high);
			return false;
		}
		if (root->HasInstanceRoot())
		{
			ZEN_LOG(LogMaterialAsset, Warning,
				u8"マテリアルインスタンス {Low:x}-{High:x} の根がインスタンス(cook は根まで畳む契約。再 cook が必要)",
				SourceGuid().low, SourceGuid().high);
			return false;
		}
		AdoptRoot(*root);
		// プロファイルの上書き(有効な参照 = 上書き)。根が枠番号の欄を持たなければ書く場所が無いので、上書きを捨てる
		// (cook は警告して落とすので、ここへ来るのは根を編集して未再 cook のとき)。
		if (_cookedSubsurfaceProfile.IsValid())
		{
			if (_subsurfaceProfileOffset != kNoSubsurfaceProfileOffset)
			{
				_subsurfaceProfile = _cookedSubsurfaceProfile;
			}
			else
			{
				ZEN_LOG(LogMaterialAsset, Warning,
					u8"マテリアルインスタンス {Low:x}-{High:x}: 根がプロファイルの欄を持たないので、プロファイルの上書きを飛ばした(根の編集後、未再 cook)",
					SourceGuid().low, SourceGuid().high);
			}
		}
		_paramBlock = root->_paramBlock; // 根の**今の**既定値に、自分の上書きだけを適用する
		_textureOverrides.assign(_textures.size(), TextureOverrideSlot{});
		for (const MaterialProductValueOverride& value : _cookedValueOverrides)
		{
			const MaterialProductParameter* parameter{ nullptr };
			for (const MaterialProductParameter& candidate : _parameters)
			{
				if (candidate.parameterId == value.parameterId)
				{
					parameter = &candidate;
					break;
				}
			}
			if (parameter == nullptr || parameter->componentCount != value.componentCount)
			{
				ZEN_LOG(LogMaterialAsset, Warning,
					u8"マテリアルインスタンス {Low:x}-{High:x}: 根に無い / 成分数の違うパラメータの上書きを飛ばした(根の編集後、未再 cook)",
					SourceGuid().low, SourceGuid().high);
				continue;
			}
			const float components[4]{ value.x, value.y, value.z, value.w };
			std::memcpy(_paramBlock.data() + parameter->offsetInBlock, components, parameter->componentCount * sizeof(float));
		}
		for (const MaterialProductTextureOverride& texture : _cookedTextureOverrides)
		{
			size_t index{ _textures.size() };
			for (size_t i{ 0 }; i < _textures.size(); ++i)
			{
				if (_textures[i].parameterId == texture.parameterId)
				{
					index = i;
					break;
				}
			}
			if (index == _textures.size())
			{
				ZEN_LOG(LogMaterialAsset, Warning,
					u8"マテリアルインスタンス {Low:x}-{High:x}: 根に無いテクスチャパラメータの上書きを飛ばした(根の編集後、未再 cook)",
					SourceGuid().low, SourceGuid().high);
				continue;
			}
			_textureOverrides[index] = TextureOverrideSlot{ texture.texture, true }; // 無効 Guid = 明示的な解除
		}
		return true;
	}

	namespace
	{
		[[nodiscard]] bool NameEquals(const std::u8string_view a, const StringView b) noexcept
		{
			return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size()) == 0;
		}
	}

	const MaterialProductParameter* ResMaterial::FindParameter(const StringView name) const noexcept
	{
		for (const MaterialProductParameter& parameter : _parameters)
		{
			if (NameEquals(Name(parameter.name), name))
			{
				return &parameter;
			}
		}
		return nullptr;
	}

	const MaterialProductTexture* ResMaterial::FindTexture(const StringView name, size_t& outIndex) const noexcept
	{
		for (size_t i{ 0 }; i < _textures.size(); ++i)
		{
			if (NameEquals(Name(_textures[i].name), name))
			{
				outIndex = i;
				return &_textures[i];
			}
		}
		return nullptr;
	}

	bool ResMaterial::SetScalarParameterValue(const StringView name, const float value) noexcept
	{
		const MaterialProductParameter* parameter{ IsDynamicInstance() ? FindParameter(name) : nullptr };
		if (parameter == nullptr)
		{
			return false;
		}
		std::memcpy(_paramBlock.data() + parameter->offsetInBlock, &value, sizeof(float)); // スカラは先頭成分(x)へ書く
		++_dynamicGeneration;
		return true;
	}

	bool ResMaterial::SetVectorParameterValue(const StringView name, const float* rgba) noexcept
	{
		const MaterialProductParameter* parameter{ IsDynamicInstance() && rgba != nullptr ? FindParameter(name) : nullptr };
		if (parameter == nullptr)
		{
			return false;
		}
		// 使用成分だけ書く(Float1 の表へ色を書けば r だけ。成分数の違いはエラーにしない)。
		std::memcpy(_paramBlock.data() + parameter->offsetInBlock, rgba, parameter->componentCount * sizeof(float));
		++_dynamicGeneration;
		return true;
	}

	bool ResMaterial::SetTextureParameterValue(const StringView name, const Guid& texture) noexcept
	{
		size_t index{ 0 };
		if (!IsDynamicInstance() || FindTexture(name, index) == nullptr)
		{
			return false;
		}
		// 無効 = 作った元の直近の cook 済みの値へ戻す(cook 済みのインスタンスから作れば、その上書き・明示的な解除)。
		_textureOverrides[index] = texture.IsValid() ? TextureOverrideSlot{ texture, true }
			: (index < _dynamicBaselineTextures.size() ? _dynamicBaselineTextures[index] : TextureOverrideSlot{});
		++_dynamicGeneration;
		return true;
	}

	bool ResMaterial::GetScalarParameterValue(const StringView name, float& outValue) const noexcept
	{
		const MaterialProductParameter* parameter{ FindParameter(name) };
		if (parameter == nullptr)
		{
			return false;
		}
		std::memcpy(&outValue, _paramBlock.data() + parameter->offsetInBlock, sizeof(float));
		return true;
	}

	bool ResMaterial::GetVectorParameterValue(const StringView name, float* outRgba) const noexcept
	{
		const MaterialProductParameter* parameter{ outRgba != nullptr ? FindParameter(name) : nullptr };
		if (parameter == nullptr)
		{
			return false;
		}
		outRgba[0] = outRgba[1] = outRgba[2] = 0.0f;
		outRgba[3] = 1.0f;
		std::memcpy(outRgba, _paramBlock.data() + parameter->offsetInBlock, parameter->componentCount * sizeof(float));
		return true;
	}

	bool ResMaterial::GetTextureParameterValue(const StringView name, Guid& outTexture) const noexcept
	{
		size_t index{ 0 };
		const MaterialProductTexture* texture{ FindTexture(name, index) };
		if (texture == nullptr)
		{
			return false;
		}
		outTexture = EffectiveTexture(index);
		return true;
	}

	bool ResMaterial::ClearParameterValues() noexcept
	{
		if (!IsDynamicInstance())
		{
			return false;
		}
		_paramBlock = _dynamicBaselineBlock;
		_textureOverrides = _dynamicBaselineTextures;
		++_dynamicGeneration;
		return true;
	}

	bool ResMaterial::CopyParameterOverrides(const ResMaterial& other) noexcept
	{
		if (!IsDynamicInstance() || other._sourceHash != _sourceHash || other._paramBlock.size() != _paramBlock.size())
		{
			return false; // 別のグラフ構造(表が違う)は写せない
		}
		_paramBlock = other._paramBlock;
		if (other._textureOverrides.size() == _textureOverrides.size())
		{
			_textureOverrides = other._textureOverrides;
		}
		++_dynamicGeneration;
		return true;
	}

	bool ResMaterial::InterpolateParameters(const ResMaterial& a, const ResMaterial& b, const float alpha) noexcept
	{
		if (!IsDynamicInstance() || a._sourceHash != _sourceHash || b._sourceHash != _sourceHash
			|| a._paramBlock.size() != _paramBlock.size() || b._paramBlock.size() != _paramBlock.size())
		{
			return false;
		}
		const float t{ alpha < 0.0f ? 0.0f : (alpha > 1.0f ? 1.0f : alpha) };
		for (const MaterialProductParameter& parameter : _parameters)
		{
			for (uint32_t c{ 0 }; c < parameter.componentCount; ++c)
			{
				const size_t at{ parameter.offsetInBlock + static_cast<size_t>(c) * sizeof(float) };
				float va{}, vb{};
				std::memcpy(&va, a._paramBlock.data() + at, sizeof(float));
				std::memcpy(&vb, b._paramBlock.data() + at, sizeof(float));
				const float v{ va + (vb - va) * t };
				std::memcpy(_paramBlock.data() + at, &v, sizeof(float));
			}
		}
		// テクスチャは補間できないので近い側を取る。
		const std::vector<TextureOverrideSlot>& source{ t < 0.5f ? a._textureOverrides : b._textureOverrides };
		if (source.size() == _textureOverrides.size())
		{
			_textureOverrides = source;
		}
		++_dynamicGeneration;
		return true;
	}

	Guid ResMaterial::EffectiveTexture(const size_t index) const noexcept
	{
		if (index >= _textures.size())
		{
			return Guid{};
		}
		if (index < _textureOverrides.size() && _textureOverrides[index].overridden)
		{
			return _textureOverrides[index].texture; // 無効 = 明示的な解除(欠落用の既定テクスチャで結線される)
		}
		return _textures[index].texture;
	}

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

		// ---- マテリアルインスタンス(Docs/Design/MaterialInstance.md): 根の Guid と上書きだけ。表・シェーダ・ブロックは持たない
		//      (結び付け = Link で根の現世代から得る)。ここでは上書きの形だけを検証する。
		if (product.instanceRoot.IsValid())
		{
			const std::optional<Span<const MaterialProductValueOverride>> values{ view->TryResolve(product.valueOverrides) };
			const std::optional<Span<const MaterialProductTextureOverride>> textures{ view->TryResolve(product.textureOverrides) };
			if (!values || !textures || product.instanceRoot == SourceGuid())
			{
				return false; // 破損参照・自己参照は fail-loud
			}
			for (const MaterialProductValueOverride& value : *values)
			{
				if (value.componentCount == 0 || value.componentCount > 4)
				{
					return false;
				}
			}
			AdoptProduct(std::move(ctx.payload));
			_cookedRootId = product.instanceRoot;
			_cookedValueOverrides = *values;
			_cookedTextureOverrides = *textures;
			_cookedSubsurfaceProfile = product.subsurfaceProfile; // 有効 = プロファイルの上書き(Link で根の指定と差し替える)
			return true;
		}

		const std::optional<std::u8string_view> sourceHash{ view->TryResolve(product.sourceHash) };
		const std::optional<Span<const MaterialProductTexture>> textures{ view->TryResolve(product.textures) };
		const std::optional<Span<const MaterialProductParameter>> parameters{ view->TryResolve(product.parameters) };
		const std::optional<Span<const MaterialProductCollectionRef>> collections{ view->TryResolve(product.collections) };
		const std::optional<Span<const MaterialProductRtSource>> rtSources{ view->TryResolve(product.rtSources) };
		if (!sourceHash || !textures || !parameters || !collections || !rtSources)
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
		case static_cast<uint8_t>(MaterialBlendMode::Decal):       _blendMode = MaterialBlendMode::Decal; break;
		default:                                                   _blendMode = MaterialBlendMode::Opaque; break;
		}
		// SingleLayerWater・Decal は半透明と同じ forward-only の chunk 構成(必須 = forward PS のみ)。
		const bool translucent{ IsTranslucent() || IsWater() || IsDecal() };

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
		// RT のヒット面を焼く CS(全モード・任意。RtSurfaceBake.md)。無ければ焼かない(RT は解析の値のまま)。
		if (product.surfaceBakeShaderChunk < ctx.header.bulkChunks.size())
		{
			(void)ReadAssetBulkChunk(ctx.path, ctx.header.bulkChunks[product.surfaceBakeShaderChunk], _surfaceBakeShader);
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
			// addressOverride / addressOverrideV は 0〜3 の 4 値、filterOverride は 0〜3、kind は 0=Color〜2=Normal の 3 値のみ
			// (範囲外 = 破損 → fail-loud で再 cook)。
			if (texture.offsetInBlock + sizeof(uint32_t) > _paramBlock.size()
				|| (texture.uvScaleParamOffset != 0xFFFFFFFFu
					&& static_cast<size_t>(texture.uvScaleParamOffset) + sizeof(float) > _paramBlock.size())
				|| texture.addressOverride > 3
				|| texture.addressOverrideV > 3
				|| texture.filterOverride > 3
				|| texture.kind > static_cast<uint8_t>(MaterialTextureKind::Normal)
				|| texture.dimension > static_cast<uint8_t>(MaterialTextureDimension::Cube)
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

		// Material Parameter Collection 参照表も同様(ブリッジ層が無検査で焼き込めるように)。
		for (const MaterialProductCollectionRef& collection : *collections)
		{
			if (collection.offsetInBlock + sizeof(uint32_t) > _paramBlock.size() || !view->TryResolve(collection.parameterName))
			{
				return false;
			}
		}

		// サブサーフェスのプロファイルの枠番号の欄も同様(結線側が無検査で書けるように)。欄なし = 0xFFFFFFFF。
		// 参照があるのに欄が無い product は cook の不整合 = fail-loud(黙って枠 0 で描かない)。
		// product は位置 + 1 で持つ(0 = 欄なし。MaterialProduct::subsurfaceProfileOffsetPlusOne の注記)。
		uint32_t subsurfaceProfileOffset{ kNoSubsurfaceProfileOffset };
		if (product.subsurfaceProfileOffsetPlusOne != 0)
		{
			subsurfaceProfileOffset = product.subsurfaceProfileOffsetPlusOne - 1;
			if (static_cast<size_t>(subsurfaceProfileOffset) + sizeof(uint32_t) > _paramBlock.size())
			{
				return false;
			}
		}
		else if (product.subsurfaceProfile.IsValid())
		{
			return false;
		}

		// レイトレースの所在をブロック内オフセットへ解決する(Docs/Design/RayTracing.md §2.1)。表は cook が kMaterialRtSourceCount 件書く。
		// 範囲外・未知のパラメータは破損として fail-loud(以後 RT 経路は無検査でブロックを読める)。
		MaterialRtSource resolvedRtSources[kMaterialRtSourceCount]{};
		if (!rtSources->empty())
		{
			if (rtSources->size() != kMaterialRtSourceCount)
			{
				return false;
			}
			for (uint32_t i{ 0 }; i < kMaterialRtSourceCount; ++i)
			{
				const MaterialProductRtSource& source{ (*rtSources)[i] };
				MaterialRtSource& resolved{ resolvedRtSources[i] };
				if (source.status > 1 || source.textureChannel > 3 || source.uvSet > 1 || source.vertexColor > 1
					|| (source.factorComponentCount != 0 && source.factorComponentCount != 1 && source.factorComponentCount != 3))
				{
					return false;
				}
				if (source.status == 0)
				{
					continue;
				}
				// 所在ごとの形: ベースカラー = 係数 0/1/3 成分、マスク = 係数 0/1 成分、しきい値 = テクスチャ無し・スカラ係数 1 成分が必須
				// (しきい値は RT が無条件に読むので、参照の無い「受けた」しきい値はブロック外を読む破損)。
				const bool shapeValid{ i == kMaterialRtSourceBaseColor
					|| (i == kMaterialRtSourceOpacity && source.factorComponentCount <= 1)
					|| (i == kMaterialRtSourceClipValue && source.textureIndex == 0xFF && source.factorComponentCount == 1
						&& source.vertexColor == 0) };
				if (!shapeValid)
				{
					return false;
				}
				if (source.textureIndex != 0xFF)
				{
					if (source.textureIndex >= textures->size())
					{
						return false;
					}
					resolved.textureRefOffset = (*textures)[source.textureIndex].offsetInBlock;
				}
				if (source.factorComponentCount != 0)
				{
					const MaterialProductParameter* factor{ nullptr };
					for (const MaterialProductParameter& parameter : *parameters)
					{
						if (parameter.parameterId == source.factorParameterId)
						{
							factor = &parameter;
							break;
						}
					}
					if (factor == nullptr
						|| static_cast<uint32_t>(source.factorComponent) + source.factorComponentCount > static_cast<uint32_t>(factor->componentCount))
					{
						return false;
					}
					resolved.factorOffset = factor->offsetInBlock + source.factorComponent * static_cast<uint32_t>(sizeof(float));
				}
				resolved.textureChannel = source.textureChannel;
				resolved.uvSet = source.uvSet;
				resolved.factorComponentCount = source.factorComponentCount;
				resolved.constantScale[0] = source.constantScale.GetX();
				resolved.constantScale[1] = source.constantScale.GetY();
				resolved.constantScale[2] = source.constantScale.GetZ();
				resolved.vertexColor = source.vertexColor != 0;
				resolved.valid = true;
			}
		}

		// blob を保持してから view を張る(以後 _textures/_parameters/_sourceHash は自分の blob 内を指す)。
		AdoptProduct(std::move(ctx.payload));
		std::copy(std::begin(resolvedRtSources), std::end(resolvedRtSources), std::begin(_rtSources));
		_textures = *textures;
		_parameters = *parameters;
		_collections = *collections;
		_sourceHash = std::string_view{ reinterpret_cast<const char*>(sourceHash->data()), sourceHash->size() };
		// _blendMode はロード先頭のモード別契約で確定済み(chunk 検証がモードに依存するため)。
		_opacityMaskClipValue = product.opacityMaskClipValue;
		_twoSided = (product.flags & kMaterialProductFlagTwoSided) != 0;
		_usesSubsurface = (product.flags & kMaterialProductFlagUsesSubsurface) != 0;
		_resolveWritesSrgbBaseColor = (product.flags & kMaterialProductFlagResolveSrgbBaseColor) != 0;
		_translucencyAfterDof = (product.flags & kMaterialProductFlagTranslucencyAfterDof) != 0;
		_surfaceContextReads = product.surfaceContextReads;
		_subsurfaceProfile = product.subsurfaceProfile;
		_subsurfaceProfileOffset = subsurfaceProfileOffset;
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
		_hasSurfaceBakeShader = !_surfaceBakeShader.empty();
		return true;
	}
}
