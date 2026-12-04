#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>

namespace zen
{
	/**
	* マテリアル product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(schema.json から生成される MaterialProductWriter)、読み手は ResMaterial
	* (ProductView::Open + 固定オフセット直読み)。レイアウト変更 = ProductVersion が変わり
	* 旧 cooked は Open 失敗 → 再 cook(migration は存在しない)。
	*
	* 実体データ(パラメータブロック / PS DXIL)は blob に埋めず bulk チャンク参照(u32 の BulkIndex 行番号)。
	*/
	/**
	* スカラ/ベクタパラメータ 1 件の記述。**同一性は parameterId(Guid)**で、name は表示名 =
	* 名前引き API(script の SetScalar("Roughness", x) 等)のための副索引にすぎない。
	* オーサリング側でパラメータをリネームしても parameterId は動かないので、マテリアル
	* インスタンスの override は parameterId でキーすれば修復処理なしにリネームへ耐える。
	*
	* offsetInBlock はパラメータブロック(GeneratedMaterialParams と同レイアウト)内の位置で、
	* インスタンスはここへ上書き値を書く = 親と同じ DXIL/PSO をそのまま共有できる。
	*/
	ZNSTRUCT(Product)
	struct MaterialProductParameter final
	{
		/** パラメータの永続的な同一性(オーサリング側ノードの ParameterId)。リネーム不変。 */
		ZNPROPERTY()
		Guid parameterId{};

		/** 表示名(同一性ではない。名前引きの副索引・診断表示用)。 */
		ZNPROPERTY()
		ProductStringRef name{};

		/** パラメータブロック内のバイトオフセット。 */
		ZNPROPERTY()
		uint32_t offsetInBlock{ 0 };

		/** 成分数(float=1 / float2=2 / float3=3 / float4=4)。 */
		ZNPROPERTY()
		uint32_t componentCount{ 0 };
	};

	ZNSTRUCT(Product)
	struct MaterialProductTexture final
	{
		/** パラメータブロック内のバイトオフセット(bindless SRV index を焼き込む u32 欄の位置)。 */
		ZNPROPERTY()
		uint32_t offsetInBlock{ 0 };

		/** 参照テクスチャの identity(ブリッジ層が SRV へ解決する)。 */
		ZNPROPERTY()
		Guid texture{};

		/** テクスチャパラメータの永続的な同一性。リネーム不変(スカラと同じ規約)。 */
		ZNPROPERTY()
		Guid parameterId{};

		/** 表示名(同一性ではない。名前引きの副索引・診断表示用)。 */
		ZNPROPERTY()
		ProductStringRef name{};

		/**
		* per-sample のアドレスモード override(0=Inherit/1=Wrap/2=Clamp/3=Mirror)。
		* Inherit は「テクスチャアセット既定(ResTexture::AddressMode)に従う」。解決はランタイムの
		* bind 時(MaterialBindingCache)— cook はテクスチャ asset の中身を読まない(Reference 依存の
		* まま。AssetSystemV2 §6)。実効値は動的サンプラ(SamplerCache)の bindless index として
		* パラメータブロックの参照欄上位 8bit(24..31。ZnRenderer/MaterialTextureRef.h)へパックされ、
		* 生成 Slang/SourceHash は不変 = PSO を動かさない。
		*/
		ZNPROPERTY()
		uint8_t addressOverride{ 0 };

		/**
		* テクスチャ欄の役割(MaterialTextureKind: 0=Color / 1=Linear / 2=Normal)。未指定・読み込み中・未解決のあいだ
		* ランタイムが代わりに結線する既定テクスチャを決める(MaterialBindingCache。Color=灰/欠落はマゼンタ、
		* Linear=灰、Normal=平らな法線)。cook がグラフから確定する(Texture Sample ノードの明示指定、Auto なら
		* Output.Normal へ届くものを Normal)。
		*/
		ZNPROPERTY()
		uint8_t kind{ 0 };

		/**
		* V 軸のアドレスモード override(0 = U と同じ = addressOverride の実効値 / 1=Wrap / 2=Clamp / 3=Mirror)。
		* glTF の wrapS ≠ wrapT(TextureSettingsTest)を表す。0 = U と同じ(既定 = 従来の U/V 共通)。欄の追加で product の
		* 版(kVersion)が変わるので、旧版の product は版の不一致で読み込みを拒否され再 cook される(互換読みはしない)。
		* 解決は addressOverride と同じくランタイムの bind 時。
		*/
		ZNPROPERTY()
		uint8_t addressOverrideV{ 0 };

		/**
		* フィルタ override(0 = Inherit = Linear + r.Material.MaxAnisotropy / 1 = Linear(異方性なし)/ 2 = Nearest(Point・mip も最近傍)/
		* 3 = Nearest で mip 0 だけ(glTF の min = NEAREST))。
		* glTF の NEAREST。値はサンプラ記述へ落ちるだけ = 生成 Slang/SourceHash/PSO は不変。
		*/
		ZNPROPERTY()
		uint8_t filterOverride{ 0 };

		/**
		* 欄のテクスチャの次元(MaterialTextureDimension: 0 = 2D / 1 = キューブ)。ランタイムはこれで資源の型
		* (ResTexture / ResTextureCube)と既定テクスチャ(2D / キューブ)を選ぶ。シェーダは生成コードの関数
		* (sampleBindless2D* / sampleBindlessCube*)で次元を決め打ちするので、ここと食い違うと誤った型の SRV を読む。
		*/
		ZNPROPERTY()
		uint8_t dimension{ 0 };

		/**
		* このテクスチャを読む UV の出どころ(kMaterialTextureUvSet* の和。同じテクスチャを複数の UV で読めば全部が立つ)。
		* テクスチャストリーミングの見積もりが、メッシュの UV0 / UV1 のどちらの密度を使うかをこれで決める(UV1 がライトマップ用で
		* 潰れた面を持つメッシュでも、UV0 で読むテクスチャの要求が UV1 の密度に引っ張られない)。0 = 不明(両方を満たす側に倒す)。
		*/
		ZNPROPERTY()
		uint8_t uvSetMask{ 0 };

		/**
		* このテクスチャを読む UV に掛かっている倍率(タイリング。メッシュの UV の 1 単位の中でテクスチャが何回繰り返すか)の定数の部分。
		* マテリアルのコンパイラが UV の式(TexCoord × 定数 / パラメータ)から求める。分からない式は 1。同じテクスチャを複数の倍率で
		* 読むときは一番小さい倍率(= 一番大きく写る読み方)。テクスチャストリーミングの見積もりが、メッシュの UV 密度にこれを掛ける
		* (4 倍にタイリングしたテクスチャは画面上で 1/4 の大きさに写る = 2 段粗い mip で足りる)。
		*/
		ZNPROPERTY()
		float uvScale{ 1.0f };

		/**
		* 倍率に掛かるスカラのパラメータ 1 つの、パラメータブロックの中の位置(float。0xFFFFFFFF = 無い)。実効の倍率 =
		* uvScale × |ブロックのその値|。インスタンスが値を上書きしても、焼いたブロックから読むので追従する。
		*/
		ZNPROPERTY()
		uint32_t uvScaleParamOffset{ 0xFFFFFFFFu };
	};

	/** MaterialProductTexture::uvSetMask のビット(wire)。C# の MaterialTextureUvSet と一致させる。 */
	inline constexpr uint8_t kMaterialTextureUvSet0{ 1 };
	inline constexpr uint8_t kMaterialTextureUvSet1{ 2 };
	/** メッシュの UV から作っていない座標(ワールド位置など)。密度は分からない。 */
	inline constexpr uint8_t kMaterialTextureUvSetOther{ 4 };

	/** MaterialProductTexture::dimension の値(wire)。C# の MaterialTextureDimension と一致させる。 */
	enum class MaterialTextureDimension : uint8_t
	{
		Texture2D = 0,
		Cube = 1,
	};

	/** MaterialProductTexture::kind の値(wire)。C# の MaterialTextureKind と一致させる。 */
	enum class MaterialTextureKind : uint8_t
	{
		Color = 0,
		Linear = 1,
		Normal = 2,
	};

	/**
	* Material Parameter Collection の参照 1 本(Docs/Design/MaterialParameterCollection.md)。
	* パラメータブロックの u32 欄(offsetInBlock)へ、ブリッジ層が「コレクションバッファの bindless SRV +
	* レジスタ index」(ZnRenderer/MaterialCollectionBuffer.h のパック)を焼き込む。コレクションは Hard import。
	* parameterName でコレクション内のパラメータを引く(コレクション側で名前が消えていれば未解決 = 0 で描く)。
	*/
	ZNSTRUCT(Product)
	struct MaterialProductCollectionRef final
	{
		ZNPROPERTY()
		uint32_t offsetInBlock{ 0 };
		ZNPROPERTY()
		Guid collection{};
		ZNPROPERTY()
		ProductStringRef parameterName{};
	};

	/**
	* ブレンドモード(wire は u8)。Masked のマスク評価はテンプレート側(alphaTestPasses)で行う:
	* G-Buffer/シャドウ PS は discard、VisBuffer 経路はマスクラスタ PS が discard(リゾルブは
	* 可視性確定済みのため評価しない)。ランタイムはこの値で「マスク付きか」を知る。
	*
	* Translucent/Additive は半透明 forward 経路(TranslucencyPass.md): G-Buffer には描かず、
	* cook は forwardShaderChunk(Field 13)だけを焼く。両者の PSO 差は無い(premultiplied 統一 =
	* PS が rgb に opacity を乗算済みで出力し、Additive は alpha に 0 を出すだけ)。
	*/
	enum class MaterialBlendMode : uint8_t
	{
		Opaque = 0,
		Masked = 1,
		Translucent = 2,
		Additive = 3,
		/** SingleLayerWater(海洋の水マテリアル)。forward chunk に水テンプレート PS が焼かれ、
		* OceanComponent のマテリアル参照からのみ消費される(通常メッシュに貼ると診断マゼンタ)。 */
		SingleLayerWater = 4,
		/** デカール(Docs/Design/Decal.md)。forward chunk にデカールの PS(DecalMaterialPixelStage)が焼かれ、
		* DecalComponent のマテリアル参照からのみ消費される(メッシュには描かれない)。 */
		Decal = 5,
	};

	/**
	* レイトレースで読む値(ベースカラー / マスク)の所在。生成 PS はレイから実行できないので、cook が式の「形」を解析し、
	* **テクスチャ(高々 1 つ)× 動的係数(高々 1 つ)× 定数倍率** の形に合ったときだけ status = 1 で所在を記録する
	* (Docs/Design/RayTracing.md §2.1)。値はコピーせず、ランタイムがパラメータブロックの所在から読む = インスタンスの override・
	* Dynamic Material Instance・既定テクスチャの差し替えがそのまま効く。
	*/
	ZNSTRUCT(Product)
	struct MaterialProductRtSource final
	{
		/** 0 = 形に合わない(RT はベースカラー = 灰、マスク = 不透明として扱う)/ 1 = 合った。 */
		ZNPROPERTY()
		uint8_t status{ 0 };
		/** テクスチャ表(MaterialProduct::textures)の index。0xFF = テクスチャ項無し(= 1)。 */
		ZNPROPERTY()
		uint8_t textureIndex{ 0xFF };
		/** テクスチャの成分(マスク: 0..3 = r/g/b/a。ベースカラーは rgb 固定で 0)。 */
		ZNPROPERTY()
		uint8_t textureChannel{ 0 };
		/** サンプルする UV(0 = UV0 / 1 = UV1)。 */
		ZNPROPERTY()
		uint8_t uvSet{ 0 };
		/** 動的係数のパラメータ(MaterialProductParameter::parameterId)。空 = 動的係数無し(= 1)。 */
		ZNPROPERTY()
		Guid factorParameterId{};
		/** 動的係数として読む先頭成分(パラメータのベクトル内 0..3)。 */
		ZNPROPERTY()
		uint8_t factorComponent{ 0 };
		/** 読む成分数(1 = スカラ。ベースカラーでは rgb へブロードキャスト / 3 = rgb)。0 = 動的係数無し。 */
		ZNPROPERTY()
		uint8_t factorComponentCount{ 0 };
		/** 定数項の積(マスクは x だけ使う)。 */
		ZNPROPERTY()
		Vector3f constantScale{ 1.0f, 1.0f, 1.0f };
		/**
		* 1 = ヒット点の頂点カラーを掛ける(マスク = color0.a / ベースカラー = color0.rgb。glTF の取り込みの COLOR_0)。
		* しきい値では 0 が必須。
		*/
		ZNPROPERTY()
		uint8_t vertexColor{ 0 };
	};

	/**
	* マテリアルインスタンスの値の上書き 1 件(Docs/Design/MaterialInstance.md §1)。根のパラメータ表を parameterId で引き、
	* 根の既定ブロックの写しへ componentCount 成分を書く(根から消えた ID・成分数の違いは警告して飛ばす)。
	*/
	ZNSTRUCT(Product)
	struct MaterialProductValueOverride final
	{
		ZNPROPERTY()
		Guid parameterId{};
		ZNPROPERTY()
		uint8_t componentCount{ 0 };
		ZNPROPERTY()
		float x{ 0.0f };
		ZNPROPERTY()
		float y{ 0.0f };
		ZNPROPERTY()
		float z{ 0.0f };
		ZNPROPERTY()
		float w{ 0.0f };
	};

	/**
	* マテリアルインスタンスのテクスチャの上書き 1 件。**行がある = 上書き**(texture が無効 = 明示的な解除 = 欠落用の既定テクスチャ)、
	* 行が無い = 根の値を継承。上書き先のテクスチャは MI の Hard import(根が今も使っているかに関係なく必須。MaterialInstance.md §1)。
	*/
	ZNSTRUCT(Product)
	struct MaterialProductTextureOverride final
	{
		ZNPROPERTY()
		Guid parameterId{};
		ZNPROPERTY()
		Guid texture{};
	};

	// CsWriter: 書き手は C#(MaterialCooker → 生成 MaterialProductWriter)。span 要素
	// (MaterialProductTexture)は root の参照から自動同梱される。
	ZNSTRUCT(Product, CsWriter)
	struct MaterialProduct final
	{
		/** 生成ソースのハッシュ(PSO 共有キー。同一グラフ構造 = 同一ハッシュ = PSO 共有)。 */
		ZNPROPERTY()
		ProductStringRef sourceHash{};

		/** パラメータブロック(GeneratedMaterialParams と同レイアウト・既定値焼き込み済み)の bulk チャンク。 */
		ZNPROPERTY()
		uint32_t paramBlockChunk{ 0 };

		/** 生成 PS DXIL(G-Buffer 直描き)の bulk チャンク。 */
		ZNPROPERTY()
		uint32_t pixelShaderChunk{ 0 };

		/** VisBuffer マテリアルリゾルブ用 CS DXIL(VisBufferResolveComputeStage。バケット毎 DispatchIndirect)の bulk チャンク。 */
		ZNPROPERTY()
		uint32_t resolveShaderChunk{ 0 };

		/** パラメータブロック内のテクスチャ参照表。 */
		ZNPROPERTY()
		ProductSpan<MaterialProductTexture> textures{};

		/**
		* パラメータ表(Guid → ブロック内位置)。マテリアルインスタンスの override 解決と、
		* 名前引き API の name → parameterId 解決に使う。並びはパラメータブロックの宣言順。
		*/
		ZNPROPERTY()
		ProductSpan<MaterialProductParameter> parameters{};

		/** ブレンドモード(MaterialBlendMode の u8。0=Opaque / 1=Masked)。旧 cooked は再 cook で供給。 */
		ZNPROPERTY()
		uint8_t blendMode{ 0 };

		/**
		* マスクのしきい値(この cooked の現在値。インスタンス cook では override 反映済み)。
		* 生成 PS はこの値を**焼き込まず**パラメータブロック経由で読む(表の
		* "OpacityMaskClipValue" 行 = well-known parameterId)。ここは生成 PS を使わない
		* 経路(シャドウ等)とツール表示のための複製。
		*/
		ZNPROPERTY()
		float opacityMaskClipValue{ 0.3333f };

		/**
		* シャドウ深度用 PS(MeshMaterialShadowPixelStage&lt;GeneratedMaterial&gt; = マスク評価+discard のみ)
		* の bulk チャンク。**Masked のときだけ**存在し、Opaque は 0xFFFFFFFF(範囲外=無し。
		* Opaque の bulk 構成は従来どおり 3 本のまま)。
		*/
		ZNPROPERTY()
		uint32_t shadowShaderChunk{ 0xFFFFFFFFu };

		/**
		* ポイントライト距離マップ用 PS(MeshMaterialShadowDistancePixelStage = マスク discard +
		* 正規化距離出力)の bulk チャンク。**Masked のときだけ**存在し、Opaque は 0xFFFFFFFF。
		*/
		ZNPROPERTY()
		uint32_t shadowDistanceShaderChunk{ 0xFFFFFFFFu };

		/**
		* VisBuffer マスクラスタ用 PS(VisBufferMaskPixelStage&lt;GeneratedMaterial&gt; = マスク評価+
		* discard + payload 出力)の bulk チャンク。**Masked のときだけ**存在し、Opaque は 0xFFFFFFFF。
		* エンジン MS(MsVisBufferRasterMasked)と対のメッシュ PSO になる(MaterialShaderCache)。
		*/
		ZNPROPERTY()
		uint32_t visBufferMaskShaderChunk{ 0xFFFFFFFFu };

		/**
		* 生成 VS(MeshMaterialVertexStage&lt;GeneratedMaterial&gt; = WPO 適用の頂点 pull)の bulk チャンク。
		* **usesVertexStage(Position Offset 接続)のときだけ**存在し、無しは 0xFFFFFFFF。
		* G-Buffer / シャドウ depth / 距離マップの per-material PSO が共有する(b1 = viewProj 差し替え規約は
		* 共有 VS と同じ)。存在 = 「このマテリアルは WPO を持つ」の判定にも使う(ResMaterial)。
		*/
		ZNPROPERTY()
		uint32_t vertexShaderChunk{ 0xFFFFFFFFu };

		/**
		* 半透明 forward 用 PS(MeshMaterialForwardPixelStage&lt;GeneratedMaterial&gt; = HDR color+alpha 出力。
		* premultiplied 契約: rgb は opacity 乗算済み・Additive は alpha=0)の bulk チャンク。
		* **Translucent/Additive のときだけ**存在し(モード別ロード契約: このモードでは
		* pixelShaderChunk 側が不在)、Opaque/Masked は 0xFFFFFFFF。
		*/
		ZNPROPERTY()
		uint32_t forwardShaderChunk{ 0xFFFFFFFFu };

		/**
		* マテリアルフラグ(bit 集合。Foliage.md M1)。bit0 = TwoSided(裏面も描く: raster PSO は cull None、
		* VisBuffer は両面バケットの別 dispatch、法線は裏面で視線側へ反転)。旧 cooked は再 cook で供給(0 = 片面)。
		* bit1 = UsesSubsurface(肌の拡散を分離する描画が要る = Shading Model が Subsurface 系で有効。SubsurfaceScattering.md §8.2)。
		* bit2 = ResolveSrgbBaseColor(VisBuffer のリゾルブがベースカラーを sRGB へ符号化して書く。無い = 旧 cooked のリゾルブ = 使わない)。
		* シェーディングモデルの列挙値は載せない(画素の印でしか区別しない)。これは「分離バッファが要るか」という描画側の要求だけ。
		*/
		ZNPROPERTY()
		uint8_t flags{ 0 };

		/**
		* エフェクトの粒用 PS(EffectParticleMaterialPixelStage&lt;GeneratedMaterial&gt;。Passes/EffectSprite の
		* VsEffectSprite と組む。EffectSystem.md §3-2)の bulk チャンク。**Translucent/Additive のときだけ**存在し、
		* それ以外と旧 cooked は 0xFFFFFFFF(= 粒はこのマテリアルで描けない → 組み込みスプライトへ倒す)。
		*/
		ZNPROPERTY()
		uint32_t particleShaderChunk{ 0xFFFFFFFFu };

		/** パラメータブロック内の Material Parameter Collection 参照表(無し = 空)。 */
		ZNPROPERTY()
		ProductSpan<MaterialProductCollectionRef> collections{};

		/**
		* レイトレースで読む値の所在(Docs/Design/RayTracing.md §2.1)。要素は kMaterialRtSourceCount 個で、
		* [kMaterialRtSourceBaseColor] = BaseColor 式、[kMaterialRtSourceOpacity] = OpacityMask 式、[kMaterialRtSourceClipValue] =
		* マスクのしきい値(well-known パラメータ "OpacityMaskClipValue" を動的係数とする所在)。後ろ 2 つは Masked 以外 status = 0。
		* (C# の product writer がルートの値埋め構造体を書けないので span で持つ。)
		*/
		ZNPROPERTY()
		ProductSpan<MaterialProductRtSource> rtSources{};

		/**
		* マテリアルインスタンスの根(Docs/Design/MaterialInstance.md)。**有効 = この product はインスタンス**:
		* シェーダの chunk・表・ブロックを持たず(Field 1〜17 は使わない)、ランタイムが根(Hard import)へ結び付けて
		* 根の表・シェーダを共有し、根の既定ブロックへ下の上書きを適用する。無効 = 通常のマテリアル。
		*/
		ZNPROPERTY()
		Guid instanceRoot{};

		/** インスタンスの値の上書き(parameterId で根の表を引く)。通常のマテリアルは空。 */
		ZNPROPERTY()
		ProductSpan<MaterialProductValueOverride> valueOverrides{};

		/** インスタンスのテクスチャの上書き(行がある = 上書き。無効 Guid = 明示的な解除)。通常のマテリアルは空。 */
		ZNPROPERTY()
		ProductSpan<MaterialProductTextureOverride> textureOverrides{};

		/**
		* サブサーフェスのプロファイル資産(Shading Model = SubsurfaceProfile。Docs/Design/SubsurfaceScattering.md §8.1)。
		* 無効 = 未指定(既定のプロファイル = 枠 0)。プロファイルは Hard import。ResMaterial は参照を持つだけで、
		* 枠番号への解決はシーン側の結線(MaterialBindingCache がブロックのコピーへ書く)が行う。
		*/
		ZNPROPERTY()
		Guid subsurfaceProfile{};

		/**
		* パラメータブロック内の「プロファイルの枠番号」の欄(u32)の位置 **+ 1**。0 = 欄なし(SubsurfaceProfile 以外)。
		* +1 で持つのは、書き手が設定を忘れた product(C# の生成 Writer の既定は 0)を「欄なし」として読むため
		* (位置そのものを持つと、既定の 0 が「ブロックの先頭に欄がある」になり、結線が先頭のパラメータを上書きする)。
		* 欄の既定値は 0(既定のプロファイル)。
		*/
		ZNPROPERTY()
		uint32_t subsurfaceProfileOffsetPlusOne{ 0 };

		/**
		* レイトレのヒット面を UV 空間に焼く CS(MaterialSurfaceBakeComputeStage&lt;GeneratedMaterial&gt;。Docs/Design/RtSurfaceBake.md)の
		* bulk チャンク。全ブレンドモードで焼くが、コンパイルに失敗したマテリアルと旧 cooked は 0xFFFFFFFF(= 焼かない。RT は
		* rtSources の解析の値のまま)。インスタンスは根のものを使う。
		*/
		ZNPROPERTY()
		uint32_t surfaceBakeShaderChunk{ 0xFFFFFFFFu };

		/**
		* グラフが読む画素の文脈(kMaterialSurfaceRead* の組。C# SurfaceContextReads と同じビット)。焼きではこれらを中立の値で
		* 評価する = 近似になる(RtSurfaceBake.md §5)。実行時は Time を読むマテリアルだけを定期的に焼き直す。旧 cooked は 0。
		*/
		ZNPROPERTY()
		uint8_t surfaceContextReads{ 0 };
	};

	inline constexpr uint32_t kMaterialRtSourceBaseColor{ 0 };
	inline constexpr uint32_t kMaterialRtSourceOpacity{ 1 };
	inline constexpr uint32_t kMaterialRtSourceClipValue{ 2 };
	inline constexpr uint32_t kMaterialRtSourceCount{ 3 };

	inline constexpr uint8_t kMaterialProductFlagTwoSided{ 0x1 };
	inline constexpr uint8_t kMaterialProductFlagUsesSubsurface{ 0x2 };
	// bit2 = VisBuffer のリゾルブ(resolveShaderChunk)がベースカラーを sRGB へ符号化して UAV に書く(G-Buffer のベースカラーは 8 bit の sRGB。
	// SceneTextures.h kGBufferBaseColorSrgb)。この印の無い旧 cooked のリゾルブは線形のまま書く = 使わずにレガシー描画へ回す(MaterialBindingCache)。
	inline constexpr uint8_t kMaterialProductFlagResolveSrgbBaseColor{ 0x4 };
	// bit3 = 半透明(Translucent / Additive)を DOF / モーションブラーの**後**に合成する(分離半透明。TranslucencyPass.md §10)。
	// 半透明は別の層(rgb = premultiplied 色・a = 透過率)へ unjittered で描かれ、PostProcess が DOF / MB の後・Bloom の前に重ねる
	// = 背景の深度・速度でボケたり流れたりしない(粒・火花・ガラス越しの UI 向け)。TAA は受けない。半透明以外では意味を持たない。
	inline constexpr uint8_t kMaterialProductFlagTranslucencyAfterDof{ 0x8 };

	// MaterialProduct::surfaceContextReads のビット(C# ZenEditor.Material.Compiler.SurfaceContextReads と一致させる)。
	inline constexpr uint8_t kMaterialSurfaceReadTime{ 1u << 0 };
	inline constexpr uint8_t kMaterialSurfaceReadVertexColor{ 1u << 1 };
	inline constexpr uint8_t kMaterialSurfaceReadWorldPosition{ 1u << 2 };
	inline constexpr uint8_t kMaterialSurfaceReadViewDirection{ 1u << 3 };
	inline constexpr uint8_t kMaterialSurfaceReadNormal{ 1u << 4 };
	inline constexpr uint8_t kMaterialSurfaceReadUv0{ 1u << 5 };
	inline constexpr uint8_t kMaterialSurfaceReadUv1{ 1u << 6 };
	inline constexpr uint8_t kMaterialSurfaceReadObject{ 1u << 7 }; // Object Position / Transform(MaterialObjectContext.md)
}
