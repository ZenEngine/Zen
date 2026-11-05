#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/Resource.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h> // wire 宣言をそのまま公開する(ミラー型を作らない)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace zen
{
	/**
	* レイトレースで読む値の所在を、パラメータブロック内のバイトオフセットへ解決したもの(MaterialProductRtSource から
	* ResMaterial::LoadProduct が作る。Docs/Design/RayTracing.md §2.1)。値 = テクスチャ項 × 動的係数 × constantScale。
	*/
	struct MaterialRtSource final
	{
		static constexpr uint32_t kNone{ 0xFFFFFFFFu };

		bool valid{ false };                // 形に合った(cook の status = 1)。false = RT はベースカラー = 灰 / マスク = 不透明
		uint32_t textureRefOffset{ kNone }; // テクスチャ参照欄(u32。下位 24bit = SRV / 上位 8bit = 動的サンプラ)の位置。kNone = テクスチャ項無し
		uint8_t textureChannel{ 0 };        // テクスチャの成分(マスク 0..3)
		uint8_t uvSet{ 0 };                 // 0 = UV0 / 1 = UV1
		uint32_t factorOffset{ kNone };     // 動的係数(float)の位置(先頭成分まで進めた値)。kNone = 動的係数無し
		uint8_t factorComponentCount{ 0 };  // 1 = スカラ / 3 = rgb
		float constantScale[3]{ 1.0f, 1.0f, 1.0f };
		bool vertexColor{ false };          // ヒット点の頂点カラーを掛ける(マスク = a / ベースカラー = rgb)
	};

	/**
	* マテリアル資産(Resource 層・純 CPU データ)。cook 済み .znasset(MATL product)から以下を復元する:
	*  - 生成 PS の DXIL(bulk)     … MaterialShaderCache が PSO 化する。空なら既定マテリアルで描く
	*  - パラメータブロック(bulk)  … 生成シェーダの GeneratedMaterialParams と同レイアウトのブロブ。
	*                                テクスチャ SRV の焼き込みと MaterialSystem 登録は**ブリッジ層**
	*                                (RenderIntegration の MaterialBindingCache)が行う(Engine は
	*                                Renderer を知らない。ここは未焼き込みの生バイトを保持するだけ)
	*  - 生成ソースハッシュ        … PSO 共有のキー(同一グラフ構造のマテリアルは PSO を共有)
	*  - テクスチャ参照            … `MaterialProductTexture`。解決・焼き込みはブリッジ層
	*
	* product blob は本 Res が保持し(`AdoptProduct`)、テクスチャ参照と sourceHash は **blob 内を指す view**
	* として公開する(コピーせず wire 宣言のミラー型も作らない = AssetSystemV2 §5 の Res 契約)。
	* 参照の妥当性(offsetInBlock がパラメータブロック内に収まるか)は `LoadProduct` が**全件検証**するため、
	* 消費側は範囲チェック無しで使ってよい。
	*/
	class ResMaterial final : public Resource
	{
	public:
		ZN_ASSET_TYPE(u8"Zen.Material");

		/** 生のパラメータブロックから資産を作る(palette/procedural 等・ファイル無し)。既定シェーダで描かれる。 */
		[[nodiscard]] ZNENGINE_API static ResMaterial FromParamBlock(const Guid& guid, Span<const std::byte> block);

		/**
		* **Dynamic Material Instance**(UE の UMaterialInstanceDynamic 相当。Docs/Design/DynamicMaterialInstance.md)を作る。
		* 親(cook 済み ResMaterial。Ready であること)のパラメータブロックと表をコピーし、DXIL は親のものを参照する
		* (PSO は SourceHash で共有 = 個体が増えても PSO は増えない)。親は TResourcePtr で生かす。
		* 値は SetScalarParameterValue 等で書き換え、世代(DynamicGeneration)が進む。描画側(MaterialBindingCache)が
		* 世代差分を見て登録済みブロックをその場で更新する。ResourceManager::AddProcedural で所有登録して使う。
		*/
		[[nodiscard]] ZNENGINE_API static ResMaterial CreateDynamicInstance(const ResMaterial* parent, const Guid& guid);

		//--- 根を持つマテリアル(Docs/Design/MaterialInstance.md)= cook 済みのマテリアルインスタンスと Dynamic Material Instance。
		//    表・SourceHash・DXIL は根(cook 済みの通常マテリアル。ピン済み)のものを使い、自分はパラメータブロックと
		//    テクスチャの上書きだけを持つ。 ---
		/** 根を持つか(cook 済みのインスタンス・動的インスタンス)。 */
		[[nodiscard]] bool HasInstanceRoot() const noexcept { return _dynamicParent.IsValid(); }
		/** 根(cook 済み ResMaterial。ピン済み)。根を持たなければ nullptr。 */
		[[nodiscard]] const ResMaterial* InstanceRoot() const noexcept
		{
			return static_cast<const ResMaterial*>(_dynamicParent.Get());
		}
		/** 根の identity(Guid)。根を持たなければ無効。 */
		[[nodiscard]] const Guid& InstanceRootId() const noexcept { return _dynamicParent.GetResourceId(); }

		/** cook 済みのマテリアルインスタンス(product の instanceRoot が有効)。ロード後、根へ結び付いて使える。 */
		[[nodiscard]] bool RequiresLink() const noexcept override { return _cookedRootId.IsValid(); }
		/** 根(Hard import の現世代)へ結び付け、根の既定ブロックへ上書きを適用する(MaterialInstance.md §2-4)。 */
		[[nodiscard]] ZNENGINE_API bool Link(ResourceLinkContext& context) override;

		//--- Dynamic Material Instance の API(UE の UMaterialInstanceDynamic と同名)。動的でない資産では全て false。
		//    名前はパラメータ表の name(表示名)。同一性は parameterId だが、UE と同じく名前で引く口を主にする。 ---
		/** 値を実行時に書き換えられる個体か(cook 済みのインスタンスは根を持つが動的ではない)。 */
		[[nodiscard]] bool IsDynamicInstance() const noexcept { return _dynamic; }
		/** 根(動的インスタンスの親。InstanceRoot と同じ)。動的でなければ nullptr。 */
		[[nodiscard]] const ResMaterial* DynamicParent() const noexcept { return _dynamic ? InstanceRoot() : nullptr; }
		/** 親の identity(Guid)。動的でなければ無効。 */
		[[nodiscard]] const Guid& DynamicParentId() const noexcept
		{
			static const Guid kNone{};
			return _dynamic ? InstanceRootId() : kNone;
		}
		/** 値の世代(Set / Clear / Copy / Interpolate で進む)。 */
		[[nodiscard]] uint32_t DynamicGeneration() const noexcept { return _dynamicGeneration; }
		ZNENGINE_API bool SetScalarParameterValue(StringView name, float value) noexcept;
		ZNENGINE_API bool SetVectorParameterValue(StringView name, const float* rgba) noexcept;
		ZNENGINE_API bool SetTextureParameterValue(StringView name, const Guid& texture) noexcept;
		[[nodiscard]] ZNENGINE_API bool GetScalarParameterValue(StringView name, float& outValue) const noexcept;
		[[nodiscard]] ZNENGINE_API bool GetVectorParameterValue(StringView name, float* outRgba) const noexcept;
		[[nodiscard]] ZNENGINE_API bool GetTextureParameterValue(StringView name, Guid& outTexture) const noexcept;
		/** 全ての上書きを捨てて親の値へ戻す。 */
		ZNENGINE_API bool ClearParameterValues() noexcept;
		/** 同じ親(SourceHash とブロック長が一致)の別インスタンスの値を写す。 */
		ZNENGINE_API bool CopyParameterOverrides(const ResMaterial& other) noexcept;
		/** a と b の全パラメータ(スカラ/ベクトル)を alpha で補間して自分へ書く(テクスチャは alpha<0.5 で a、以上で b)。 */
		ZNENGINE_API bool InterpolateParameters(const ResMaterial& a, const ResMaterial& b, float alpha) noexcept;
		/** i 番目のテクスチャ参照の実効 Guid(上書きがあればそれ、無ければ product の texture)。 */
		[[nodiscard]] ZNENGINE_API Guid EffectiveTexture(size_t index) const noexcept;


		/** cooked product(`MaterialProduct` blob + bulk)から立ち上げる(Open → 全参照検証 → bulk 束縛)。 */
		ZNENGINE_API bool LoadProduct(ResourceLoadContext& ctx) override;

		// --- residency: DXIL バイト列が CPU bulk(PSO 化後は Evict でき、ChunkRef から再取得できる)。
		// パラメータブロックは**残す**(数十〜数百 B。binding の再 Resolve = RegisterBlock に常時必要)。
		// 消費側(MaterialBindingCache)は「チャンクが存在するか」を Has*()(ロード時に確定するフラグ)で
		// 判定すること — バイト列の empty() は evict 後に偽陽性で「既定マテリアル/不透明縮退」へ倒れる。
		[[nodiscard]] bool SupportsBulkEviction() const override { return _fromProduct; }
		void EvictBulk() override
		{
			auto drop = [](std::vector<std::byte>& v) { v.clear(); v.shrink_to_fit(); };
			drop(_pixelShader);
			drop(_resolveShader);
			drop(_shadowShader);
			drop(_shadowDistanceShader);
			drop(_visBufferMaskShader);
			drop(_vertexShader);
			drop(_forwardShader);
			drop(_particleShader);
			drop(_surfaceBakeShader);
			_bulkEvicted = true;
		}
		[[nodiscard]] bool HasBulkResident() const override
		{
			return _dynamicParent.IsValid() ? InstanceRoot()->HasBulkResident() : !_bulkEvicted;
		}
		void AdoptBulk(Resource& fresh) override
		{
			// EnsureCpuBulk が decode した同 id の新インスタンスから DXIL だけ引き取る(メタ/表は不変)。
			if (fresh.TypeId() == kTypeId)
			{
				ResMaterial& other{ static_cast<ResMaterial&>(fresh) };
				_pixelShader = std::move(other._pixelShader);
				_resolveShader = std::move(other._resolveShader);
				_shadowShader = std::move(other._shadowShader);
				_shadowDistanceShader = std::move(other._shadowDistanceShader);
				_visBufferMaskShader = std::move(other._visBufferMaskShader);
				_vertexShader = std::move(other._vertexShader);
				_forwardShader = std::move(other._forwardShader);
				_particleShader = std::move(other._particleShader);
				_surfaceBakeShader = std::move(other._surfaceBakeShader);
				_bulkEvicted = false;
			}
		}

		// --- チャンクの**存在**(ロード時確定・evict 不変)。PSO 経路の分岐はこちらを使う。
		[[nodiscard]] bool HasPixelShader() const noexcept { return _hasPixelShader; }
		[[nodiscard]] bool HasResolveShader() const noexcept { return _hasResolveShader; }
		[[nodiscard]] bool HasShadowPixelShader() const noexcept { return _hasShadowShader; }
		[[nodiscard]] bool HasShadowDistancePixelShader() const noexcept { return _hasShadowDistanceShader; }
		[[nodiscard]] bool HasVisBufferMaskPixelShader() const noexcept { return _hasVisBufferMaskShader; }
		[[nodiscard]] bool HasForwardPixelShader() const noexcept { return _hasForwardShader; }
		[[nodiscard]] bool HasParticlePixelShader() const noexcept { return _hasParticleShader; }
		[[nodiscard]] bool HasSurfaceBakeShader() const noexcept { return _hasSurfaceBakeShader; }

		/** 生成 PS の DXIL(空なら既定マテリアルで描く)。動的インスタンスは親のバイト列。 */
		[[nodiscard]] Span<const std::byte> PixelShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->PixelShader(); }
			return Span<const std::byte>{ _pixelShader.data(), _pixelShader.size() };
		}

		/**
		* VisBuffer マテリアルリゾルブ用の生成 CS DXIL(VisBufferResolveComputeStage&lt;GeneratedMaterial&gt;)。
		* 空 = 旧 cook(v2 以前)。その場合このマテリアルのメッシュは VisBuffer 経路に乗らずレガシー描画。
		*/
		[[nodiscard]] Span<const std::byte> ResolveShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->ResolveShader(); }
			return Span<const std::byte>{ _resolveShader.data(), _resolveShader.size() };
		}

		/**
		* シャドウ深度用の生成 PS DXIL(マスク評価+discard のみ。Masked cook のみ存在)。
		* 空 = Opaque または旧 cook(その場合シャドウは共通の不透明 depth PSO で描かれる)。
		*/
		[[nodiscard]] Span<const std::byte> ShadowPixelShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->ShadowPixelShader(); }
			return Span<const std::byte>{ _shadowShader.data(), _shadowShader.size() };
		}

		/**
		* ポイントライト距離マップ用の生成 PS DXIL(マスク discard + 正規化距離出力。Masked cook のみ)。
		* 空 = Opaque または旧 cook(距離マップは共通 PSO で不透明扱い)。
		*/
		[[nodiscard]] Span<const std::byte> ShadowDistancePixelShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->ShadowDistancePixelShader(); }
			return Span<const std::byte>{ _shadowDistanceShader.data(), _shadowDistanceShader.size() };
		}

		/**
		* VisBuffer マスクラスタ用 PS(マスク評価+discard+payload 出力)DXIL。Masked のみ。
		* 空 = Opaque または旧 cook(メッシュレット経路に乗せずレガシー描画へフォールバック)。
		*/
		[[nodiscard]] Span<const std::byte> VisBufferMaskPixelShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->VisBufferMaskPixelShader(); }
			return Span<const std::byte>{ _visBufferMaskShader.data(), _visBufferMaskShader.size() };
		}

		/**
		* 生成 VS DXIL(MeshMaterialVertexStage&lt;GeneratedMaterial&gt; = WPO 適用の頂点 pull)。
		* 空 = WPO 無し(共有 VS で描く従来経路)。非空 = G-Buffer/シャドウ depth/距離マップの
		* per-material PSO がこの VS を使う(頂点オフセットを適用)。
		*/
		[[nodiscard]] Span<const std::byte> VertexShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->VertexShader(); }
			return Span<const std::byte>{ _vertexShader.data(), _vertexShader.size() };
		}

		/** WPO(頂点ステージ)を持つか(= 生成 VS チャンクの有無。ロード時確定・evict 不変)。 */
		[[nodiscard]] bool UsesVertexStage() const noexcept { return _hasVertexShader; }

		/**
		* 半透明 forward 用の生成 PS DXIL(Translucent/Additive のみ。モード別ロード契約で必須検証済み)。
		* premultiplied 契約: rgb は opacity 乗算済み・Additive は alpha=0(TranslucencyPass.md §3)。
		* Opaque/Masked は常に空。
		*/
		[[nodiscard]] Span<const std::byte> ForwardPixelShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->ForwardPixelShader(); }
			return Span<const std::byte>{ _forwardShader.data(), _forwardShader.size() };
		}

		/**
		* エフェクトの粒用の生成 PS DXIL(Translucent/Additive のみ・任意)。空 = 粒はこのマテリアルで描けない
		* (旧 cooked など。エフェクト側が組み込みスプライトへ倒す)。
		*/
		[[nodiscard]] Span<const std::byte> ParticlePixelShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->ParticlePixelShader(); }
			return Span<const std::byte>{ _particleShader.data(), _particleShader.size() };
		}

		/**
		* レイトレのヒット面を UV 空間に焼く CS の DXIL(Docs/Design/RtSurfaceBake.md。全ブレンドモード・任意)。
		* 空 = 焼かない(旧 cooked・コンパイル失敗。RT は rtSources の解析の値のまま)。動的インスタンスは親のバイト列。
		*/
		[[nodiscard]] Span<const std::byte> SurfaceBakeShader() const
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->SurfaceBakeShader(); }
			return Span<const std::byte>{ _surfaceBakeShader.data(), _surfaceBakeShader.size() };
		}

		/** グラフが読む画素の文脈(kMaterialSurfaceRead* の組)。焼きでは中立の値になる = 近似(RtSurfaceBake.md §5)。 */
		[[nodiscard]] uint8_t SurfaceContextReads() const noexcept { return _surfaceContextReads; }

		/** 半透明(Translucent/Additive)か。true なら G-Buffer 系 PS は不在で forward PS が必須。 */
		[[nodiscard]] bool IsTranslucent() const noexcept
		{
			return _blendMode == MaterialBlendMode::Translucent || _blendMode == MaterialBlendMode::Additive;
		}

		/** SingleLayerWater(水マテリアル)か。chunk 構成は半透明と同じ forward-only。
		* OceanComponent のマテリアル参照からのみ消費される(通常メッシュでは診断マゼンタ)。 */
		[[nodiscard]] bool IsWater() const noexcept
		{
			return _blendMode == MaterialBlendMode::SingleLayerWater;
		}

		/** デカール(Docs/Design/Decal.md)か。chunk 構成は半透明と同じ forward-only(forward chunk = デカールの PS)。
		* DecalComponent のマテリアル参照からのみ消費される(メッシュには描かれない)。 */
		[[nodiscard]] bool IsDecal() const noexcept
		{
			return _blendMode == MaterialBlendMode::Decal;
		}

		/** 生成ソースのハッシュ(PSO 共有キー。blob 内 view)。既定マテリアルは空。 */
		[[nodiscard]] std::string_view SourceHash() const noexcept { return _sourceHash; }

		/** パラメータブロック(**テクスチャ SRV 未焼き込み**の生バイト)。焼き込み+登録はブリッジ層。 */
		[[nodiscard]] Span<const std::byte> ParamBlock() const
		{
			return Span<const std::byte>{ _paramBlock.data(), _paramBlock.size() };
		}

		/**
		* テクスチャ参照(SRV 焼き込み+後着 RegisterAssetPath 時の逆引き detach に使う)。
		* blob 内 view。`offsetInBlock + 4 <= ParamBlock().size()` は検証済み。
		*/
		[[nodiscard]] Span<const MaterialProductTexture> Textures() const noexcept { return _textures; }

		/**
		* パラメータ表(Guid → パラメータブロック内位置)。**同一性は parameterId**で、name は
		* 名前引きのための副索引にすぎない(オーサリング側のリネームは parameterId を変えない)。
		* マテリアルインスタンスはこの表を引いて override 値を offsetInBlock へ書く。
		* blob 内 view。`offsetInBlock + componentCount * 4 <= ParamBlock().size()` は検証済み。
		*/
		[[nodiscard]] Span<const MaterialProductParameter> Parameters() const noexcept { return _parameters; }
		/**
		* Material Parameter Collection の参照表(MaterialParameterCollection.md)。blob 内 view。
		* `offsetInBlock + 4 <= ParamBlock().size()` と parameterName の参照は検証済み。
		*/
		[[nodiscard]] Span<const MaterialProductCollectionRef> Collections() const noexcept { return _collections; }

		/**
		* ブレンドモード。Masked のときは生成 PS に discard(opacityMask &lt; clip)が焼き込み済みで、
		* G-Buffer 描画は Opaque と同じ PSO/ステートのまま正しくマスクされる。生成 PS を使わない
		* 経路(シャドウ depth 等)がマスクを再現するための判定材料(現状シャドウは不透明扱い)。
		*/
		[[nodiscard]] MaterialBlendMode BlendMode() const noexcept { return _blendMode; }

		/**
		* マスクしきい値(cook 済みの現在値。インスタンスの override 反映済み)。生成 PS 自体は
		* パラメータブロック経由で読むため、これは生成 PS を使わない経路と診断表示のための複製。
		*/
		[[nodiscard]] float OpacityMaskClipValue() const noexcept { return _opacityMaskClipValue; }

		/** 両面マテリアル(product flags bit0)。raster PSO は cull None、VisBuffer は両面バケットで描く。 */
		[[nodiscard]] bool TwoSided() const noexcept { return _twoSided; }

		/**
		* 肌の拡散の分離が要るマテリアル(product flags bit1。Shading Model が Subsurface 系で有効)。シーンにこれが 1 つも
		* 無ければ、ライティングは分離バッファを作らず SSS パスも積まない(SubsurfaceScattering.md §8.2)。
		*/
		[[nodiscard]] bool UsesSubsurface() const noexcept { return _usesSubsurface; }

		/** VisBuffer のリゾルブがベースカラーを sRGB へ符号化して書く(product flags bit2)。false = 旧 cooked のリゾルブ(線形で書く = 使えない)。 */
		[[nodiscard]] bool ResolveWritesSrgbBaseColor() const noexcept { return _resolveWritesSrgbBaseColor; }

		/**
		* 半透明を DOF / モーションブラーの後に合成する(product flags bit3。分離半透明。TranslucencyPass.md §10)。
		* 半透明(IsTranslucent)のときだけ意味を持つ。ランタイムは別の層へ描く PSO(alpha = 透過率を蓄積)と TranslucentAfterDof リストを選ぶ。
		*/
		[[nodiscard]] bool TranslucencyAfterDof() const noexcept { return _translucencyAfterDof; }

		/** プロファイルの枠番号の欄が無いときの SubsurfaceProfileOffset の値。 */
		static constexpr uint32_t kNoSubsurfaceProfileOffset{ 0xFFFFFFFFu };

		/**
		* サブサーフェスのプロファイル資産(Shading Model = SubsurfaceProfile。無効 = 未指定 = 既定のプロファイル)。
		* ここは参照を持つだけ。枠番号はシーンごとの表で決まるので、結線側(MaterialBindingCache)がブロックの**コピー**の
		* SubsurfaceProfileOffset の位置へ書く(このリソースのブロックはシーン間で共有される不変データ)。
		*/
		[[nodiscard]] const Guid& SubsurfaceProfile() const noexcept { return _subsurfaceProfile; }
		/** パラメータブロック内の枠番号の欄(u32)の位置。欄なし = kNoSubsurfaceProfileOffset。ロード時に範囲を検証済み。 */
		[[nodiscard]] uint32_t SubsurfaceProfileOffset() const noexcept { return _subsurfaceProfileOffset; }

		/**
		* レイトレースで読む値の所在(index = kMaterialRtSourceBaseColor / Opacity / ClipValue)。オフセットはパラメータブロック内で、
		* ロード時に範囲を検証済み(インスタンス・Dynamic Material Instance は親と同じ表 = 同じ所在)。
		*/
		[[nodiscard]] const MaterialRtSource& RtSource(uint32_t index) const noexcept { return _rtSources[index]; }

		/**
		* 要素内 name(`Textures()`/`Parameters()` の StringRef)を引く。参照は `LoadProduct` が
		* 全件検証済みなので無検査の直読み(契約: 検証はロード時 1 回・以後は view)。
		* 手続き生成(FromParamBlock)の資産は表が空なので呼ばれない。
		*/
		[[nodiscard]] std::u8string_view Name(const ProductStringRef& name) const noexcept
		{
			if (_dynamicParent.IsValid()) { return InstanceRoot()->Name(name); } // 表は親の blob 内 view
			return std::u8string_view{
				reinterpret_cast<const char8_t*>(ProductBytes().data() + name.offset), name.length };
		}

	private:
		std::vector<std::byte> _pixelShader{};   // bulk チャンク
		std::vector<std::byte> _resolveShader{}; // bulk チャンク
		std::vector<std::byte> _shadowShader{};         // bulk チャンク(Masked のみ)
		std::vector<std::byte> _shadowDistanceShader{}; // bulk チャンク(Masked のみ)
		std::vector<std::byte> _visBufferMaskShader{};  // bulk チャンク(Masked のみ)
		std::vector<std::byte> _vertexShader{};         // bulk チャンク(WPO のみ。生成 VS)
		std::vector<std::byte> _forwardShader{};        // bulk チャンク(Translucent/Additive のみ)
		std::vector<std::byte> _particleShader{};       // bulk チャンク(Translucent/Additive のみ・任意。エフェクトの粒用)
		std::vector<std::byte> _surfaceBakeShader{};    // bulk チャンク(全モード・任意。RT のヒット面の焼き)
		std::vector<std::byte> _paramBlock{};    // bulk チャンク
		Span<const MaterialProductTexture> _textures{};     // product blob 内 view(検証済み)
		Span<const MaterialProductParameter> _parameters{}; // product blob 内 view(検証済み)
		Span<const MaterialProductCollectionRef> _collections{}; // product blob 内 view(検証済み。無し = 空)
		std::string_view _sourceHash{};                     // product blob 内 view
		MaterialBlendMode _blendMode{ MaterialBlendMode::Opaque };
		float _opacityMaskClipValue{ 0.3333f };
		bool _twoSided{ false };
		bool _usesSubsurface{ false };
		bool _resolveWritesSrgbBaseColor{ false };
		bool _translucencyAfterDof{ false };
		Guid _subsurfaceProfile{};
		uint32_t _subsurfaceProfileOffset{ kNoSubsurfaceProfileOffset };
		Guid _cookedSubsurfaceProfile{}; // cook 済みインスタンスのプロファイルの上書き(無効 = 根の指定のまま。Link で適用)
		MaterialRtSource _rtSources[kMaterialRtSourceCount]{}; // レイトレースの所在(LoadProduct で解決。無い / 旧 cooked は全部 invalid)
		// チャンク存在フラグ(LoadProduct で確定。バイト列の empty() と違い evict で変わらない)。
		bool _fromProduct{ false }; // FromParamBlock(bulk 無し)は eviction 対象外
		bool _bulkEvicted{ false };
		bool _hasPixelShader{ false };
		bool _hasResolveShader{ false };
		bool _hasShadowShader{ false };
		bool _hasShadowDistanceShader{ false };
		bool _hasVisBufferMaskShader{ false };
		bool _hasVertexShader{ false };
		bool _hasForwardShader{ false };
		bool _hasParticleShader{ false };
		bool _hasSurfaceBakeShader{ false };
		uint8_t _surfaceContextReads{ 0 }; // kMaterialSurfaceRead*(product。旧 cooked は 0)
		// 根を持つマテリアル(cook 済みのインスタンス・動的インスタンス。MaterialInstance.md / DynamicMaterialInstance.md):
		// 根(表/DXIL の持ち主・生かす)、テクスチャ上書き(Textures() と同じ並び)、値の世代。
		ResourcePin _dynamicParent{}; // 根。同型の参照なので TResourcePtr<ResMaterial>(完全型要求)は使えない
		/** テクスチャ上書き 1 欄。overridden = 上書きあり(texture が無効 = 明示的な解除 = 欠落用の既定)、false = 根を継承。 */
		struct TextureOverrideSlot final
		{
			Guid texture{};
			bool overridden{ false };
		};
		std::vector<TextureOverrideSlot> _textureOverrides{};
		uint32_t _dynamicGeneration{ 1 };
		bool _dynamic{ false }; // 値を実行時に書き換えられる個体(CreateDynamicInstance)
		// 動的インスタンスの ClearParameterValues の戻り先(作った元の直近の cook 済みの値。cook 済みのインスタンスから作れば、その値)。
		std::vector<std::byte> _dynamicBaselineBlock{};
		std::vector<TextureOverrideSlot> _dynamicBaselineTextures{};
		// cook 済みのインスタンスの product(結び付けで使う。blob 内 view)。根の Guid が有効 = インスタンス。
		Guid _cookedRootId{};
		Span<const MaterialProductValueOverride> _cookedValueOverrides{};
		Span<const MaterialProductTextureOverride> _cookedTextureOverrides{};

		/** 根の表・SourceHash・フラグを共有し、根をピンで生かす(値は呼び手が決める)。動的インスタンスと cook 済みの共通手順。 */
		void AdoptRoot(const ResMaterial& root);
		[[nodiscard]] const MaterialProductParameter* FindParameter(StringView name) const noexcept;
		[[nodiscard]] const MaterialProductTexture* FindTexture(StringView name, size_t& outIndex) const noexcept;
	};
}
